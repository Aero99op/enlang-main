/*
 * =====================================================================
 *   ENLANG SOVEREIGN PROGRAMMING LANGUAGE (Pure C99 Native)
 *   src/enlng_interp.c - Built-in interpreter: runs Enlang with no C compiler
 * =====================================================================
 *
 * Walks the same AST the C code generator uses, and runs it on the same
 * value model and built-ins (src/enlng_runtime.h). That keeps `enlng run`
 * and `enlng run --native` producing the same output, while the default
 * path needs no gcc.
 *
 * Scoping follows the generated C: every block is its own scope, a name
 * declared in a block disappears when the block ends, functions cannot see
 * the caller's variables, and assigning to a name that does not exist yet
 * declares it.
 */

#include <stdarg.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#endif

#ifndef INTERP_MAX_DEPTH
#ifdef __EMSCRIPTEN__
/* the browser gives WebAssembly about 1 MB of call stack */
#define INTERP_MAX_DEPTH 800
#else
#define INTERP_MAX_DEPTH 20000
#endif
#endif
#define INTERP_STACK_BYTES ((size_t)512 * 1024 * 1024)

typedef struct {
  const char *name; /* borrowed from the AST */
  EnlngVal val;
} IVar;

typedef struct {
  IVar *v;
  int n, cap;
  int scope; /* index where the innermost scope starts */
  bool owned; /* v was malloc'd here (a call starts on a stack buffer) */
  const char *gl[32]; /* names this function declared with `global` */
  int gln;
  ASTNode **defers;
  int defer_n, defer_cap;
} IFrame;

typedef struct {
  ASTNode *prog;
  const char *file;
  const char *source;
  IFrame *globals; /* the top-level names, readable from inside functions */
  bool failed;
  char err[512];
  int err_line;
  int depth;
  volatile int line; /* the statement running now, for errors the runtime throws */
  bool *sorted; /* the innermost `repeat until sorted` flag */
  EnlngVal ret;
  /* Roots for the collector: the frames of the calls running now, and
     values an expression holds while it evaluates more (see iroot). */
  IFrame **frames;
  int nframes, capframes;
  EnlngVal *tmp;
  int ntmp, captmp;
} Interp;

enum { EX_OK = 0, EX_BREAK, EX_CONTINUE, EX_RETURN };

static EnlngVal ieval(Interp *it, IFrame *f, ASTNode *n);
static EnlngVal ibinary(Interp *it, IFrame *f, ASTNode *n);
static int iexec(Interp *it, IFrame *f, ASTNode *n);

/* Keep v alive while the expression that holds it evaluates something else
   (which may run statements, and so a collection). Callers reset it->ntmp. */
static void iroot(Interp *it, EnlngVal v) {
  if (it->ntmp >= it->captmp) {
    it->captmp = it->captmp ? it->captmp * 2 : 64;
    it->tmp = (EnlngVal *)realloc(it->tmp, sizeof(EnlngVal) * it->captmp);
  }
  it->tmp[it->ntmp++] = v;
}

static void ipush_frame(Interp *it, IFrame *f) {
  if (it->nframes >= it->capframes) {
    it->capframes = it->capframes ? it->capframes * 2 : 64;
    it->frames = (IFrame **)realloc(it->frames, sizeof(IFrame *) * it->capframes);
  }
  it->frames[it->nframes++] = f;
}

/* Free everything the program can no longer reach. Runs only at the start
   of a statement, when every live value is in a frame, on the root stack,
   or about to be returned. */
/* Every Interp running now is registered with the unified STW thread registry. */
static void igc_mark(Interp *it) {
  for (int i = 0; i < it->nframes; i++) {
    IFrame *f = it->frames[i];
    for (int k = 0; k < f->n; k++)
      enlng_gc_mark_val(f->v[k].val);
  }
  for (int i = 0; i < it->ntmp; i++)
    enlng_gc_mark_val(it->tmp[i]);
  enlng_gc_mark_val(it->ret);
}

static void interp_mark_thread_roots(void *ctx) {
  Interp *it = (Interp *)ctx;
  if (it)
    igc_mark(it);
}

static void igc(Interp *it) {
  (void)it;
  enlng_gc_collect_stw();
}

static void ifail(Interp *it, int line, const char *fmt, ...) {
  if (it->failed)
    return;
  it->failed = true;
  it->err_line = line;
  snprintf(enlng_try_stack.eg_type, sizeof(enlng_try_stack.eg_type), "RuntimeError");
  enlng_trace_set_line(line);
  if (enlng_trace_stack.depth > 0)
    enlng_trace_format(enlng_last_trace, sizeof(enlng_last_trace));
  else
    enlng_last_trace[0] = '\0';
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(it->err, sizeof(it->err), fmt, ap);
  va_end(ap);
}

static void ipush_defer(IFrame *f, ASTNode *n) {
  if (f->defer_n >= f->defer_cap) {
    int ncap = f->defer_cap ? f->defer_cap * 2 : 8;
    f->defers = (ASTNode **)realloc(f->defers, sizeof(ASTNode *) * (size_t)ncap);
    f->defer_cap = ncap;
  }
  f->defers[f->defer_n++] = n;
}

static void idrain_defers(Interp *it, IFrame *f, int target_n) {
  while (f->defer_n > target_n) {
    ASTNode *d = f->defers[--f->defer_n];
    int saved_scope = f->scope;
    f->scope = f->n;
    for (int i = 0; i < d->as.defer_stmt.body_count && !it->failed; i++) {
      int rc = iexec(it, f, d->as.defer_stmt.body[i]);
      if (rc != EX_OK)
        break;
    }
    f->n = f->scope;
    f->scope = saved_scope;
    if (it->failed)
      break;
  }
}

static IVar *ilookup(IFrame *f, const char *name) {
  for (int i = f->n - 1; i >= 0; i--) {
    const char *vn = f->v[i].name;
    if (vn == name || (vn[0] == name[0] && strcmp(vn, name) == 0))
      return &f->v[i];
  }
  return NULL;
}

/* New name in the current scope (or overwrite one declared in this scope). */
static void idefine(IFrame *f, const char *name, EnlngVal val) {
  for (int i = f->n - 1; i >= f->scope; i--) {
    const char *vn = f->v[i].name;
    if (vn == name || (vn[0] == name[0] && strcmp(vn, name) == 0)) {
      f->v[i].val = val;
      return;
    }
  }
  if (f->n >= f->cap) {
    int ncap = f->cap ? f->cap * 2 : 16;
    if (f->owned || !f->v) {
      f->v = (IVar *)realloc(f->v, sizeof(IVar) * ncap);
    } else {
      IVar *nv = (IVar *)malloc(sizeof(IVar) * ncap);
      memcpy(nv, f->v, sizeof(IVar) * f->n);
      f->v = nv;
    }
    f->owned = true;
    f->cap = ncap;
  }
  f->v[f->n].name = name;
  f->v[f->n].val = val;
  f->n++;
}

static ASTNode *ifind_func(Interp *it, const char *name);

/* A name in this frame, or else at the top of the program. */
static IVar *ifind_var(Interp *it, IFrame *f, const char *name) {
  IVar *v = ilookup(f, name);
  if (!v && it->globals && f != it->globals)
    v = ilookup(it->globals, name);
  return v;
}

/* The variable `name = value` changes: a local of this frame, or the
   top-level name when the function said `global name`. NULL means the
   assignment makes a new local. */
static IVar *iassign_var(Interp *it, IFrame *f, const char *name, int line) {
  IVar *v = ilookup(f, name);
  if (v || f == it->globals)
    return v;
  for (int i = 0; i < f->gln && i < 32; i++) {
    if (strcmp(f->gl[i], name) == 0) {
      v = it->globals ? ilookup(it->globals, name) : NULL;
      if (!v)
        ifail(it, line,
              "There is no name '%s' at the top of the program to change. "
              "Make it there first, for example: remember %s as 0",
              name, name);
      return v;
    }
  }
  return NULL;
}

static bool iis_builtin(const char *name);

static EnlngVal iget(Interp *it, IFrame *f, const char *name, int line) {
  IVar *v = ifind_var(it, f, name);
  if (!v) {
    /* the name of a function is a value too: remember f as double */
    ASTNode *fn = ifind_func(it, name);
    if (fn)
      return enlng_make_func(fn->as.func_def.name);
    if (strcmp(name, "pi") == 0)
      return enlng_make_float(3.14159265358979323846);
    if (iis_builtin(name))
      return enlng_make_builtin_func(name);
    ifail(it, line,
          "I don't know a name '%s' here. Define it first, for example: remember %s as 0",
          name, name);
    return enlng_make_null();
  }
  return v->val;
}

/* ------------------------------------------------------------- built-ins */

/* The table of built-ins lives in the runtime (ENLNG_BUILTINS), shared with
 * the C generator. */
static bool iis_builtin(const char *name) { return enlng_builtin_arity(name) >= 0; }

/* ----------------------------------------------------------------- calls */

static ASTNode *ifind_func(Interp *it, const char *name) {
  ASTNode *p = it->prog;
  for (int i = 0; i < p->as.program.count; i++) {
    ASTNode *s = p->as.program.statements[i];
    if (s && s->type == AST_FUNCTION && strcmp(s->as.func_def.name, name) == 0)
      return s;
  }
  return NULL;
}

static Interp *g_main_interp;

/* ---------------------------------------------------------------------
 * Debugger: `enlng debug file.enlng`
 *
 * Stops before a statement of the main thread, shows its line, and reads
 * commands from the keyboard. Functions that come from another file
 * (a `use`d file or the list helpers) are run through without stopping,
 * because their lines are not lines of the file being debugged.
 * ------------------------------------------------------------------ */
typedef struct {
  const char *name;
  int line; /* where it was called from */
} DbgCall;

static struct {
  bool on;
  int mode;  /* 0 go on to a breakpoint, 1 step, 2 next, 3 out */
  int depth; /* the call depth step/next/out is measured from */
  int breaks[64];
  int nbreaks;
  ASTNode *last;
  int last_line, last_depth;
  DbgCall calls[256];
  int ncalls;
  int nforeign; /* calls running now that belong to another file */
} g_dbg;

void enlng_debug_setup(const int *breaks, int n) {
  g_dbg.on = true;
  g_dbg.mode = 1;
  g_dbg.last_line = -1;
  for (int i = 0; i < n && g_dbg.nbreaks < 64; i++)
    g_dbg.breaks[g_dbg.nbreaks++] = breaks[i];
}

static const char *dbg_source_line(const char *src, int line, int *len) {
  const char *p = src ? src : "";
  for (int l = 1; l < line && *p; p++)
    if (*p == '\n')
      l++;
  const char *e = p;
  while (*e && *e != '\n' && *e != '\r')
    e++;
  *len = (int)(e - p);
  return p;
}

static void dbg_show_line(Interp *it, int line, bool arrow) {
  int len;
  const char *t = dbg_source_line(it->source, line, &len);
  printf("%s%3d | %.*s\n", arrow ? "-> " : "   ", line, len, t);
}

/* A function belongs to the debugged file when its own name is on the
   line it says it starts on. */
static bool dbg_own_function(Interp *it, ASTNode *fn, const char *name) {
  if (strstr(name, "__"))
    return true; /* made by the language from a line of this file */
  int len;
  const char *t = dbg_source_line(it->source, fn->line, &len);
  size_t nl = strlen(name);
  for (int i = 0; i + (int)nl <= len; i++)
    if (strncmp(t + i, name, nl) == 0)
      return true;
  return false;
}

static void dbg_print_value(const char *label, EnlngVal v) {
  printf("%s = ", label);
  enlng_print_val(v);
  printf("  (%s)\n", enlng_kind(v));
}

/* Works out an expression typed at the prompt, in the frame stopped at. */
static void dbg_eval(Interp *it, IFrame *f, const char *text) {
  size_t n = strlen(text) + 64;
  char *src = (char *)malloc(n);
  snprintf(src, n, "type enlng\nremember debug_value as %s\n", text);
  Lexer lx;
  lexer_init(&lx, src);
  lexer_tokenize(&lx);
  Parser ps;
  parser_init(&ps, lx.tokens, lx.token_count);
  ASTNode *prog = parser_parse_program(&ps);
  if (ps.has_error || !prog || prog->as.program.count < 1 ||
      prog->as.program.statements[0]->type != AST_DECLARATION) {
    printf("That is not a value I can work out.\n");
    return;
  }
  ASTNode *expr = prog->as.program.statements[0]->as.decl.init_expr;
  int saved_line = it->line;
  int saved_tmp = it->ntmp;
  int saved_depth = enlng_try_stack.eg_depth;
  EnlngVal v = enlng_make_null();
  bool bad = false;
  if (saved_depth < ENLNG_MAX_TRY - 1) {
    enlng_try_stack.eg_depth = saved_depth + 1;
    if (setjmp(enlng_try_stack.eg_jb[saved_depth]) == 0) {
      v = ieval(it, f, expr);
    } else {
      printf("Problem: %s\n", enlng_try_stack.eg_msg);
      bad = true;
    }
    enlng_try_stack.eg_depth = saved_depth;
  }
  if (it->failed) {
    printf("Problem: %s\n", it->err);
    it->failed = false;
    bad = true;
  }
  it->ntmp = saved_tmp;
  it->line = saved_line;
  if (!bad)
    dbg_print_value(text, v);
}

static void dbg_help(void) {
  printf("  step, s          run the next statement, going into calls\n"
         "  next, n          run the next statement, going over calls\n"
         "  out, o           run until the current function gives back\n"
         "  continue, c      run until a breakpoint\n"
         "  break N          stop at line N (or at a function: break area)\n"
         "  breaks           list the breakpoints\n"
         "  delete N         remove the breakpoint at line N\n"
         "  print EXPR, p    show the value of a name or expression\n"
         "  vars             show the names and values here\n"
         "  where, w         show the calls that led here\n"
         "  list, l          show the lines around this one\n"
         "  quit, q          end the program\n");
}

static void dbg_vars(Interp *it, IFrame *f) {
  for (int i = 0; i < f->n; i++)
    if (!strstr(f->v[i].name, "__"))
      dbg_print_value(f->v[i].name, f->v[i].val);
  if (it->globals && f != it->globals) {
    printf("-- at the top of the program --\n");
    for (int i = 0; i < it->globals->n; i++)
      if (!strstr(it->globals->v[i].name, "__"))
        dbg_print_value(it->globals->v[i].name, it->globals->v[i].val);
  }
}

static void dbg_stop(Interp *it, IFrame *f, ASTNode *n) {
  fflush(stdout);
  printf("\n");
  dbg_show_line(it, n->line, true);
  char buf[512];
  for (;;) {
    printf("(debug) ");
    fflush(stdout);
    if (!fgets(buf, sizeof(buf), stdin)) {
      g_dbg.on = false; /* no more commands: let the program finish */
      return;
    }
    size_t l = strlen(buf);
    while (l > 0 && (buf[l - 1] == '\n' || buf[l - 1] == '\r' || buf[l - 1] == ' '))
      buf[--l] = '\0';
    char *cmd = buf;
    while (*cmd == ' ')
      cmd++;
    char *arg = cmd;
    while (*arg && *arg != ' ')
      arg++;
    if (*arg) {
      *arg++ = '\0';
      while (*arg == ' ')
        arg++;
    }
    if (!*cmd)
      continue;
    if (!strcmp(cmd, "step") || !strcmp(cmd, "s")) {
      g_dbg.mode = 1;
      return;
    }
    if (!strcmp(cmd, "next") || !strcmp(cmd, "n")) {
      g_dbg.mode = 2;
      g_dbg.depth = it->depth;
      return;
    }
    if (!strcmp(cmd, "out") || !strcmp(cmd, "o")) {
      g_dbg.mode = 3;
      g_dbg.depth = it->depth;
      return;
    }
    if (!strcmp(cmd, "continue") || !strcmp(cmd, "c")) {
      g_dbg.mode = 0;
      return;
    }
    if (!strcmp(cmd, "quit") || !strcmp(cmd, "q")) {
      fflush(stdout);
      exit(0);
    }
    if (!strcmp(cmd, "help") || !strcmp(cmd, "h")) {
      dbg_help();
    } else if (!strcmp(cmd, "break") || !strcmp(cmd, "b")) {
      int line = atoi(arg);
      if (!line && *arg) {
        ASTNode *fn = ifind_func(it, arg);
        line = fn ? fn->line : 0;
        if (!fn)
          printf("There is no function called '%s'.\n", arg);
      }
      if (line > 0 && g_dbg.nbreaks < 64) {
        g_dbg.breaks[g_dbg.nbreaks++] = line;
        printf("Will stop at line %d.\n", line);
      } else if (line <= 0 && !*arg) {
        printf("Give a line number, for example: break 12\n");
      }
    } else if (!strcmp(cmd, "breaks")) {
      if (!g_dbg.nbreaks)
        printf("No breakpoints.\n");
      for (int i = 0; i < g_dbg.nbreaks; i++)
        dbg_show_line(it, g_dbg.breaks[i], false);
    } else if (!strcmp(cmd, "delete") || !strcmp(cmd, "d")) {
      int line = atoi(arg), k = 0;
      for (int i = 0; i < g_dbg.nbreaks; i++)
        if (g_dbg.breaks[i] != line)
          g_dbg.breaks[k++] = g_dbg.breaks[i];
      printf(k < g_dbg.nbreaks ? "Removed.\n" : "No breakpoint at line %d.\n", line);
      g_dbg.nbreaks = k;
    } else if (!strcmp(cmd, "print") || !strcmp(cmd, "p")) {
      if (*arg)
        dbg_eval(it, f, arg);
      else
        printf("Give a name or expression, for example: print total\n");
    } else if (!strcmp(cmd, "vars") || !strcmp(cmd, "v")) {
      dbg_vars(it, f);
    } else if (!strcmp(cmd, "where") || !strcmp(cmd, "w")) {
      for (int i = g_dbg.ncalls - 1; i >= 0; i--)
        printf("  %s (called from line %d)\n", g_dbg.calls[i].name, g_dbg.calls[i].line);
      printf("  the top of the program\n");
    } else if (!strcmp(cmd, "list") || !strcmp(cmd, "l")) {
      for (int ln = n->line - 3; ln <= n->line + 3; ln++)
        if (ln >= 1)
          dbg_show_line(it, ln, ln == n->line);
    } else {
      printf("I don't know '%s'. Type help to see the commands.\n", cmd);
    }
  }
}

static void dbg_check(Interp *it, IFrame *f, ASTNode *n) {
  if (!g_dbg.on || it != g_main_interp || g_dbg.nforeign > 0 || n->line <= 0)
    return;
  int depth = it->depth;
  /* a line that was split into several statements stops once */
  bool same_line = n != g_dbg.last && n->line == g_dbg.last_line && depth == g_dbg.last_depth;
  g_dbg.last = n;
  g_dbg.last_line = n->line;
  g_dbg.last_depth = depth;
  if (same_line)
    return;
  bool hit = g_dbg.mode == 1 || (g_dbg.mode == 2 && depth <= g_dbg.depth) ||
             (g_dbg.mode == 3 && depth < g_dbg.depth);
  for (int i = 0; i < g_dbg.nbreaks && !hit; i++)
    if (g_dbg.breaks[i] == n->line)
      hit = true;
  if (hit)
    dbg_stop(it, f, n);
  g_dbg.last_line = n->line;
}

/* Runs a function of the program. nargs inputs were given; ncap values an
 * inner function kept follow them. An input left out takes its default. */
static EnlngVal irun_func(Interp *it, ASTNode *fn, const char *name,
                          EnlngVal *args, int nargs, EnlngVal *caps, int ncap,
                          int line, bool direct_full) {
  EnlngVal result = enlng_make_null();
  int frame_base = it->nframes;
  int own = fn->as.func_def.param_count - fn->as.func_def.hidden_count;
  int va = fn->as.func_def.vararg_idx;
  int kwa = fn->as.func_def.kwarg_idx;
  int fixed = (va >= 0 && va < own) ? va : ((kwa >= 0 && kwa < own) ? kwa : own);
  int lo = fn->as.func_def.has_defaults ? fn->as.func_def.min_count : fixed;
  if (lo > fixed)
    lo = fixed;
  if (direct_full) {
    va = -1;
    kwa = -1;
    fixed = own;
  }
  if (va >= 0) {
    if (nargs < lo) {
      ifail(it, line, "'%s' needs at least %d input%s but was given %d.", name,
            lo, lo == 1 ? "" : "s", nargs);
      return result;
    }
  } else if (nargs < lo || nargs > fixed) {
    if (lo == fixed)
      ifail(it, line, "'%s' needs %d input%s but was given %d.", name, fixed,
            fixed == 1 ? "" : "s", nargs);
    else
      ifail(it, line, "'%s' needs %d to %d inputs but was given %d.", name, lo,
            fixed, nargs);
    return result;
  }
  if (it->depth >= INTERP_MAX_DEPTH) {
    ifail(it, line,
          "'%s' called itself too many times (over %d levels deep). Check that it has a way to stop.",
          name, INTERP_MAX_DEPTH);
    return result;
  }
  if (fn->as.func_def.is_ffi) {
    it->line = line;
    return enlng_ffi_call(fn->as.func_def.ffi_lib, fn->as.func_def.ffi_sym,
                          nargs, fn->as.func_def.ffi_arg_types,
                          fn->as.func_def.ffi_ret_type, args);
  }
  IVar stackv[16];
  IFrame nf;
  memset(&nf, 0, sizeof(nf));
  nf.v = stackv;
  nf.cap = 16;
  for (int p = 0; p < own; p++) {
    if (p == va) {
      EnlngList *vl = enlng_list_create();
      for (int vi = va; vi < nargs; vi++)
        enlng_list_push(vl, args[vi]);
      idefine(&nf, fn->as.func_def.params[p], enlng_make_list(vl));
    } else if (p == kwa) {
      idefine(&nf, fn->as.func_def.params[p],
              (p < nargs && args[p].type == ENLNG_VAL_MAP)
                  ? args[p]
                  : enlng_make_map(enlng_map_create()));
    } else {
      idefine(&nf, fn->as.func_def.params[p],
              p < nargs ? args[p] : enlng_make_null());
    }
  }
  for (int c = 0; c < ncap; c++)
    idefine(&nf, fn->as.func_def.params[own + c], caps[c]);
  bool *saved_sorted = it->sorted;
  it->sorted = NULL;
  it->depth++;
  int saved_trace = enlng_trace_depth();
  const char *trace_name = fn->as.func_def.shown ? fn->as.func_def.shown : fn->as.func_def.name;
  enlng_trace_set_line(line);
  enlng_trace_push(trace_name, fn->line);
  bool dbg_tracked = g_dbg.on && it == g_main_interp;
  if (dbg_tracked) {
    if (g_dbg.ncalls < 256) {
      g_dbg.calls[g_dbg.ncalls].name = name;
      g_dbg.calls[g_dbg.ncalls].line = line;
    }
    g_dbg.ncalls++;
    if (!dbg_own_function(it, fn, name))
      g_dbg.nforeign++;
  }
  ipush_frame(it, &nf);
  int count = fn->as.func_def.body_count;
  for (int b = 0; b < count && !it->failed; b++) {
    ASTNode *s = fn->as.func_def.body[b];
    if (b == count - 1 && s->type == AST_EXPR_STMT) {
      result = ieval(it, &nf, s->as.expr_stmt.expr);
      break;
    }
    int code = iexec(it, &nf, s);
    if (code == EX_RETURN) {
      result = it->ret;
      break;
    }
  }
  if (nf.defer_n > 0) {
    int tmp_base = it->ntmp;
    iroot(it, result);
    if (!it->failed) {
      idrain_defers(it, &nf, 0);
    } else {
      char saved_err[512];
      int saved_err_line = it->err_line;
      snprintf(saved_err, sizeof(saved_err), "%s", it->err);
      it->failed = false;
      idrain_defers(it, &nf, 0);
      if (!it->failed) {
        it->failed = true;
        it->err_line = saved_err_line;
        snprintf(it->err, sizeof(it->err), "%s", saved_err);
      }
    }
    it->ntmp = tmp_base;
  }
  enlng_trace_restore(saved_trace);
  it->depth--;
  if (dbg_tracked) {
    g_dbg.ncalls--;
    if (g_dbg.ncalls < 256 && g_dbg.nforeign > 0 && !dbg_own_function(it, fn, name))
      g_dbg.nforeign--;
  }
  it->sorted = saved_sorted;
  it->nframes = frame_base;
  free(nf.defers);
  if (nf.owned)
    free(nf.v);
  return result;
}

/* Calls the function a value holds: a built-in, a function of the program,
 * or an inner function, which also gets the outer values it kept. */
static EnlngVal icall_value(Interp *it, EnlngFunc *h, EnlngVal *args, int argc,
                            int line) {
  if (h->builtin) {
    int need = enlng_builtin_arity(h->name);
    if (argc != need) {
      ifail(it, line, "'%s' needs %d input%s but was given %d.", h->name, need,
            need == 1 ? "" : "s", argc);
      return enlng_make_null();
    }
    return enlng_call_builtin(h->name, args);
  }
  ASTNode *fn = ifind_func(it, h->name);
  if (!fn) {
    ifail(it, line, "I don't know a function called '%s'.", h->shown);
    return enlng_make_null();
  }
  return irun_func(it, fn, h->shown, args, argc, h->caps, h->ncap, line, false);
}

static EnlngVal icall(Interp *it, IFrame *f, ASTNode *n) {
  const char *name = n->as.call_expr.func_name;
  int argc = n->as.call_expr.arg_count;
  EnlngVal argbuf[8];
  EnlngVal *args = argc <= 8 ? argbuf : (EnlngVal *)malloc(sizeof(EnlngVal) * argc);
  EnlngVal result = enlng_make_null();
  int tmp_base = it->ntmp, frame_base = it->nframes;

  for (int i = 0; i < argc; i++) {
    args[i] = ieval(it, f, n->as.call_expr.args[i]);
    iroot(it, args[i]);
  }

  if (!it->failed) {
    /* The functions of a program never change while it runs, so each call
     * site looks its function up once (acquire/release for thread safety). */
#if defined(__GNUC__) || defined(__clang__)
    ASTNode *fn = NULL;
    if (!__atomic_load_n(&n->as.call_expr.resolved, __ATOMIC_ACQUIRE)) {
      fn = n->as.call_expr.builtin_only ? NULL : ifind_func(it, name);
      __atomic_store_n(&n->as.call_expr.fn, fn, __ATOMIC_RELAXED);
      __atomic_store_n(&n->as.call_expr.resolved, true, __ATOMIC_RELEASE);
    } else {
      fn = __atomic_load_n(&n->as.call_expr.fn, __ATOMIC_RELAXED);
    }
#else
    if (!n->as.call_expr.resolved) {
      n->as.call_expr.fn = n->as.call_expr.builtin_only ? NULL : ifind_func(it, name);
      n->as.call_expr.resolved = true;
    }
    ASTNode *fn = n->as.call_expr.fn;
#endif
    EnlngFunc *held = NULL;
    /* No function has this name: a name that holds a function can be called,
     * as in apply(inc, 1) where apply calls g(x). */
    if (!fn && !n->as.call_expr.builtin_only) {
      IVar *v = ifind_var(it, f, name);
      if (v && v->val.type == ENLNG_VAL_FUNC) {
        held = v->val.as.fn;
        iroot(it, v->val);
      } else if (v && !iis_builtin(name)) {
        ifail(it, n->line, "'%s' is %s, not a function, so it cannot be called.",
              name, enlng_kind(v->val));
      }
    }
    if (it->failed) {
    } else if (held) {
      result = icall_value(it, held, args, argc, n->line);
    } else if (fn) {
      if (n->as.call_expr.direct_full_args && argc >= fn->as.func_def.param_count) {
        int own = fn->as.func_def.param_count - fn->as.func_def.hidden_count;
        result = irun_func(it, fn, name, args, own, args + own,
                           fn->as.func_def.hidden_count, n->line, true);
      } else {
        result = irun_func(it, fn, name, args, argc, NULL, 0, n->line, true);
      }
    } else {
      int need = enlng_builtin_arity(name);
      if (need < 0) {
        ifail(it, n->line,
              "I don't know a function called '%s'. Check the spelling, or define it with: action %s(...):",
              name, name);
      } else if (argc != need) {
        ifail(it, n->line, "'%s' needs %d input%s but was given %d.", name,
              need, need == 1 ? "" : "s", argc);
      } else {
        result = enlng_call_builtin(name, args);
      }
    }
  }
  if (args != argbuf)
    free(args);
  it->ntmp = tmp_base;
  it->nframes = frame_base;
  return result;
}

/* ----------------------------------------------------------- expressions */

static EnlngVal ibinary(Interp *it, IFrame *f, ASTNode *n) {
    EnlngTokenType op = n->as.binary_expr.op;
    if (op == ENLNG_TOKEN_AND) {
      if (!enlng_is_truthy(ieval(it, f, n->as.binary_expr.left)))
        return enlng_make_bool(false);
      return enlng_make_bool(enlng_is_truthy(ieval(it, f, n->as.binary_expr.right)));
    }
    if (op == ENLNG_TOKEN_OR) {
      if (enlng_is_truthy(ieval(it, f, n->as.binary_expr.left)))
        return enlng_make_bool(true);
      return enlng_make_bool(enlng_is_truthy(ieval(it, f, n->as.binary_expr.right)));
    }
    int base = it->ntmp;
    EnlngVal a = ieval(it, f, n->as.binary_expr.left);
    iroot(it, a);
    EnlngVal b = ieval(it, f, n->as.binary_expr.right);
    it->ntmp = base;
    switch (op) {
    case ENLNG_TOKEN_ADD: return enlng_val_add(a, b);
    case ENLNG_TOKEN_SUB: return enlng_val_sub(a, b);
    case ENLNG_TOKEN_MUL: return enlng_val_mul(a, b);
    case ENLNG_TOKEN_DIV: return enlng_val_div(a, b);
    case ENLNG_TOKEN_MOD: return enlng_val_mod(a, b);
    case ENLNG_TOKEN_EQ:  return enlng_make_bool(enlng_vals_equal(a, b));
    case ENLNG_TOKEN_NEQ: return enlng_make_bool(!enlng_vals_equal(a, b));
    case ENLNG_TOKEN_GT:  return enlng_make_bool(enlng_vals_gt(a, b));
    case ENLNG_TOKEN_LT:  return enlng_make_bool(enlng_vals_lt(a, b));
    case ENLNG_TOKEN_GTE: return enlng_make_bool(enlng_vals_gte(a, b));
    case ENLNG_TOKEN_LTE: return enlng_make_bool(enlng_vals_lte(a, b));
    default: return enlng_make_null();
    }
}

static EnlngVal ieval(Interp *it, IFrame *f, ASTNode *n) {
  if (!n || it->failed)
    return enlng_make_null();

  switch (n->type) {
  case AST_EXPR_LITERAL_INT:
    return enlng_make_int(n->as.literal.int_val);
  case AST_EXPR_LITERAL_FLOAT:
    return enlng_make_float(n->as.literal.float_val);
  case AST_EXPR_LITERAL_BOOL:
    return enlng_make_bool(n->as.literal.bool_val);
  case AST_EXPR_TERNARY:
    return enlng_is_truthy(ieval(it, f, n->as.ternary.cond))
               ? ieval(it, f, n->as.ternary.yes)
               : ieval(it, f, n->as.ternary.no);
  case AST_EXPR_LITERAL_NULL:
    return enlng_make_null();
  case AST_EXPR_LITERAL_STRING:
    return enlng_make_string(n->as.literal.string_val ? n->as.literal.string_val : "");

  case AST_EXPR_VARIABLE:
    return iget(it, f, n->as.variable.name, n->line);

  case AST_EXPR_INDEX: {
    int base = it->ntmp;
    EnlngVal c = n->as.index_expr.target
                     ? ieval(it, f, n->as.index_expr.target)
                     : iget(it, f, n->as.index_expr.arr_name, n->line);
    iroot(it, c);
    EnlngVal k = ieval(it, f, n->as.index_expr.index_expr);
    it->ntmp = base;
    return enlng_container_get(c, k);
  }

  case AST_EXPR_FIELD: {
    const char *obj = n->as.field_expr.obj_name;
    const char *fld = n->as.field_expr.field_name;
    if (obj && strcmp(obj, "pair") == 0) {
      if (strcmp(fld, "left") == 0)
        return iget(it, f, "pair_left", n->line);
      if (strcmp(fld, "right") == 0)
        return iget(it, f, "pair_right", n->line);
      return enlng_make_null();
    }
    EnlngVal m = n->as.field_expr.target
                     ? ieval(it, f, n->as.field_expr.target)
                     : iget(it, f, obj ? obj : "", n->line);
    return enlng_map_get(m, fld);
  }

  case AST_EXPR_COUNT_OF:
    return enlng_make_int(enlng_count_of(ieval(it, f, n->as.single_target_expr.target)));
  case AST_EXPR_COUNT_IN:
  case AST_EXPR_SPLIT:
  case AST_EXPR_JOIN:
  case AST_EXPR_FIND: {
    int base = it->ntmp;
    EnlngVal t = ieval(it, f, n->as.count_in_expr.target);
    iroot(it, t);
    EnlngVal c = ieval(it, f, n->as.count_in_expr.container);
    it->ntmp = base;
    if (n->type == AST_EXPR_COUNT_IN)
      return enlng_make_int(enlng_count_in(t, c));
    if (n->type == AST_EXPR_SPLIT)
      return enlng_builtin_split(t, c);
    if (n->type == AST_EXPR_JOIN)
      return enlng_builtin_join(t, c);
    return enlng_builtin_find(t, c);
  }
  case AST_EXPR_REPLACE: {
    int base = it->ntmp;
    EnlngVal t = ieval(it, f, n->as.replace_expr.target);
    iroot(it, t);
    EnlngVal r = ieval(it, f, n->as.replace_expr.replacement);
    iroot(it, r);
    EnlngVal c = ieval(it, f, n->as.replace_expr.container);
    it->ntmp = base;
    return enlng_phrase_replace(t, r, c);
  }
  case AST_EXPR_TRIM:
    return enlng_builtin_trim(ieval(it, f, n->as.single_target_expr.target));
  case AST_EXPR_TO_UPPER:
    return enlng_builtin_to_upper(ieval(it, f, n->as.single_target_expr.target));
  case AST_EXPR_TO_LOWER:
    return enlng_builtin_to_lower(ieval(it, f, n->as.single_target_expr.target));
  case AST_EXPR_SUM:
    return enlng_builtin_sum(ieval(it, f, n->as.single_target_expr.target));
  case AST_EXPR_AVG:
    return enlng_builtin_avg(ieval(it, f, n->as.single_target_expr.target));
  case AST_EXPR_MAX:
    return enlng_builtin_list_max(ieval(it, f, n->as.single_target_expr.target));
  case AST_EXPR_MIN:
    return enlng_builtin_list_min(ieval(it, f, n->as.single_target_expr.target));
  case AST_EXPR_REVERSE:
    return enlng_val_reverse(ieval(it, f, n->as.single_target_expr.target));

  case AST_EXPR_LAMBDA: { /* a function value that keeps outer values */
    ASTNode *fn = n->as.lambda_expr.fn;
    int k = n->as.lambda_expr.ncap;
    EnlngVal buf[16];
    EnlngVal *vals = k <= 16 ? buf : (EnlngVal *)malloc(sizeof(EnlngVal) * k);
    for (int i = 0; i < k; i++) {
      IVar *v = ifind_var(it, f, n->as.lambda_expr.caps[i]);
      vals[i] = v ? v->val : enlng_make_null();
    }
    EnlngVal r = enlng_make_closure(fn->as.func_def.name, fn->as.func_def.shown,
                                    false, k, vals);
    if (vals != buf)
      free(vals);
    return r;
  }
  case AST_EXPR_LIST_LITERAL: {
    int base = it->ntmp;
    EnlngList *l = enlng_list_create();
    iroot(it, enlng_make_list(l));
    for (int i = 0; i < n->as.list_literal.count; i++) {
      EnlngVal item = ieval(it, f, n->as.list_literal.elements[i]);
      enlng_list_push(l, item);
    }
    it->ntmp = base;
    return enlng_make_list(l);
  }

  case AST_EXPR_MAP_LITERAL: {
    int base = it->ntmp;
    EnlngVal m = enlng_make_map(enlng_map_create());
    iroot(it, m);
    for (int i = 0; i < n->as.map_literal.count; i++) {
      EnlngVal item = ieval(it, f, n->as.map_literal.values[i]);
      enlng_map_set(m, n->as.map_literal.keys[i], item);
    }
    it->ntmp = base;
    return m;
  }

  case AST_EXPR_BINARY:
    return ibinary(it, f, n);

  case AST_EXPR_UNARY: {
    EnlngVal v = ieval(it, f, n->as.unary_expr.operand);
    if (n->as.unary_expr.op == ENLNG_TOKEN_NOT)
      return enlng_make_bool(!enlng_is_truthy(v));
    if (n->as.unary_expr.op == ENLNG_TOKEN_SUB)
      return enlng_val_neg(v);
    return enlng_make_null();
  }

  case AST_EXPR_CALL:
    return icall(it, f, n);

  default:
    return enlng_make_null();
  }
}

/* ------------------------------------------------------------ statements */

static int iexec_block(Interp *it, IFrame *f, ASTNode **body, int count) {
  int saved = f->scope;
  f->scope = f->n;
  int code = EX_OK;
  for (int i = 0; i < count && !it->failed; i++) {
    code = iexec(it, f, body[i]);
    if (code != EX_OK)
      break;
  }
  f->n = f->scope;
  f->scope = saved;
  return code;
}

/* One loop pass finished with `code`. Returns true if the loop must end,
 * and sets *out to what the loop statement itself returns. */
static bool iloop_done(int code, int *out) {
  if (code == EX_BREAK) {
    *out = EX_OK;
    return true;
  }
  if (code == EX_RETURN) {
    *out = EX_RETURN;
    return true;
  }
  return false;
}

static bool is_sorted_cond(ASTNode *c) {
  return c && c->type == AST_EXPR_VARIABLE &&
         strcmp(c->as.variable.name, "sorted") == 0;
}

static void iassign(Interp *it, IFrame *f, ASTNode *target, EnlngVal val) {
  if (target->type == AST_EXPR_VARIABLE) {
    IVar *v = iassign_var(it, f, target->as.variable.name, target->line);
    if (it->failed)
      return;
    if (v)
      v->val = val;
    else
      idefine(f, target->as.variable.name, val);
  } else if (target->type == AST_EXPR_INDEX) {
    int base = it->ntmp;
    EnlngVal c = target->as.index_expr.target
                     ? ieval(it, f, target->as.index_expr.target)
                     : iget(it, f, target->as.index_expr.arr_name, target->line);
    iroot(it, c);
    EnlngVal k = ieval(it, f, target->as.index_expr.index_expr);
    it->ntmp = base;
    enlng_container_set(c, k, val);
  } else {
    ifail(it, target->line, "I can't change that with 'swap'. Use names or list items like items[0].");
  }
}

/* Runs the body of a `try`. Gives 1 when the body failed, with the message in
 * `msg`: either an error the interpreter found (it->failed) or one thrown by
 * the runtime (frozen list, `fail` inside native-style code), which unwinds
 * with longjmp to here. */
static int itry_run(Interp *it, IFrame *f, ASTNode *n, int *code, char *msg,
                    size_t msgsz) {
  int base = enlng_try_stack.eg_depth;
  int saved_depth = it->depth;
  bool *saved_sorted = it->sorted;
  int saved_tmp = it->ntmp, saved_frames = it->nframes;
  int saved_trace = enlng_trace_depth();
  int saved_defers = f->defer_n;
  EnlngRootFrame * volatile saved_roots = enlng_native_roots;
  if (base >= ENLNG_MAX_TRY) {
    ifail(it, n->line, "Too many 'try' blocks inside each other.");
    return 0;
  }
  enlng_try_stack.eg_depth = base + 1;
  if (setjmp(enlng_try_stack.eg_jb[base]) == 0) {
    *code = iexec_block(it, f, n->as.try_stmt.body, n->as.try_stmt.body_count);
    enlng_try_stack.eg_depth = base;
    if (it->failed) {
      snprintf(msg, msgsz, "%s", it->err);
      it->failed = false;
      idrain_defers(it, f, saved_defers);
      if (it->failed) {
        snprintf(msg, msgsz, "%s", it->err);
        it->failed = false;
      }
      it->ntmp = saved_tmp;
      it->nframes = saved_frames;
      enlng_trace_restore(saved_trace);
      return 1;
    }
    return 0;
  }
  enlng_try_stack.eg_depth = base;
  enlng_native_roots = saved_roots;
  snprintf(msg, msgsz, "%s", enlng_try_stack.eg_msg);
  for (int fi = it->nframes - 1; fi >= saved_frames; fi--) {
    IFrame *uf = it->frames[fi];
    idrain_defers(it, uf, 0);
    if (it->failed) {
      snprintf(msg, msgsz, "%s", it->err);
      it->failed = false;
    }
    free(uf->defers);
    uf->defers = NULL;
    if (uf->owned) {
      free(uf->v);
      uf->v = NULL;
      uf->owned = false;
    }
  }
  it->nframes = saved_frames;
  idrain_defers(it, f, saved_defers);
  if (it->failed) {
    snprintf(msg, msgsz, "%s", it->err);
    it->failed = false;
  }
  it->depth = saved_depth;
  it->sorted = saved_sorted;
  it->ntmp = saved_tmp;
  enlng_trace_restore(saved_trace);
  return 1;
}

static int iexec(Interp *it, IFrame *f, ASTNode *n) {
  if (!n || it->failed)
    return EX_OK;
  it->line = n->line;
  enlng_trace_set_line(n->line);
  if (g_dbg.on)
    dbg_check(it, f, n);
  enlng_gc_safepoint();
  if (enlng_gc_due())
    igc(it);
  if (enlng_sig_pending_mask != 0)
    enlng_sig_dispatch_pending();

  switch (n->type) {
  case AST_DECLARATION: {
    EnlngVal v = ieval(it, f, n->as.decl.init_expr);
    if (n->as.decl.is_frozen)
      v = enlng_freeze_val(v);
    idefine(f, n->as.decl.name, v);
    return EX_OK;
  }

  case AST_MUTATION: {
    EnlngVal v = ieval(it, f, n->as.mutation.val_expr);
    const char *name = n->as.mutation.name;
    if (n->as.mutation.op == ENLNG_TOKEN_INC_BY ||
        n->as.mutation.op == ENLNG_TOKEN_DEC_BY) {
      IVar *var = ifind_var(it, f, name);
      if (!var) {
        ifail(it, n->line, "I don't know a name '%s' here. Define it first, for example: remember %s as 0", name, name);
        return EX_OK;
      }
      var->val = n->as.mutation.op == ENLNG_TOKEN_INC_BY
                     ? enlng_val_add(var->val, v)
                     : enlng_val_sub(var->val, v);
    } else {
      /* x = v changes a local x, or the top-level x after `global x`;
         otherwise it makes a new local */
      IVar *var = iassign_var(it, f, name, n->line);
      if (it->failed)
        return EX_OK;
      if (var)
        var->val = v;
      else
        idefine(f, name, v);
    }
    return EX_OK;
  }

  case AST_INDEX_MUTATION: {
    int base = it->ntmp;
    EnlngVal c = n->as.index_mutation.target_expr
                     ? ieval(it, f, n->as.index_mutation.target_expr)
                     : iget(it, f, n->as.index_mutation.arr_name, n->line);
    iroot(it, c);
    EnlngVal k = ieval(it, f, n->as.index_mutation.index_expr);
    iroot(it, k);
    EnlngVal v = ieval(it, f, n->as.index_mutation.val_expr);
    it->ntmp = base;
    if (n->as.index_mutation.op == ENLNG_TOKEN_INC_BY)
      v = enlng_val_add(enlng_container_get(c, k), v);
    else if (n->as.index_mutation.op == ENLNG_TOKEN_DEC_BY)
      v = enlng_val_sub(enlng_container_get(c, k), v);
    if (!it->failed)
      enlng_container_set(c, k, v);
    return EX_OK;
  }

  case AST_GLOBAL:
    for (int i = 0; i < n->as.global_stmt.count; i++) {
      if (f->gln < 32)
        f->gl[f->gln] = n->as.global_stmt.names[i];
      f->gln++;
    }
    return EX_OK;

  case AST_FAIL: {
    EnlngVal m = ieval(it, f, n->as.fail_stmt.message);
    if (m.type == ENLNG_VAL_MAP && m.as.m && m.as.m->is_instance) {
      enlng_throw_val(m);
      return EX_OK;
    }
    char buf[64];
    ifail(it, n->line, "%s", enlng_val_to_str_buf(m, buf, sizeof(buf)));
    return EX_OK;
  }

  case AST_TRY: {
    char msg[512];
    int code = EX_OK;
    if (itry_run(it, f, n, &code, msg, sizeof(msg))) {
      /* the handler runs in a scope of its own, with the message bound */
      int saved = f->scope;
      f->scope = f->n;
      idefine(f, n->as.try_stmt.err_name, enlng_make_string(msg));
      code = EX_OK;
      for (int i = 0; i < n->as.try_stmt.handler_count && !it->failed; i++) {
        code = iexec(it, f, n->as.try_stmt.handler[i]);
        if (code != EX_OK)
          break;
      }
      f->n = f->scope;
      f->scope = saved;
    }
    return code;
  }

  case AST_WHEN:
    if (enlng_is_truthy(ieval(it, f, n->as.when_stmt.condition)))
      return iexec_block(it, f, n->as.when_stmt.then_body, n->as.when_stmt.then_count);
    if (n->as.when_stmt.else_count > 0)
      return iexec_block(it, f, n->as.when_stmt.else_body, n->as.when_stmt.else_count);
    return EX_OK;

  case AST_FOR_RANGE: {
    int64_t start = enlng_val_to_int(ieval(it, f, n->as.for_range.start_expr));
    int64_t end = enlng_val_to_int(ieval(it, f, n->as.for_range.end_expr));
    int64_t step = n->as.for_range.step_expr
                       ? enlng_val_to_int(ieval(it, f, n->as.for_range.step_expr))
                       : 1;
    if (it->failed)
      return EX_OK;
    if (step == 0) {
      ifail(it, n->line, "This loop would never end because the step is 0. Use a step such as 1, or -1 to count down.");
      return EX_OK;
    }
    int out = EX_OK;
    for (int64_t i = start; (step > 0 ? i <= end : i >= end) && !it->failed; i += step) {
      int saved = f->scope;
      f->scope = f->n;
      idefine(f, n->as.for_range.var_name, enlng_make_int(i));
      int code = EX_OK;
      for (int b = 0; b < n->as.for_range.body_count && !it->failed; b++) {
        code = iexec(it, f, n->as.for_range.body[b]);
        if (code != EX_OK)
          break;
      }
      f->n = f->scope;
      f->scope = saved;
      if (iloop_done(code, &out))
        return out;
    }
    return EX_OK;
  }

  case AST_FOR_PAIR: {
    EnlngVal list = iget(it, f, n->as.for_pair.list_name, n->line);
    int64_t cnt = enlng_count_of(list);
    int out = EX_OK;
    for (int64_t i = 0; i < cnt - 1 && !it->failed; i++) {
      int saved = f->scope;
      f->scope = f->n;
      idefine(f, "pair_left", enlng_list_get(list, i));
      idefine(f, "pair_right", enlng_list_get(list, i + 1));
      /* `swap pair` needs the position; keep it in a hidden variable. */
      idefine(f, "\x01pair_i", enlng_make_int(i));
      idefine(f, "\x01pair_list", list);
      int code = EX_OK;
      for (int b = 0; b < n->as.for_pair.body_count && !it->failed; b++) {
        code = iexec(it, f, n->as.for_pair.body[b]);
        if (code != EX_OK)
          break;
      }
      f->n = f->scope;
      f->scope = saved;
      if (iloop_done(code, &out))
        return out;
    }
    return EX_OK;
  }

  case AST_FOR_EACH: {
    EnlngVal coll = enlng_each_source(
        n->as.for_each.list_expr ? ieval(it, f, n->as.for_each.list_expr)
                                 : iget(it, f, n->as.for_each.list_name, n->line));
    int out = EX_OK;
    int base = it->ntmp;
    iroot(it, coll); /* the loop walks it, whoever else holds it */
    int64_t i = 0;
    EnlngVal item = enlng_make_null();
    while (!it->failed && enlng_iter_next(coll, &i, &item)) {
      int saved = f->scope;
      f->scope = f->n;
      idefine(f, n->as.for_each.item_name, item);
      int code = EX_OK;
      for (int b = 0; b < n->as.for_each.body_count && !it->failed; b++) {
        code = iexec(it, f, n->as.for_each.body[b]);
        if (code != EX_OK)
          break;
      }
      f->n = f->scope;
      f->scope = saved;
      if (iloop_done(code, &out)) {
        it->ntmp = base;
        return out;
      }
    }
    it->ntmp = base;
    return EX_OK;
  }

  case AST_REPEAT_WHILE: {
    int out = EX_OK;
    while (!it->failed && enlng_is_truthy(ieval(it, f, n->as.repeat_loop.condition))) {
      int code = iexec_block(it, f, n->as.repeat_loop.body, n->as.repeat_loop.body_count);
      if (iloop_done(code, &out))
        return out;
    }
    return EX_OK;
  }

  case AST_REPEAT_UNTIL: {
    int out = EX_OK;
    if (is_sorted_cond(n->as.repeat_loop.condition)) {
      bool flag = false;
      bool *saved = it->sorted;
      it->sorted = &flag;
      while (!flag && !it->failed) {
        flag = true;
        int code = iexec_block(it, f, n->as.repeat_loop.body, n->as.repeat_loop.body_count);
        if (iloop_done(code, &out)) {
          it->sorted = saved;
          return out;
        }
      }
      it->sorted = saved;
      return EX_OK;
    }
    while (!it->failed && !enlng_is_truthy(ieval(it, f, n->as.repeat_loop.condition))) {
      int code = iexec_block(it, f, n->as.repeat_loop.body, n->as.repeat_loop.body_count);
      if (iloop_done(code, &out))
        return out;
    }
    return EX_OK;
  }

  case AST_REPEAT_TIMES: {
    int64_t lim = enlng_val_to_int(ieval(it, f, n->as.repeat_times.count_expr));
    int out = EX_OK;
    for (int64_t i = 0; i < lim && !it->failed; i++) {
      int code = iexec_block(it, f, n->as.repeat_times.body, n->as.repeat_times.body_count);
      if (iloop_done(code, &out))
        return out;
    }
    return EX_OK;
  }

  case AST_GIVE:
    it->ret = n->as.give_stmt.expr ? ieval(it, f, n->as.give_stmt.expr)
                                   : enlng_make_null();
    return EX_RETURN;

  case AST_STOP:
    return EX_BREAK;

  case AST_SKIP:
    return EX_CONTINUE;

  case AST_SWAP: {
    if (n->as.swap_stmt.is_pair) {
      IVar *pi = ilookup(f, "\x01pair_i");
      IVar *pl = ilookup(f, "pair_left");
      if (!pi || !pl) {
        ifail(it, n->line, "'swap pair' only works inside: for each pair in <list>:");
        return EX_OK;
      }
      IVar *lv = ilookup(f, "\x01pair_list");
      EnlngVal list = lv ? lv->val : enlng_make_null();
      enlng_list_swap(list, pi->val.as.i, pi->val.as.i + 1);
      if (it->sorted)
        *it->sorted = false;
      return EX_OK;
    }
    ASTNode *l = n->as.swap_stmt.left, *r = n->as.swap_stmt.right;
    if (l->type == AST_EXPR_INDEX && r->type == AST_EXPR_INDEX && l->as.index_expr.arr_name &&
        r->as.index_expr.arr_name && strcmp(l->as.index_expr.arr_name, r->as.index_expr.arr_name) == 0) {
      EnlngVal c = iget(it, f, l->as.index_expr.arr_name, n->line);
      int64_t a = enlng_val_to_int(ieval(it, f, l->as.index_expr.index_expr));
      int64_t b = enlng_val_to_int(ieval(it, f, r->as.index_expr.index_expr));
      enlng_list_swap(c, a, b);
      return EX_OK;
    }
    int base = it->ntmp;
    EnlngVal lv = ieval(it, f, l);
    iroot(it, lv);
    EnlngVal rv = ieval(it, f, r);
    iroot(it, rv);
    iassign(it, f, l, rv);
    iassign(it, f, r, lv);
    it->ntmp = base;
    return EX_OK;
  }

  case AST_REVERSE_STMT: {
    IVar *v = ilookup(f, n->as.reverse_stmt.target_name);
    if (!v) {
      ifail(it, n->line, "I don't know a name '%s' here.", n->as.reverse_stmt.target_name);
      return EX_OK;
    }
    v->val = enlng_val_reverse(v->val);
    return EX_OK;
  }

  case AST_ARRANGE_STMT: {
    EnlngVal idx = ieval(it, f, n->as.arrange_stmt.indices_expr);
    IVar *v = ilookup(f, n->as.arrange_stmt.target_name);
    if (!v) {
      ifail(it, n->line, "I don't know a name '%s' here.", n->as.arrange_stmt.target_name);
      return EX_OK;
    }
    v->val = enlng_val_arrange(v->val, idx);
    return EX_OK;
  }

  case AST_SORT: {
    IVar *v = ilookup(f, n->as.sort_stmt.target_name);
    if (!v) {
      ifail(it, n->line, "I don't know a name '%s' here.", n->as.sort_stmt.target_name);
      return EX_OK;
    }
    enlng_list_sort(v->val, n->as.sort_stmt.descending);
    return EX_OK;
  }

  case AST_SHOW:
    for (int i = 0; i < n->as.show_stmt.count; i++) {
      EnlngVal v = ieval(it, f, n->as.show_stmt.items[i]);
      if (it->failed)
        return EX_OK;
      enlng_print_val(v);
      if (i < n->as.show_stmt.count - 1)
        printf(" ");
    }
    printf("\n");
    return EX_OK;

  case AST_ASK:
    idefine(f, n->as.ask_stmt.var_name,
            enlng_ask(n->as.ask_stmt.prompt ? n->as.ask_stmt.prompt : ""));
    return EX_OK;

  case AST_EXPR_STMT:
    (void)ieval(it, f, n->as.expr_stmt.expr);
    return EX_OK;

  case AST_DEFER:
    ipush_defer(f, n);
    return EX_OK;

  default: /* AST_USE is already merged by the parser; functions are collected up front */
    return EX_OK;
  }
}

/* ------------------------------------------------------------------ run */

static void interp_report(Interp *it) {
  const char *banner = enlng_try_stack.eg_type[0] ? enlng_try_stack.eg_type : "RuntimeError";
  fflush(stdout);
  fprintf(stderr, "\n-- Enlang %s --------------------------------------------------\n", banner);
  fprintf(stderr, "Location: %s:%d\n\n", it->file, it->err_line > 0 ? it->err_line : 1);
  if (it->source && it->err_line > 0) {
    const char *p = it->source;
    int line = 1;
    while (*p && line < it->err_line) {
      if (*p == '\n')
        line++;
      p++;
    }
    const char *e = p;
    while (*e && *e != '\n' && *e != '\r')
      e++;
    fprintf(stderr, "  %3d | %.*s\n\n", it->err_line, (int)(e - p), p);
  }
  fprintf(stderr, "What: %s\n", it->err);
  if (enlng_last_trace[0] != '\0')
    fprintf(stderr, "Trace:\n%s", enlng_last_trace);
  fprintf(stderr, "------------------------------------------------------------------------\n\n");
}

typedef struct {
  ASTNode *prog;
  const char *file;
  const char *source;
  int rc;
} InterpJob;

/* The runtime calls a function value through this (serve calls the
 * program's function for each request). */
static ENLNG_TLS Interp *g_hook_interp = NULL;
static Interp *g_main_interp;

/* A line of run together, in its own thread with its own Interp. */
static EnlngVal interp_thread_call(EnlngVal f, char *err, size_t errsz, int *failed) {
  Interp t;
  memset(&t, 0, sizeof(t));
  Interp *m = g_main_interp;
  t.prog = m->prog;
  t.file = m->file;
  t.source = m->source;
  t.globals = m->globals;
  t.line = m->line;
  Interp *prev_hook = g_hook_interp;
  g_hook_interp = &t;
  t.ret = f;
  EnlngThread *th = enlng_thread_register(interp_mark_thread_roots, &t);
  EnlngVal r = enlng_make_null();
  int saved_trace = enlng_trace_depth();
  EnlngRootFrame * volatile saved_roots = enlng_native_roots;
  enlng_trace_restore(0);
  enlng_try_stack.eg_depth = 1;
  if (setjmp(enlng_try_stack.eg_jb[0]) == 0)
    r = icall_value(&t, f.as.fn, NULL, 0, t.line);
  else {
    enlng_native_roots = saved_roots;
    ifail(&t, t.line, "%s", enlng_try_stack.eg_msg);
  }
  enlng_native_roots = saved_roots;
  enlng_try_stack.eg_depth = 0;
  enlng_trace_restore(saved_trace);
  if (t.failed) {
    *failed = 1;
    snprintf(err, errsz, "%s", t.err);
    r = enlng_make_null();
  }
  t.ret = r;
  enlng_thread_publish_ret(r);
  enlng_thread_unregister(th);
  g_hook_interp = prev_hook;
  free(t.frames);
  free(t.tmp);
  return r;
}
static EnlngVal interp_call_hook(EnlngVal f, int argc, EnlngVal *a) {
  Interp *it = g_hook_interp;
  if (!it) {
    enlng_throw("Callback called outside an active interpreter.");
    return enlng_make_null();
  }
  int saved_frames = it->nframes;
  int saved_tmp = it->ntmp;
  int saved_depth = it->depth;
  bool *saved_sorted = it->sorted;
  int saved_line = it->line;
  int saved_trace = enlng_trace_depth();
  EnlngRootFrame * volatile saved_roots = enlng_native_roots;
  int base = enlng_try_stack.eg_depth;
  if (base < ENLNG_MAX_TRY) {
    enlng_try_stack.eg_depth = base + 1;
    if (setjmp(enlng_try_stack.eg_jb[base]) == 0) {
      EnlngVal r = icall_value(it, f.as.fn, a, argc, it->line);
      enlng_try_stack.eg_depth = base;
      if (it->failed) {
        char msg[512];
        snprintf(msg, sizeof(msg), "%s", it->err);
        it->failed = false;
        it->nframes = saved_frames;
        it->ntmp = saved_tmp;
        it->depth = saved_depth;
        it->sorted = saved_sorted;
        it->line = saved_line;
        enlng_native_roots = saved_roots;
        enlng_trace_restore(saved_trace);
        enlng_throw(msg);
      }
      return r;
    }
    enlng_try_stack.eg_depth = base;
    it->failed = false;
    it->nframes = saved_frames;
    it->ntmp = saved_tmp;
    it->depth = saved_depth;
    it->sorted = saved_sorted;
    it->line = saved_line;
    enlng_native_roots = saved_roots;
    enlng_trace_restore(saved_trace);
    enlng_throw(enlng_try_stack.eg_msg);
  }
  EnlngVal r = icall_value(it, f.as.fn, a, argc, it->line);
  if (it->failed) {
    fflush(stdout);
    exit(1);
  }
  return r;
}

static int interp_main(InterpJob *job) {
  Interp it;
  memset(&it, 0, sizeof(it));
  g_hook_interp = &it;
  g_main_interp = &it;
  enlng_call_hook = interp_call_hook;
  enlng_thread_call_hook = interp_thread_call;
  it.prog = job->prog;
  it.file = job->file;
  it.source = job->source;

  enlng_console_utf8();
  enlng_trace_restore(0);
  enlng_trace_push("<main>", 1);
  IFrame top = {0};
  it.globals = &top;
  ipush_frame(&it, &top);
  EnlngThread *th = enlng_thread_register(interp_mark_thread_roots, &it);
  ASTNode *p = job->prog;
  /* An error the runtime throws outside any `try` (such as "a" minus 1)
   * comes back here, so it is reported with its line like any other. */
  enlng_try_stack.eg_depth = 1;
  if (setjmp(enlng_try_stack.eg_jb[0]) == 0) {
    for (int i = 0; i < p->as.program.count && !it.failed; i++) {
      ASTNode *s = p->as.program.statements[i];
      if (!s || s->type == AST_FUNCTION)
        continue;
      if (iexec(&it, &top, s) == EX_RETURN)
        break;
    }
  } else {
    char tsave[64];
    snprintf(tsave, sizeof(tsave), "%s",
             enlng_try_stack.eg_type[0] ? enlng_try_stack.eg_type : "RuntimeError");
    ifail(&it, it.line, "%s", enlng_try_stack.eg_msg);
    snprintf(enlng_try_stack.eg_type, sizeof(enlng_try_stack.eg_type), "%s", tsave);
  }
  enlng_try_stack.eg_depth = 0;
  if (top.defer_n > 0) {
    bool saved_failed = it.failed;
    it.failed = false;
    if (setjmp(enlng_try_stack.eg_jb[0]) == 0) {
      enlng_try_stack.eg_depth = 1;
      idrain_defers(&it, &top, 0);
    }
    enlng_try_stack.eg_depth = 0;
    if (!it.failed)
      it.failed = saved_failed;
  }
  enlng_thread_unregister(th);
  g_hook_interp = NULL;
  g_main_interp = NULL;
  enlng_trace_restore(0);
  free(top.defers);
  free(top.v);
  fflush(stdout);
  if (it.failed) {
    interp_report(&it);
    return 1;
  }
  return 0;
}

#ifdef _WIN32
static DWORD WINAPI interp_thread(LPVOID arg) {
  InterpJob *job = (InterpJob *)arg;
  job->rc = interp_main(job);
  return 0;
}
#else
static void *interp_thread(void *arg) {
  InterpJob *job = (InterpJob *)arg;
  job->rc = interp_main(job);
  return NULL;
}
#endif

/* Deeply recursive programs need more stack than the default, so the
 * interpreter runs on a thread with a large reserved stack. */
int enlng_interp_run(ASTNode *prog, const char *file, const char *source) {
  if (!g_dbg.on)
    return enlng_vm_run(prog, file, source);
  InterpJob job;
  job.prog = prog;
  job.file = file;
  job.source = source;
  job.rc = 0;
#ifdef _WIN32
  HANDLE h = CreateThread(NULL, INTERP_STACK_BYTES, interp_thread, &job,
                          STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
  if (!h)
    return interp_main(&job);
  WaitForSingleObject(h, INFINITE);
  CloseHandle(h);
#else
  pthread_attr_t attr;
  pthread_t th;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, INTERP_STACK_BYTES);
  if (pthread_create(&th, &attr, interp_thread, &job) != 0) {
    pthread_attr_destroy(&attr);
    return interp_main(&job);
  }
  pthread_attr_destroy(&attr);
  pthread_join(th, NULL);
#endif
  return job.rc;
}

/* ---------------------------------------------------------------------
 * Interactive mode: `enlng` with no file. Each input is added to the
 * program so far, which is read again; only the new lines run, and the
 * names made before keep their values.
 * ------------------------------------------------------------------ */
static char *repl_read_line(const char *prompt) {
  printf("%s", prompt);
  fflush(stdout);
  char buf[4096];
  if (!fgets(buf, sizeof(buf), stdin))
    return NULL;
  size_t n = strlen(buf);
  while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'))
    buf[--n] = '\0';
  return enlng_strdup(buf);
}

static int repl_main(void) {
  Interp it;
  memset(&it, 0, sizeof(it));
  g_hook_interp = &it;
  g_main_interp = &it;
  enlng_call_hook = interp_call_hook;
  enlng_thread_call_hook = interp_thread_call;
  it.file = "input";
  enlng_console_utf8();
  IFrame top = {0};
  it.globals = &top;
  ipush_frame(&it, &top);
  EnlngThread *th = enlng_thread_register(interp_mark_thread_roots, &it);

  size_t cap = 4096, len = 0;
  char *src = (char *)malloc(cap);
  len = (size_t)sprintf(src, "type enlng\n");
  int done = 0; /* statements of the program so far that have run */

  printf("Enlng %s interactive mode. Write a line and press Enter; "
         "'exit' leaves.\n", ENLNG_VERSION);
  for (;;) {
    char *line = repl_read_line("enlng> ");
    if (!line)
      break;
    const char *s = line;
    while (*s == ' ' || *s == '\t')
      s++;
    if (strcmp(s, "exit") == 0 || strcmp(s, "quit") == 0) {
      free(line);
      break;
    }
    if (!*s) {
      free(line);
      continue;
    }
    /* a line ending in ':' opens a block: read until an empty line */
    size_t ilen = strlen(line);
    char *input = (char *)malloc(ilen + 2);
    sprintf(input, "%s\n", line);
    if (ilen > 0 && line[ilen - 1] == ':') {
      for (;;) {
        char *more = repl_read_line("  ...  ");
        if (!more || !more[0]) {
          free(more);
          break;
        }
        size_t ml = strlen(more);
        input = (char *)realloc(input, strlen(input) + ml + 2);
        strcat(input, more);
        strcat(input, "\n");
        free(more);
      }
    }
    free(line);

    size_t need = len + strlen(input) + 1;
    char *cand = (char *)malloc(need);
    memcpy(cand, src, len);
    strcpy(cand + len, input);

    Lexer lx;
    lexer_init(&lx, cand);
    lexer_tokenize(&lx);
    Parser ps;
    parser_init(&ps, lx.tokens, lx.token_count);
    g_lift_counter = 0;
    g_hidden_n = 0;
    ASTNode *prog = parser_parse_program(&ps);
    if (ps.has_error || !prog) {
      printf("Problem: %s\n", ps.error_msg);
      free(cand);
      free(input);
      continue;
    }

    it.prog = prog;
    it.source = cand;
    it.failed = false;
    int idx = 0, ran = done;
    int total = 0;
    for (int i = 0; i < prog->as.program.count; i++)
      if (prog->as.program.statements[i] &&
          prog->as.program.statements[i]->type != AST_FUNCTION)
        total++;
    EnlngRootFrame * volatile saved_roots = enlng_native_roots;
    enlng_try_stack.eg_depth = 1;
    if (setjmp(enlng_try_stack.eg_jb[0]) == 0) {
      for (int i = 0; i < prog->as.program.count && !it.failed; i++) {
        ASTNode *st = prog->as.program.statements[i];
        if (!st || st->type == AST_FUNCTION)
          continue;
        if (idx++ < done)
          continue;
        /* a line that is only a value shows the value */
        if (idx == total && st->type == AST_EXPR_STMT) {
          it.line = st->line;
          EnlngVal v = ieval(&it, &top, st->as.expr_stmt.expr);
          if (!it.failed && v.type != ENLNG_VAL_NULL) {
            enlng_print_val(v);
            printf("\n");
          }
        } else {
          iexec(&it, &top, st);
        }
        ran = idx;
      }
    } else {
      enlng_native_roots = saved_roots;
      ifail(&it, it.line, "%s", enlng_try_stack.eg_msg);
    }
    enlng_native_roots = saved_roots;
    enlng_try_stack.eg_depth = 0;
    fflush(stdout);
    if (it.failed) {
      printf("Problem: %s\n", it.err);
      it.failed = false;
      free(cand);
    } else {
      done = ran > total ? total : total;
      if (need > cap) {
        while (need > cap)
          cap *= 2;
        src = (char *)realloc(src, cap);
      }
      memcpy(src, cand, need);
      len = need - 1;
    }
    free(input);
  }
  enlng_thread_unregister(th);
  g_hook_interp = NULL;
  g_main_interp = NULL;
  printf("\n");
  return 0;
}

#ifdef _WIN32
static DWORD WINAPI repl_thread(LPVOID arg) {
  *(int *)arg = repl_main();
  return 0;
}
#else
static void *repl_thread(void *arg) {
  *(int *)arg = repl_main();
  return NULL;
}
#endif

int enlng_repl(void) {
  int rc = 0;
#ifdef _WIN32
  HANDLE h = CreateThread(NULL, INTERP_STACK_BYTES, repl_thread, &rc,
                          STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
  if (!h)
    return repl_main();
  WaitForSingleObject(h, INFINITE);
  CloseHandle(h);
#else
  pthread_t th;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, INTERP_STACK_BYTES);
  if (pthread_create(&th, &attr, repl_thread, &rc) != 0) {
    pthread_attr_destroy(&attr);
    return repl_main();
  }
  pthread_attr_destroy(&attr);
  pthread_join(th, NULL);
#endif
  return rc;
}
