/*
 * =====================================================================
 *   ENLANG SOVEREIGN PROGRAMMING LANGUAGE COMPILER (Pure C99 Native)
 *   src/enlng_codegen.c - Pure ANSI C99 Code Generator
 * =====================================================================
 */

#include "enlng_codegen.h"
#include "enlangg_version.h"
#include <math.h>
#include <stdarg.h>

void codegen_init(CodeGen *cg) {
  cg->capacity = 4096;
  cg->size = 0;
  cg->buffer = (char *)malloc(cg->capacity);
  cg->buffer[0] = '\0';
  cg->indent_level = 0;
  cg->current_pair_list[0] = '\0';
  cg->in_pair_loop = false;
  cg->temp_var_id = 0;
  cg->try_nest = 0;
  cg->loop_depth = 0;
  cg->program = NULL;
  cg->scope_vars = NULL;
  cg->scope_var_count = 0;
  cg->scope_var_cap = 0;
}

static void scope_clear(CodeGen *cg) {
  for (int i = 0; i < cg->scope_var_count; i++) {
    free(cg->scope_vars[i]);
  }
  cg->scope_var_count = 0;
}

static void scope_add(CodeGen *cg, const char *name) {
  if (!name)
    return;
  for (int i = 0; i < cg->scope_var_count; i++) {
    if (strcmp(cg->scope_vars[i], name) == 0)
      return;
  }
  if (cg->scope_var_count >= cg->scope_var_cap) {
    cg->scope_var_cap = (cg->scope_var_cap == 0) ? 32 : cg->scope_var_cap * 2;
    cg->scope_vars =
        (char **)realloc(cg->scope_vars, sizeof(char *) * cg->scope_var_cap);
  }
  cg->scope_vars[cg->scope_var_count++] = enlng_strdup(name);
}

static bool scope_has(CodeGen *cg, const char *name) {
  if (!name)
    return false;
  for (int i = 0; i < cg->scope_var_count; i++) {
    if (strcmp(cg->scope_vars[i], name) == 0)
      return true;
  }
  return false;
}

static bool is_user_function(ASTNode *program, const char *name) {
  if (!program || program->type != AST_PROGRAM)
    return false;
  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *stmt = program->as.program.statements[i];
    if (stmt && stmt->type == AST_FUNCTION) {
      if (strcmp(stmt->as.func_def.name, name) == 0)
        return true;
    }
  }
  return false;
}

/* The table of built-ins is the runtime's (ENLNG_BUILTINS). */
static bool is_builtin_func(const char *name) {
  return enlng_builtin_arity(name) >= 0;
}

/* A name made at the top of the program (a file-level variable). */
static bool is_global_decl(CodeGen *cg, const char *name) {
  ASTNode *program = cg->program;
  if (!name || !program || program->type != AST_PROGRAM)
    return false;
  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *s = program->as.program.statements[i];
    if (s && s->type == AST_DECLARATION && s->as.decl.name &&
        strcmp(s->as.decl.name, name) == 0)
      return true;
  }
  return false;
}

static bool scope_has(CodeGen *cg, const char *name);

/* Loop names (for each item / for i from) of the loops being generated now.
   They are variables inside their loop, so op(7) in `for each op in ops`
   calls the function op holds. */
static const char *loop_names[256];
static int loop_name_count = 0;

static void loop_name_push(const char *name) {
  if (loop_name_count < 256)
    loop_names[loop_name_count] = name;
  loop_name_count++;
}

static void loop_name_pop(void) { loop_name_count--; }

/* Names the function being generated declared with `global`. */
static const char *fn_globals[64];
static int fn_global_count = 0;

/* Loop GC save-point IDs indexed by loop_depth - 1, and main() vs function flag. */
static int loop_outer_gc_ids[64];
static int loop_iter_gc_ids[64];
static bool cg_in_main = false;

static bool fn_global_has(const char *name) {
  for (int i = 0; i < fn_global_count && i < 64; i++)
    if (strcmp(fn_globals[i], name) == 0)
      return true;
  return false;
}

/* A name that is a variable where it is used, rather than a function name. */
static bool is_known_var(CodeGen *cg, const char *name) {
  for (int i = 0; i < loop_name_count && i < 256; i++)
    if (loop_names[i] && strcmp(loop_names[i], name) == 0)
      return true;
  return scope_has(cg, name) || is_global_decl(cg, name);
}

/* Inputs a built-in takes, or -1 for a name that is not a built-in. */
static int builtin_arity(const char *name) { return enlng_builtin_arity(name); }

void codegen_free(CodeGen *cg) {
  if (cg->buffer) {
    free(cg->buffer);
    cg->buffer = NULL;
  }
  scope_clear(cg);
  if (cg->scope_vars) {
    free(cg->scope_vars);
    cg->scope_vars = NULL;
  }
  cg->scope_var_count = 0;
  cg->scope_var_cap = 0;
}

static void emit(CodeGen *cg, const char *fmt, ...) {
  char buf[1024];
  va_list args;
  va_start(args, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, args);
  va_end(args);

  if (n < 0)
    return;

  if (cg->size + n + 1 >= cg->capacity) {
    cg->capacity = (cg->capacity + n) * 2;
    cg->buffer = (char *)realloc(cg->buffer, cg->capacity);
  }
  memcpy(cg->buffer + cg->size, buf, n);
  cg->size += n;
  cg->buffer[cg->size] = '\0';
}

static void emit_indent(CodeGen *cg) {
  for (int i = 0; i < cg->indent_level; i++) {
    emit(cg, "    ");
  }
}

static void emit_escaped_string(CodeGen *cg, const char *str) {
  emit(cg, "\"");
  if (str) {
    for (const char *p = str; *p; p++) {
      if (*p == '\\')
        emit(cg, "\\\\");
      else if (*p == '\"')
        emit(cg, "\\\"");
      else if (*p == '\n')
        emit(cg, "\\n");
      else if (*p == '\r')
        emit(cg, "\\r");
      else if (*p == '\t')
        emit(cg, "\\t");
      else
        emit(cg, "%c", *p);
    }
  }
  emit(cg, "\"");
}

/* The C name of an Enlng name. Every name gets the v_ prefix, so a program
 * can use names such as int, for, argc or main without breaking the C code.
 * Rotating buffers let one emit() call take several names. */
static const char *cn(const char *name) {
  static char bufs[4][300];
  static int next = 0;
  char *b = bufs[next];
  next = (next + 1) % 4;
  snprintf(b, sizeof(bufs[0]), "v_%s", name ? name : "");
  return b;
}

/* Forward declarations */
static void generate_expression(CodeGen *cg, ASTNode *node);
/* The list or map an index assignment writes into: a plain name, or for a
   nested assignment such as g[1][2] = v the expression g[1]. */
static void emit_mutation_container(CodeGen *cg, ASTNode *n) {
  if (n->as.index_mutation.target_expr)
    generate_expression(cg, n->as.index_mutation.target_expr);
  else
    emit(cg, "%s", cn(n->as.index_mutation.arr_name));
}

static void generate_statement(CodeGen *cg, ASTNode *node);

static ASTNode *find_user_function(ASTNode *program, const char *name) {
  if (!program || program->type != AST_PROGRAM)
    return NULL;
  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *s = program->as.program.statements[i];
    if (s && s->type == AST_FUNCTION && strcmp(s->as.func_def.name, name) == 0)
      return s;
  }
  return NULL;
}

/* prefix + name(arg, arg, ...). A function with defaults gets null for the
 * inputs left out; a call with the wrong number of inputs stops the program
 * when it runs, as it does in the interpreter. */
static void emit_direct_call(CodeGen *cg, ASTNode *n, const char *prefix) {
  const char *fname = n->as.call_expr.func_name;
  int argc = n->as.call_expr.arg_count;
  int lo = argc, hi = argc;
  bool user = strcmp(prefix, "enlng_user_") == 0;
  if (user) {
    ASTNode *fn = find_user_function(cg->program, fname);
    if (fn) {
      hi = fn->as.func_def.param_count - fn->as.func_def.hidden_count;
      lo = fn->as.func_def.has_defaults ? fn->as.func_def.min_count : hi;
    }
  } else if (builtin_arity(fname) >= 0) {
    lo = hi = builtin_arity(fname);
  }
  if (argc < lo || argc > hi) {
    emit(cg, "(enlng_wrong_arity_range(\"%s\", %d, %d, %d), enlng_make_null())",
         fname, lo, hi, argc);
    return;
  }
  if (argc >= 2) {
    int cid = cg->temp_var_id++;
    emit(cg, "({ int _gcsc%d = _gc_frame.count; ", cid);
    for (int i = 0; i < argc; i++) {
      emit(cg, "EnlngVal _ca%d_%d = ", cid, i);
      generate_expression(cg, n->as.call_expr.args[i]);
      emit(cg, "; _gc_slots[_gc_frame.count++] = &_ca%d_%d; ", cid, i);
    }
    emit(cg, "EnlngVal _cr%d = %s%s(", cid, prefix, fname);
    for (int i = 0; i < hi; i++) {
      if (i < argc)
        emit(cg, "_ca%d_%d", cid, i);
      else
        emit(cg, "enlng_make_null()");
      if (i < hi - 1)
        emit(cg, ", ");
    }
    emit(cg, "); _gc_frame.count = _gcsc%d; _cr%d; })", cid, cid);
    return;
  }
  emit(cg, "%s%s(", prefix, fname);
  for (int i = 0; i < hi; i++) {
    if (i < argc)
      generate_expression(cg, n->as.call_expr.args[i]);
    else
      emit(cg, "enlng_make_null()");
    if (i < hi - 1)
      emit(cg, ", ");
  }
  emit(cg, ")");
}

/* Calls the function held by the variable named like the call. */
static void emit_value_call(CodeGen *cg, ASTNode *n) {
  const char *fname = n->as.call_expr.func_name;
  int argc = n->as.call_expr.arg_count;
  if (argc == 0) {
    emit(cg, "enlng_call_value(%s, \"%s\", 0, NULL)", cn(fname), fname);
    return;
  }
  if (argc >= 2) {
    int cid = cg->temp_var_id++;
    emit(cg, "({ int _gcsc%d = _gc_frame.count; ", cid);
    for (int i = 0; i < argc; i++) {
      emit(cg, "EnlngVal _ca%d_%d = ", cid, i);
      generate_expression(cg, n->as.call_expr.args[i]);
      emit(cg, "; _gc_slots[_gc_frame.count++] = &_ca%d_%d; ", cid, i);
    }
    emit(cg, "EnlngVal _cr%d = enlng_call_value(%s, \"%s\", %d, (EnlngVal[]){",
         cid, cn(fname), fname, argc);
    for (int i = 0; i < argc; i++) {
      emit(cg, "_ca%d_%d%s", cid, i, i < argc - 1 ? ", " : "");
    }
    emit(cg, "}); _gc_frame.count = _gcsc%d; _cr%d; })", cid, cid);
    return;
  }
  emit(cg, "enlng_call_value(%s, \"%s\", %d, (EnlngVal[]){", cn(fname), fname, argc);
  generate_expression(cg, n->as.call_expr.args[0]);
  emit(cg, "})");
}

static void emit_binary_rooted(CodeGen *cg, const char *fn, bool wrap_bool,
                               bool negate_bool, ASTNode *left, ASTNode *right) {
  int bid = cg->temp_var_id++;
  emit(cg, "({ int _gcsb%d = _gc_frame.count; EnlngVal _bl%d = ", bid, bid);
  generate_expression(cg, left);
  emit(cg, "; _gc_slots[_gc_frame.count++] = &_bl%d; EnlngVal _br%d = ", bid, bid);
  generate_expression(cg, right);
  emit(cg, "; _gc_slots[_gc_frame.count++] = &_br%d; EnlngVal _bres%d = ", bid, bid);
  if (wrap_bool)
    emit(cg, "enlng_make_bool(%s%s(_bl%d, _br%d))", negate_bool ? "!" : "", fn, bid, bid);
  else
    emit(cg, "%s(_bl%d, _br%d)", fn, bid, bid);
  emit(cg, "; _gc_frame.count = _gcsb%d; _bres%d; })", bid, bid);
}

static void generate_expression(CodeGen *cg, ASTNode *n) {
  if (!n) {
    emit(cg, "enlng_make_null()");
    return;
  }

  switch (n->type) {
  case AST_EXPR_LITERAL_INT:
    emit(cg, "enlng_make_int(%lldLL)", (long long)n->as.literal.int_val);
    break;

  case AST_EXPR_LITERAL_FLOAT: {
    double fv = n->as.literal.float_val;
    if (isnan(fv)) {
      emit(cg, "enlng_make_float(0.0 / 0.0)");
    } else if (isinf(fv)) {
      emit(cg, "enlng_make_float(%s)", fv < 0 ? "(-1.0 / 0.0)" : "(1.0 / 0.0)");
    } else {
      char fbuf[64];
      snprintf(fbuf, sizeof(fbuf), "%.17g", fv);
      if (!strchr(fbuf, '.') && !strchr(fbuf, 'e') && !strchr(fbuf, 'E')) {
        size_t fl = strlen(fbuf);
        if (fl + 2 < sizeof(fbuf)) {
          fbuf[fl] = '.';
          fbuf[fl + 1] = '0';
          fbuf[fl + 2] = '\0';
        }
      }
      emit(cg, "enlng_make_float(%s)", fbuf);
    }
    break;
  }

  case AST_EXPR_LITERAL_BOOL:
    emit(cg, "enlng_make_bool(%s)", n->as.literal.bool_val ? "true" : "false");
    break;

  case AST_EXPR_TERNARY:
    emit(cg, "(enlng_is_truthy(");
    generate_expression(cg, n->as.ternary.cond);
    emit(cg, ") ? (");
    generate_expression(cg, n->as.ternary.yes);
    emit(cg, ") : (");
    generate_expression(cg, n->as.ternary.no);
    emit(cg, "))");
    break;

  case AST_EXPR_LITERAL_NULL:
    emit(cg, "enlng_make_null()");
    break;

  case AST_EXPR_LITERAL_STRING:
    emit(cg, "enlng_make_string(");
    emit_escaped_string(cg, n->as.literal.string_val ? n->as.literal.string_val
                                                     : "");
    emit(cg, ")");
    break;

  case AST_EXPR_VARIABLE:
    /* the name of a function, where no variable has that name, is a value */
    if (!is_known_var(cg, n->as.variable.name) &&
        is_user_function(cg->program, n->as.variable.name))
      emit(cg, "enlng_make_func(\"%s\")", n->as.variable.name);
    else if (!is_known_var(cg, n->as.variable.name) &&
             strcmp(n->as.variable.name, "pi") == 0)
      emit(cg, "enlng_make_float(3.14159265358979323846)");
    else if (!is_known_var(cg, n->as.variable.name) &&
             is_builtin_func(n->as.variable.name))
      emit(cg, "enlng_make_builtin_func(\"%s\")", n->as.variable.name);
    else
      emit(cg, "%s", cn(n->as.variable.name));
    break;

  case AST_EXPR_INDEX:
    emit(cg, "enlng_container_get(");
    if (n->as.index_expr.target) {
      generate_expression(cg, n->as.index_expr.target);
    } else {
      emit(cg, "%s", cn(n->as.index_expr.arr_name));
    }
    emit(cg, ", ");
    generate_expression(cg, n->as.index_expr.index_expr);
    emit(cg, ")");
    break;

  case AST_EXPR_FIELD:
    if (n->as.field_expr.obj_name && strcmp(n->as.field_expr.obj_name, "pair") == 0) {
      if (strcmp(n->as.field_expr.field_name, "left") == 0)
        emit(cg, "pair_left");
      else if (strcmp(n->as.field_expr.field_name, "right") == 0)
        emit(cg, "pair_right");
      else
        emit(cg, "enlng_make_null()");
    } else {
      emit(cg, "enlng_map_get(");
      if (n->as.field_expr.target) {
        generate_expression(cg, n->as.field_expr.target);
      } else {
        emit(cg, "%s", n->as.field_expr.obj_name ? cn(n->as.field_expr.obj_name) : "enlng_make_null()");
      }
      emit(cg, ", \"%s\")", n->as.field_expr.field_name);
    }
    break;

  case AST_EXPR_COUNT_OF:
    emit(cg, "enlng_make_int(enlng_count_of(");
    generate_expression(cg, n->as.single_target_expr.target);
    emit(cg, "))");
    break;

  case AST_EXPR_COUNT_IN:
    emit(cg, "enlng_make_int(enlng_count_in(");
    generate_expression(cg, n->as.count_in_expr.target);
    emit(cg, ", ");
    generate_expression(cg, n->as.count_in_expr.container);
    emit(cg, "))");
    break;

  case AST_EXPR_SPLIT:
    emit(cg, "enlng_builtin_split(");
    generate_expression(cg, n->as.count_in_expr.target);
    emit(cg, ", ");
    generate_expression(cg, n->as.count_in_expr.container);
    emit(cg, ")");
    break;

  case AST_EXPR_JOIN:
    emit(cg, "enlng_builtin_join(");
    generate_expression(cg, n->as.count_in_expr.target);
    emit(cg, ", ");
    generate_expression(cg, n->as.count_in_expr.container);
    emit(cg, ")");
    break;

  case AST_EXPR_REPLACE:
    emit(cg, "enlng_phrase_replace(");
    generate_expression(cg, n->as.replace_expr.target);
    emit(cg, ", ");
    generate_expression(cg, n->as.replace_expr.replacement);
    emit(cg, ", ");
    generate_expression(cg, n->as.replace_expr.container);
    emit(cg, ")");
    break;

  case AST_EXPR_FIND:
    emit(cg, "enlng_builtin_find(");
    generate_expression(cg, n->as.count_in_expr.target);
    emit(cg, ", ");
    generate_expression(cg, n->as.count_in_expr.container);
    emit(cg, ")");
    break;

  case AST_EXPR_TRIM:
    emit(cg, "enlng_builtin_trim(");
    generate_expression(cg, n->as.single_target_expr.target);
    emit(cg, ")");
    break;

  case AST_EXPR_TO_UPPER:
    emit(cg, "enlng_builtin_to_upper(");
    generate_expression(cg, n->as.single_target_expr.target);
    emit(cg, ")");
    break;

  case AST_EXPR_TO_LOWER:
    emit(cg, "enlng_builtin_to_lower(");
    generate_expression(cg, n->as.single_target_expr.target);
    emit(cg, ")");
    break;

  case AST_EXPR_SUM:
    emit(cg, "enlng_builtin_sum(");
    generate_expression(cg, n->as.single_target_expr.target);
    emit(cg, ")");
    break;

  case AST_EXPR_AVG:
    emit(cg, "enlng_builtin_avg(");
    generate_expression(cg, n->as.single_target_expr.target);
    emit(cg, ")");
    break;

  case AST_EXPR_MAX:
    emit(cg, "enlng_builtin_list_max(");
    generate_expression(cg, n->as.single_target_expr.target);
    emit(cg, ")");
    break;

  case AST_EXPR_MIN:
    emit(cg, "enlng_builtin_list_min(");
    generate_expression(cg, n->as.single_target_expr.target);
    emit(cg, ")");
    break;

  case AST_EXPR_REVERSE:
    emit(cg, "enlng_val_reverse(");
    generate_expression(cg, n->as.single_target_expr.target);
    emit(cg, ")");
    break;

  case AST_EXPR_LAMBDA: { /* a function value that keeps outer values */
    ASTNode *fn = n->as.lambda_expr.fn;
    int k = n->as.lambda_expr.ncap;
    emit(cg, "enlng_make_closure(\"%s\", \"%s\", false, %d, ", fn->as.func_def.name,
         fn->as.func_def.shown, k);
    if (k == 0) {
      emit(cg, "NULL)");
      break;
    }
    emit(cg, "(EnlngVal[]){");
    for (int i = 0; i < k; i++) {
      const char *cap = n->as.lambda_expr.caps[i];
      emit(cg, "%s%s", is_known_var(cg, cap) ? cn(cap) : "enlng_make_null()",
           i < k - 1 ? ", " : "");
    }
    emit(cg, "})");
    break;
  }
  case AST_EXPR_LIST_LITERAL: {
    int lid = cg->temp_var_id++;
    emit(cg, "({ int _gcsl%d = _gc_frame.count; EnlngVal _nlv%d = enlng_make_list(enlng_list_create()); _gc_slots[_gc_frame.count++] = &_nlv%d; ",
         lid, lid, lid);
    for (int i = 0; i < n->as.list_literal.count; i++) {
      emit(cg, "enlng_list_push(_nlv%d.as.l, ", lid);
      generate_expression(cg, n->as.list_literal.elements[i]);
      emit(cg, "); ");
    }
    emit(cg, "_gc_frame.count = _gcsl%d; _nlv%d; })", lid, lid);
    break;
  }

  case AST_EXPR_MAP_LITERAL: {
    int mid = cg->temp_var_id++;
    emit(cg, "({ int _gcsm%d = _gc_frame.count; EnlngVal _nm%d = enlng_make_map(enlng_map_create()); _gc_slots[_gc_frame.count++] = &_nm%d; ",
         mid, mid, mid);
    for (int i = 0; i < n->as.map_literal.count; i++) {
      emit(cg, "enlng_map_set(_nm%d, \"%s\", ", mid, n->as.map_literal.keys[i]);
      generate_expression(cg, n->as.map_literal.values[i]);
      emit(cg, "); ");
    }
    emit(cg, "_gc_frame.count = _gcsm%d; _nm%d; })", mid, mid);
    break;
  }

  case AST_EXPR_BINARY:
    switch (n->as.binary_expr.op) {
    case ENLNG_TOKEN_ADD:
      emit_binary_rooted(cg, "enlng_val_add", false, false,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_SUB:
      emit_binary_rooted(cg, "enlng_val_sub", false, false,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_MUL:
      emit_binary_rooted(cg, "enlng_val_mul", false, false,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_DIV:
      emit_binary_rooted(cg, "enlng_val_div", false, false,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_MOD:
      emit_binary_rooted(cg, "enlng_val_mod", false, false,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_EQ:
      emit_binary_rooted(cg, "enlng_vals_equal", true, false,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_NEQ:
      emit_binary_rooted(cg, "enlng_vals_equal", true, true,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_GT:
      emit_binary_rooted(cg, "enlng_vals_gt", true, false,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_LT:
      emit_binary_rooted(cg, "enlng_vals_lt", true, false,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_GTE:
      emit_binary_rooted(cg, "enlng_vals_gte", true, false,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_LTE:
      emit_binary_rooted(cg, "enlng_vals_lte", true, false,
                         n->as.binary_expr.left, n->as.binary_expr.right);
      break;
    case ENLNG_TOKEN_AND:
      emit(cg, "enlng_make_bool(enlng_is_truthy(");
      generate_expression(cg, n->as.binary_expr.left);
      emit(cg, ") && enlng_is_truthy(");
      generate_expression(cg, n->as.binary_expr.right);
      emit(cg, "))");
      break;
    case ENLNG_TOKEN_OR:
      emit(cg, "enlng_make_bool(enlng_is_truthy(");
      generate_expression(cg, n->as.binary_expr.left);
      emit(cg, ") || enlng_is_truthy(");
      generate_expression(cg, n->as.binary_expr.right);
      emit(cg, "))");
      break;
    default:
      emit(cg, "enlng_make_null()");
      break;
    }
    break;

  case AST_EXPR_UNARY:
    if (n->as.unary_expr.op == ENLNG_TOKEN_NOT) {
      emit(cg, "enlng_make_bool(!enlng_is_truthy(");
      generate_expression(cg, n->as.unary_expr.operand);
      emit(cg, "))");
    } else if (n->as.unary_expr.op == ENLNG_TOKEN_SUB) {
      emit(cg, "enlng_val_sub(enlng_make_int(0), ");
      generate_expression(cg, n->as.unary_expr.operand);
      emit(cg, ")");
    }
    break;

  case AST_EXPR_CALL: {
    const char *fname = n->as.call_expr.func_name;
    bool user = !n->as.call_expr.builtin_only && is_user_function(cg->program, fname);
    bool builtin = is_builtin_func(fname);
    if (!n->as.call_expr.builtin_only && !user && is_known_var(cg, fname)) {
      /* a name that holds a function: g(x) inside apply(g, x). When a
         built-in has the same name, it is used unless the name holds a
         function, as in the interpreter. */
      if (builtin && builtin_arity(fname) == n->as.call_expr.arg_count) {
        emit(cg, "(%s.type == ENLNG_VAL_FUNC ? ", cn(fname));
        emit_value_call(cg, n);
        emit(cg, " : ");
        emit_direct_call(cg, n, "enlng_builtin_");
        emit(cg, ")");
      } else {
        emit_value_call(cg, n);
      }
    } else if (n->as.call_expr.builtin_only || (!user && builtin)) {
      emit_direct_call(cg, n, "enlng_builtin_");
    } else {
      emit_direct_call(cg, n, "enlng_user_");
    }
    break;
  }

  default:
    emit(cg, "enlng_make_null()");
    break;
  }
}

static void generate_statement_inner(CodeGen *cg, ASTNode *n);

/* Loops remember how many `try` bodies were open when they began. */
static void generate_statement(CodeGen *cg, ASTNode *n) {
  bool loop = n && (n->type == AST_FOR_RANGE || n->type == AST_FOR_PAIR ||
                    n->type == AST_FOR_EACH || n->type == AST_REPEAT_WHILE ||
                    n->type == AST_REPEAT_UNTIL || n->type == AST_REPEAT_TIMES);
  if (loop) {
    if (cg->loop_depth < 64)
      cg->loop_try_base[cg->loop_depth] = cg->try_nest;
    cg->loop_depth++;
  }
  generate_statement_inner(cg, n);
  if (loop)
    cg->loop_depth--;
}

static void generate_statement_inner(CodeGen *cg, ASTNode *n) {
  if (!n)
    return;

  switch (n->type) {
  case AST_DECLARATION:
    scope_add(cg, n->as.decl.name);
    emit_indent(cg);
    emit(cg, "EnlngVal %s = ", cn(n->as.decl.name));
    if (n->as.decl.is_frozen)
      emit(cg, "enlng_freeze_val(");
    generate_expression(cg, n->as.decl.init_expr);
    if (n->as.decl.is_frozen)
      emit(cg, ")");
    emit(cg, ";\n");
    emit_indent(cg);
    emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.decl.name));
    break;

  case AST_MUTATION:
    emit_indent(cg);
    if (n->as.mutation.op == ENLNG_TOKEN_INC_BY) {
      emit(cg, "%s = enlng_val_add(%s, ", cn(n->as.mutation.name),
           cn(n->as.mutation.name));
      generate_expression(cg, n->as.mutation.val_expr);
      emit(cg, ");\n");
    } else if (n->as.mutation.op == ENLNG_TOKEN_DEC_BY) {
      emit(cg, "%s = enlng_val_sub(%s, ", cn(n->as.mutation.name),
           cn(n->as.mutation.name));
      generate_expression(cg, n->as.mutation.val_expr);
      emit(cg, ");\n");
    } else {
      /* x = v changes a local x, or the top-level x after `global x`;
         only a new name is declared here */
      if (fn_global_has(n->as.mutation.name) &&
          !scope_has(cg, n->as.mutation.name) &&
          !is_global_decl(cg, n->as.mutation.name)) {
        emit(cg, "enlng_throw(\"There is no name '%s' at the top of the program "
                 "to change. Make it there first, for example: remember %s as 0\");\n",
             n->as.mutation.name, n->as.mutation.name);
        break;
      }
      bool is_new_decl = !scope_has(cg, n->as.mutation.name) &&
                         !fn_global_has(n->as.mutation.name);
      if (is_new_decl) {
        scope_add(cg, n->as.mutation.name);
        emit(cg, "EnlngVal %s = ", cn(n->as.mutation.name));
      } else {
        emit(cg, "%s = ", cn(n->as.mutation.name));
      }
      generate_expression(cg, n->as.mutation.val_expr);
      emit(cg, ";\n");
      if (is_new_decl) {
        emit_indent(cg);
        emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.mutation.name));
      }
    }
    break;

  case AST_INDEX_MUTATION: {
    ASTNode *im = n;
    emit_indent(cg);
    if (im->as.index_mutation.op == ENLNG_TOKEN_INC_BY ||
        im->as.index_mutation.op == ENLNG_TOKEN_DEC_BY) {
      bool inc = im->as.index_mutation.op == ENLNG_TOKEN_INC_BY;
      emit(cg, "enlng_container_set(");
      emit_mutation_container(cg, im);
      emit(cg, ", ");
      generate_expression(cg, im->as.index_mutation.index_expr);
      emit(cg, inc ? ", enlng_val_add(enlng_container_get("
                   : ", enlng_val_sub(enlng_container_get(");
      emit_mutation_container(cg, im);
      emit(cg, ", ");
      generate_expression(cg, im->as.index_mutation.index_expr);
      emit(cg, "), ");
      generate_expression(cg, im->as.index_mutation.val_expr);
      emit(cg, "));\n");
    } else {
      emit(cg, "enlng_container_set(");
      emit_mutation_container(cg, im);
      emit(cg, ", ");
      generate_expression(cg, im->as.index_mutation.index_expr);
      emit(cg, ", ");
      generate_expression(cg, im->as.index_mutation.val_expr);
      emit(cg, ");\n");
    }
    break;
  }

  case AST_WHEN: {
    emit_indent(cg);
    emit(cg, "if (enlng_is_truthy(");
    generate_expression(cg, n->as.when_stmt.condition);
    emit(cg, ")) {\n");

    cg->indent_level++;
    int then_gc = cg->temp_var_id++;
    emit_indent(cg);
    emit(cg, "int _gcst%d = _gc_frame.count;\n", then_gc);
    for (int i = 0; i < n->as.when_stmt.then_count; i++) {
      generate_statement(cg, n->as.when_stmt.then_body[i]);
    }
    emit_indent(cg);
    emit(cg, "_gc_frame.count = _gcst%d;\n", then_gc);
    cg->indent_level--;

    if (n->as.when_stmt.else_count > 0) {
      emit_indent(cg);
      emit(cg, "} else {\n");
      cg->indent_level++;
      int else_gc = cg->temp_var_id++;
      emit_indent(cg);
      emit(cg, "int _gcse%d = _gc_frame.count;\n", else_gc);
      for (int i = 0; i < n->as.when_stmt.else_count; i++) {
        generate_statement(cg, n->as.when_stmt.else_body[i]);
      }
      emit_indent(cg);
      emit(cg, "_gc_frame.count = _gcse%d;\n", else_gc);
      cg->indent_level--;
    }
    emit_indent(cg);
    emit(cg, "}\n");
    break;
  }

  case AST_FOR_RANGE: {
    int ogc = cg->temp_var_id++;
    int igc = cg->temp_var_id++;
    if (cg->loop_depth > 0 && cg->loop_depth <= 64) {
      loop_outer_gc_ids[cg->loop_depth - 1] = ogc;
      loop_iter_gc_ids[cg->loop_depth - 1] = igc;
    }
    emit_indent(cg);
    emit(cg, "{\n");
    cg->indent_level++;

    emit_indent(cg);
    emit(cg, "int _gcs_outer%d = _gc_frame.count;\n", ogc);

    emit_indent(cg);
    emit(cg, "int64_t _start = enlng_val_to_int(");
    generate_expression(cg, n->as.for_range.start_expr);
    emit(cg, ");\n");

    emit_indent(cg);
    emit(cg, "int64_t _end = enlng_val_to_int(");
    generate_expression(cg, n->as.for_range.end_expr);
    emit(cg, ");\n");

    emit_indent(cg);
    if (n->as.for_range.step_expr) {
      emit(cg, "int64_t _step = enlng_val_to_int(");
      generate_expression(cg, n->as.for_range.step_expr);
      emit(cg, ");\n");
    } else {
      emit(cg, "int64_t _step = 1;\n");
    }

    emit_indent(cg);
    emit(cg, "enlng_check_step(_step);\n");
    emit_indent(cg);
    emit(cg, "for (int64_t _it = _start; _step > 0 ? _it <= _end : _it >= _end; "
             "_it += _step) {\n");
    cg->indent_level++;

    emit_indent(cg);
    emit(cg, "int _gcs_iter%d = _gc_frame.count;\n", igc);
    emit_indent(cg);
    emit(cg, "EnlngVal %s = enlng_make_int(_it);\n", cn(n->as.for_range.var_name));
    emit_indent(cg);
    emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.for_range.var_name));

    loop_name_push(n->as.for_range.var_name);
    for (int i = 0; i < n->as.for_range.body_count; i++) {
      generate_statement(cg, n->as.for_range.body[i]);
    }
    loop_name_pop();
    emit_indent(cg);
    emit(cg, "_gc_frame.count = _gcs_iter%d;\n", igc);
    emit_indent(cg);
    emit(cg, "enlng_gc_collect_native();\n");
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");

    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");
    break;
  }

  case AST_FOR_PAIR: {
    int ogc = cg->temp_var_id++;
    int igc = cg->temp_var_id++;
    if (cg->loop_depth > 0 && cg->loop_depth <= 64) {
      loop_outer_gc_ids[cg->loop_depth - 1] = ogc;
      loop_iter_gc_ids[cg->loop_depth - 1] = igc;
    }
    emit_indent(cg);
    emit(cg, "{\n");
    cg->indent_level++;

    emit_indent(cg);
    emit(cg, "int _gcs_outer%d = _gc_frame.count;\n", ogc);

    emit_indent(cg);
    emit(cg, "int64_t _pair_cnt = enlng_count_of(%s);\n",
         cn(n->as.for_pair.list_name));

    emit_indent(cg);
    emit(cg,
         "for (int64_t _pair_i = 0; _pair_i < _pair_cnt - 1; _pair_i++) {\n");
    cg->indent_level++;

    emit_indent(cg);
    emit(cg, "int _gcs_iter%d = _gc_frame.count;\n", igc);
    emit_indent(cg);
    emit(cg, "EnlngVal pair_left = enlng_list_get(%s, _pair_i);\n",
         cn(n->as.for_pair.list_name));
    emit_indent(cg);
    emit(cg, "_gc_slots[_gc_frame.count++] = &pair_left;\n");
    emit_indent(cg);
    emit(cg, "EnlngVal pair_right = enlng_list_get(%s, _pair_i + 1);\n",
         cn(n->as.for_pair.list_name));
    emit_indent(cg);
    emit(cg, "_gc_slots[_gc_frame.count++] = &pair_right;\n");

    char prev_pair_list[64];
    strncpy(prev_pair_list, cg->current_pair_list, sizeof(prev_pair_list));
    strncpy(cg->current_pair_list, n->as.for_pair.list_name,
            sizeof(cg->current_pair_list));
    bool prev_in_pair = cg->in_pair_loop;
    cg->in_pair_loop = true;

    for (int i = 0; i < n->as.for_pair.body_count; i++) {
      generate_statement(cg, n->as.for_pair.body[i]);
    }

    strncpy(cg->current_pair_list, prev_pair_list,
            sizeof(cg->current_pair_list));
    cg->in_pair_loop = prev_in_pair;

    emit_indent(cg);
    emit(cg, "_gc_frame.count = _gcs_iter%d;\n", igc);
    emit_indent(cg);
    emit(cg, "enlng_gc_collect_native();\n");
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");

    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");
    break;
  }

  case AST_FOR_EACH: {
    int lid = cg->temp_var_id++;
    int ogc = cg->temp_var_id++;
    int igc = cg->temp_var_id++;
    if (cg->loop_depth > 0 && cg->loop_depth <= 64) {
      loop_outer_gc_ids[cg->loop_depth - 1] = ogc;
      loop_iter_gc_ids[cg->loop_depth - 1] = igc;
    }
    emit_indent(cg);
    emit(cg, "{\n");
    cg->indent_level++;

    emit_indent(cg);
    emit(cg, "int _gcs_outer%d = _gc_frame.count;\n", ogc);

    emit_indent(cg);
    emit(cg, "EnlngVal _coll%d = enlng_each_source(", lid);
    if (n->as.for_each.list_expr) {
      generate_expression(cg, n->as.for_each.list_expr);
    } else {
      emit(cg, "%s", cn(n->as.for_each.list_name));
    }
    emit(cg, ");\n");
    emit_indent(cg);
    emit(cg, "_gc_slots[_gc_frame.count++] = &_coll%d;\n", lid);

    emit_indent(cg);
    emit(cg, "int64_t _each_cnt%d = enlng_count_of(_coll%d);\n", lid, lid);

    emit_indent(cg);
    emit(cg, "for (int64_t _each_i%d = 0; _each_i%d < _each_cnt%d; _each_i%d++) {\n",
         lid, lid, lid, lid);
    cg->indent_level++;

    emit_indent(cg);
    emit(cg, "int _gcs_iter%d = _gc_frame.count;\n", igc);
    emit_indent(cg);
    emit(cg, "EnlngVal %s = enlng_list_get(_coll%d, _each_i%d);\n",
         cn(n->as.for_each.item_name), lid, lid);
    emit_indent(cg);
    emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.for_each.item_name));

    loop_name_push(n->as.for_each.item_name);
    for (int i = 0; i < n->as.for_each.body_count; i++) {
      generate_statement(cg, n->as.for_each.body[i]);
    }
    loop_name_pop();

    emit_indent(cg);
    emit(cg, "_gc_frame.count = _gcs_iter%d;\n", igc);
    emit_indent(cg);
    emit(cg, "enlng_gc_collect_native();\n");
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");

    emit_indent(cg);
    emit(cg, "_gc_frame.count = _gcs_outer%d;\n", ogc);
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");
    break;
  }

  case AST_REPEAT_WHILE: {
    int ogc = cg->temp_var_id++;
    int igc = cg->temp_var_id++;
    if (cg->loop_depth > 0 && cg->loop_depth <= 64) {
      loop_outer_gc_ids[cg->loop_depth - 1] = ogc;
      loop_iter_gc_ids[cg->loop_depth - 1] = igc;
    }
    emit_indent(cg);
    emit(cg, "{\n");
    cg->indent_level++;
    emit_indent(cg);
    emit(cg, "int _gcs_outer%d = _gc_frame.count;\n", ogc);
    emit_indent(cg);
    emit(cg, "while (enlng_is_truthy(");
    generate_expression(cg, n->as.repeat_loop.condition);
    emit(cg, ")) {\n");

    cg->indent_level++;
    emit_indent(cg);
    emit(cg, "int _gcs_iter%d = _gc_frame.count;\n", igc);
    for (int i = 0; i < n->as.repeat_loop.body_count; i++) {
      generate_statement(cg, n->as.repeat_loop.body[i]);
    }
    emit_indent(cg);
    emit(cg, "_gc_frame.count = _gcs_iter%d;\n", igc);
    emit_indent(cg);
    emit(cg, "enlng_gc_collect_native();\n");
    cg->indent_level--;

    emit_indent(cg);
    emit(cg, "}\n");
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");
    break;
  }

  case AST_REPEAT_UNTIL: {
    int ogc = cg->temp_var_id++;
    int igc = cg->temp_var_id++;
    if (cg->loop_depth > 0 && cg->loop_depth <= 64) {
      loop_outer_gc_ids[cg->loop_depth - 1] = ogc;
      loop_iter_gc_ids[cg->loop_depth - 1] = igc;
    }
    emit_indent(cg);
    /* Check if until condition is "sorted" */
    bool is_until_sorted = false;
    if (n->as.repeat_loop.condition &&
        n->as.repeat_loop.condition->type == AST_EXPR_VARIABLE) {
      if (strcmp(n->as.repeat_loop.condition->as.variable.name, "sorted") ==
          0) {
        is_until_sorted = true;
      }
    }

    emit(cg, "{\n");
    cg->indent_level++;
    emit_indent(cg);
    emit(cg, "int _gcs_outer%d = _gc_frame.count;\n", ogc);

    if (is_until_sorted) {
      emit_indent(cg);
      emit(cg, "bool _enlng_sorted = false;\n");
      emit_indent(cg);
      emit(cg, "while (!_enlng_sorted) {\n");
      cg->indent_level++;
      emit_indent(cg);
      emit(cg, "_enlng_sorted = true;\n");
    } else {
      emit_indent(cg);
      emit(cg, "while (!enlng_is_truthy(");
      generate_expression(cg, n->as.repeat_loop.condition);
      emit(cg, ")) {\n");
      cg->indent_level++;
    }

    emit_indent(cg);
    emit(cg, "int _gcs_iter%d = _gc_frame.count;\n", igc);
    for (int i = 0; i < n->as.repeat_loop.body_count; i++) {
      generate_statement(cg, n->as.repeat_loop.body[i]);
    }
    emit_indent(cg);
    emit(cg, "_gc_frame.count = _gcs_iter%d;\n", igc);
    emit_indent(cg);
    emit(cg, "enlng_gc_collect_native();\n");
    cg->indent_level--;

    emit_indent(cg);
    emit(cg, "}\n");
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");
    break;
  }

  case AST_REPEAT_TIMES: {
    int lid = cg->temp_var_id++;
    int ogc = cg->temp_var_id++;
    int igc = cg->temp_var_id++;
    if (cg->loop_depth > 0 && cg->loop_depth <= 64) {
      loop_outer_gc_ids[cg->loop_depth - 1] = ogc;
      loop_iter_gc_ids[cg->loop_depth - 1] = igc;
    }
    emit_indent(cg);
    emit(cg, "{\n");
    cg->indent_level++;
    emit_indent(cg);
    emit(cg, "int _gcs_outer%d = _gc_frame.count;\n", ogc);
    emit_indent(cg);
    emit(cg, "int64_t _rpt_lim%d = enlng_val_to_int(", lid);
    generate_expression(cg, n->as.repeat_times.count_expr);
    emit(cg, ");\n");
    emit_indent(cg);
    emit(cg, "for (int64_t _rpt_i%d = 0; _rpt_i%d < _rpt_lim%d; _rpt_i%d++) {\n", lid, lid, lid, lid);
    cg->indent_level++;
    emit_indent(cg);
    emit(cg, "int _gcs_iter%d = _gc_frame.count;\n", igc);
    for (int i = 0; i < n->as.repeat_times.body_count; i++) {
      generate_statement(cg, n->as.repeat_times.body[i]);
    }
    emit_indent(cg);
    emit(cg, "_gc_frame.count = _gcs_iter%d;\n", igc);
    emit_indent(cg);
    emit(cg, "enlng_gc_collect_native();\n");
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");
    break;
  }

  case AST_GIVE:
    emit_indent(cg);
    emit(cg, "{ EnlngVal _ret = ");
    if (n->as.give_stmt.expr)
      generate_expression(cg, n->as.give_stmt.expr);
    else
      emit(cg, "enlng_make_null()");
    emit(cg, "; ");
    if (cg->try_nest > 0)
      emit(cg, "enlng_try_stack.eg_depth -= %d; ", cg->try_nest);
    if (!cg_in_main)
      emit(cg, "enlng_native_roots = _gc_frame.prev; ");
    emit(cg, "return _ret; }\n");
    break;

  case AST_STOP:
  case AST_SKIP: {
    emit_indent(cg);
    int base = (cg->loop_depth > 0 && cg->loop_depth <= 64)
                   ? cg->loop_try_base[cg->loop_depth - 1]
                   : 0;
    if (cg->try_nest > base)
      emit(cg, "enlng_try_stack.eg_depth -= %d; ", cg->try_nest - base);
    if (cg->loop_depth > 0 && cg->loop_depth <= 64) {
      if (n->type == AST_STOP) {
        emit(cg, "_gc_frame.count = _gcs_outer%d; ",
             loop_outer_gc_ids[cg->loop_depth - 1]);
      } else {
        emit(cg, "_gc_frame.count = _gcs_iter%d; enlng_gc_collect_native(); ",
             loop_iter_gc_ids[cg->loop_depth - 1]);
      }
    }
    emit(cg, n->type == AST_STOP ? "break;\n" : "continue;\n");
    break;
  }

  case AST_GLOBAL:
    /* nothing to run: later assignments in this function use the file-level
       variable, which the v_ name already reaches through its macro */
    for (int i = 0; i < n->as.global_stmt.count; i++) {
      if (fn_global_count < 64)
        fn_globals[fn_global_count] = n->as.global_stmt.names[i];
      fn_global_count++;
    }
    break;

  case AST_FAIL:
    emit_indent(cg);
    emit(cg, "{ char _fb[64]; EnlngVal _fm = ");
    generate_expression(cg, n->as.fail_stmt.message);
    emit(cg, "; enlng_throw(enlng_val_to_str_buf(_fm, _fb, sizeof(_fb))); }\n");
    break;

  case AST_TRY: {
    int tid = cg->temp_var_id++;
    emit_indent(cg);
    emit(cg, "{\n");
    cg->indent_level++;
    emit_indent(cg);
    emit(cg, "int _try_base%d = enlng_try_stack.eg_depth;\n", tid);
    emit_indent(cg);
    emit(cg, "EnlngRootFrame *_try_roots%d = enlng_native_roots;\n", tid);
    emit_indent(cg);
    emit(cg, "int _try_gc%d = _gc_frame.count;\n", tid);
    emit_indent(cg);
    emit(cg, "if (_try_base%d >= ENLNG_MAX_TRY) enlng_throw(\"Too many 'try' blocks inside each other.\");\n", tid);
    emit_indent(cg);
    emit(cg, "enlng_try_stack.eg_depth = _try_base%d + 1;\n", tid);
    emit_indent(cg);
    emit(cg, "if (setjmp(enlng_try_stack.eg_jb[_try_base%d]) == 0) {\n", tid);
    cg->indent_level++;
    cg->try_nest++;
    for (int i = 0; i < n->as.try_stmt.body_count; i++)
      generate_statement(cg, n->as.try_stmt.body[i]);
    cg->try_nest--;
    emit_indent(cg);
    emit(cg, "enlng_try_stack.eg_depth = _try_base%d;\n", tid);
    emit_indent(cg);
    emit(cg, "_gc_frame.count = _try_gc%d;\n", tid);
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "} else {\n");
    cg->indent_level++;
    emit_indent(cg);
    emit(cg, "enlng_try_stack.eg_depth = _try_base%d;\n", tid);
    emit_indent(cg);
    emit(cg, "enlng_native_roots = _try_roots%d;\n", tid);
    emit_indent(cg);
    emit(cg, "_gc_frame.count = _try_gc%d;\n", tid);
    emit_indent(cg);
    emit(cg, "EnlngVal %s = enlng_make_string(enlng_try_stack.eg_msg);\n",
         cn(n->as.try_stmt.err_name));
    scope_add(cg, n->as.try_stmt.err_name);
    emit_indent(cg);
    emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.try_stmt.err_name));
    for (int i = 0; i < n->as.try_stmt.handler_count; i++)
      generate_statement(cg, n->as.try_stmt.handler[i]);
    emit_indent(cg);
    emit(cg, "_gc_frame.count = _try_gc%d;\n", tid);
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");
    cg->indent_level--;
    emit_indent(cg);
    emit(cg, "}\n");
    break;
  }

  case AST_SWAP:
    emit_indent(cg);
    if (n->as.swap_stmt.is_pair) {
      if (cg->in_pair_loop && cg->current_pair_list[0] != '\0') {
        emit(cg, "enlng_list_swap(%s, _pair_i, _pair_i + 1);\n",
             cn(cg->current_pair_list));
        emit_indent(cg);
        emit(cg, "_enlng_sorted = false;\n");
      }
    } else if (n->as.swap_stmt.left->type == AST_EXPR_VARIABLE &&
               n->as.swap_stmt.right->type == AST_EXPR_VARIABLE) {
      emit(cg, "{\n");
      cg->indent_level++;
      emit_indent(cg);
      emit(cg, "EnlngVal _swap_tmp = %s;\n",
           cn(n->as.swap_stmt.left->as.variable.name));
      emit_indent(cg);
      emit(cg, "%s = %s;\n", cn(n->as.swap_stmt.left->as.variable.name),
           cn(n->as.swap_stmt.right->as.variable.name));
      emit_indent(cg);
      emit(cg, "%s = _swap_tmp;\n", cn(n->as.swap_stmt.right->as.variable.name));
      cg->indent_level--;
      emit_indent(cg);
      emit(cg, "}\n");
    } else if (n->as.swap_stmt.left->type == AST_EXPR_INDEX &&
               n->as.swap_stmt.right->type == AST_EXPR_INDEX) {
      emit(cg, "enlng_list_swap(%s, enlng_val_to_int(",
           cn(n->as.swap_stmt.left->as.index_expr.arr_name));
      generate_expression(cg, n->as.swap_stmt.left->as.index_expr.index_expr);
      emit(cg, "), enlng_val_to_int(");
      generate_expression(cg, n->as.swap_stmt.right->as.index_expr.index_expr);
      emit(cg, "));\n");
    } else {
      emit(cg, "{\n");
      cg->indent_level++;
      emit_indent(cg);
      emit(cg, "EnlngVal _swap_tmp = ");
      generate_expression(cg, n->as.swap_stmt.left);
      emit(cg, ";\n");
      emit_indent(cg);
      generate_expression(cg, n->as.swap_stmt.left);
      emit(cg, " = ");
      generate_expression(cg, n->as.swap_stmt.right);
      emit(cg, ";\n");
      emit_indent(cg);
      generate_expression(cg, n->as.swap_stmt.right);
      emit(cg, " = _swap_tmp;\n");
      cg->indent_level--;
      emit_indent(cg);
      emit(cg, "}\n");
    }
    break;

  case AST_REVERSE_STMT:
    emit_indent(cg);
    emit(cg, "%s = enlng_val_reverse(%s);\n", cn(n->as.reverse_stmt.target_name),
         cn(n->as.reverse_stmt.target_name));
    break;

  case AST_ARRANGE_STMT:
    emit_indent(cg);
    emit(cg, "%s = enlng_val_arrange(%s, ", cn(n->as.arrange_stmt.target_name),
         cn(n->as.arrange_stmt.target_name));
    generate_expression(cg, n->as.arrange_stmt.indices_expr);
    emit(cg, ");\n");
    break;

  case AST_SORT:
    emit_indent(cg);
    emit(cg, "enlng_list_sort(%s, %s);\n", cn(n->as.sort_stmt.target_name),
         n->as.sort_stmt.descending ? "true" : "false");
    break;

  case AST_SHOW:
    emit_indent(cg);
    for (int i = 0; i < n->as.show_stmt.count; i++) {
      emit(cg, "enlng_print_val(");
      generate_expression(cg, n->as.show_stmt.items[i]);
      emit(cg, "); ");
      if (i < n->as.show_stmt.count - 1) {
        emit(cg, "printf(\" \"); ");
      }
    }
    emit(cg, "printf(\"\\n\");\n");
    break;

  case AST_ASK:
    scope_add(cg, n->as.ask_stmt.var_name);
    emit_indent(cg);
    emit(cg, "EnlngVal %s = enlng_ask(\"%s\");\n", cn(n->as.ask_stmt.var_name),
         n->as.ask_stmt.prompt ? n->as.ask_stmt.prompt : "");
    emit_indent(cg);
    emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.ask_stmt.var_name));
    break;

  case AST_EXPR_STMT:
    emit_indent(cg);
    generate_expression(cg, n->as.expr_stmt.expr);
    emit(cg, ";\n");
    break;

  case AST_USE:
    break;

  default:
    break;
  }
}

static int gc_max_i(int a, int b) { return a > b ? a : b; }

typedef struct {
  ASTNode *program;
  char **vars;
  int nvars;
  int capvars;
  const char *fn_globals[64];
  int nfn_globals;
} GcCountCtx;

static bool gcc_has_var(GcCountCtx *ctx, const char *name) {
  if (!name)
    return false;
  for (int i = 0; i < ctx->nvars; i++) {
    if (strcmp(ctx->vars[i], name) == 0)
      return true;
  }
  return false;
}

static void gcc_add_var(GcCountCtx *ctx, const char *name) {
  if (!name || gcc_has_var(ctx, name))
    return;
  if (ctx->nvars >= ctx->capvars) {
    ctx->capvars = ctx->capvars == 0 ? 32 : ctx->capvars * 2;
    ctx->vars = (char **)realloc(ctx->vars, sizeof(char *) * (size_t)ctx->capvars);
  }
  ctx->vars[ctx->nvars++] = enlng_strdup(name);
}

static bool gcc_has_fn_global(GcCountCtx *ctx, const char *name) {
  if (!name)
    return false;
  for (int i = 0; i < ctx->nfn_globals && i < 64; i++) {
    if (strcmp(ctx->fn_globals[i], name) == 0)
      return true;
  }
  return false;
}

static void gcc_free(GcCountCtx *ctx) {
  for (int i = 0; i < ctx->nvars; i++)
    free(ctx->vars[i]);
  free(ctx->vars);
  ctx->vars = NULL;
  ctx->nvars = 0;
  ctx->capvars = 0;
  ctx->nfn_globals = 0;
}

static int gcc_count_expr(ASTNode *n) {
  if (!n)
    return 0;
  switch (n->type) {
  case AST_EXPR_TERNARY:
    return gc_max_i(gcc_count_expr(n->as.ternary.cond),
                    gc_max_i(gcc_count_expr(n->as.ternary.yes),
                             gcc_count_expr(n->as.ternary.no)));
  case AST_EXPR_INDEX:
    return gc_max_i(gcc_count_expr(n->as.index_expr.target),
                    gcc_count_expr(n->as.index_expr.index_expr));
  case AST_EXPR_FIELD:
    return gcc_count_expr(n->as.field_expr.target);
  case AST_EXPR_COUNT_OF:
  case AST_EXPR_TRIM:
  case AST_EXPR_TO_UPPER:
  case AST_EXPR_TO_LOWER:
  case AST_EXPR_SUM:
  case AST_EXPR_AVG:
  case AST_EXPR_MAX:
  case AST_EXPR_MIN:
  case AST_EXPR_REVERSE:
    return gcc_count_expr(n->as.single_target_expr.target);
  case AST_EXPR_COUNT_IN:
  case AST_EXPR_SPLIT:
  case AST_EXPR_JOIN:
  case AST_EXPR_FIND:
    return gc_max_i(gcc_count_expr(n->as.count_in_expr.target),
                    gcc_count_expr(n->as.count_in_expr.container));
  case AST_EXPR_REPLACE:
    return gc_max_i(gcc_count_expr(n->as.replace_expr.target),
                    gc_max_i(gcc_count_expr(n->as.replace_expr.replacement),
                             gcc_count_expr(n->as.replace_expr.container)));
  case AST_EXPR_LIST_LITERAL: {
    int m = 0;
    for (int i = 0; i < n->as.list_literal.count; i++)
      m = gc_max_i(m, gcc_count_expr(n->as.list_literal.elements[i]));
    return 1 + m;
  }
  case AST_EXPR_MAP_LITERAL: {
    int m = 0;
    for (int i = 0; i < n->as.map_literal.count; i++)
      m = gc_max_i(m, gcc_count_expr(n->as.map_literal.values[i]));
    return 1 + m;
  }
  case AST_EXPR_BINARY:
    if (n->as.binary_expr.op == ENLNG_TOKEN_AND ||
        n->as.binary_expr.op == ENLNG_TOKEN_OR) {
      return gc_max_i(gcc_count_expr(n->as.binary_expr.left),
                      gcc_count_expr(n->as.binary_expr.right));
    }
    return gc_max_i(2, gc_max_i(gcc_count_expr(n->as.binary_expr.left),
                                1 + gcc_count_expr(n->as.binary_expr.right)));
  case AST_EXPR_UNARY:
    return gcc_count_expr(n->as.unary_expr.operand);
  case AST_EXPR_CALL: {
    int argc = n->as.call_expr.arg_count;
    if (argc >= 2) {
      int m = argc;
      for (int i = 0; i < argc; i++)
        m = gc_max_i(m, i + gcc_count_expr(n->as.call_expr.args[i]));
      return m;
    }
    return argc == 1 ? gcc_count_expr(n->as.call_expr.args[0]) : 0;
  }
  default:
    return 0;
  }
}

static int gcc_count_block(GcCountCtx *ctx, ASTNode **stmts, int count,
                           int cur_depth, bool is_main_top) {
  int cur = cur_depth;
  int peak = cur;
  for (int i = 0; i < count; i++) {
    ASTNode *s = stmts[i];
    if (!s || (is_main_top && s->type == AST_FUNCTION))
      continue;
    switch (s->type) {
    case AST_DECLARATION:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.decl.init_expr));
      gcc_add_var(ctx, s->as.decl.name);
      if (!is_main_top) {
        cur += 1;
        peak = gc_max_i(peak, cur);
      }
      break;
    case AST_MUTATION:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.mutation.val_expr));
      if (s->as.mutation.op == ENLNG_TOKEN_ASSIGN) {
        if (!gcc_has_var(ctx, s->as.mutation.name) &&
            !gcc_has_fn_global(ctx, s->as.mutation.name)) {
          gcc_add_var(ctx, s->as.mutation.name);
          cur += 1;
          peak = gc_max_i(peak, cur);
        }
      }
      break;
    case AST_INDEX_MUTATION:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.index_mutation.target_expr));
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.index_mutation.index_expr));
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.index_mutation.val_expr));
      break;
    case AST_WHEN:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.when_stmt.condition));
      peak = gc_max_i(peak, gcc_count_block(ctx, s->as.when_stmt.then_body,
                                            s->as.when_stmt.then_count, cur, false));
      peak = gc_max_i(peak, gcc_count_block(ctx, s->as.when_stmt.else_body,
                                            s->as.when_stmt.else_count, cur, false));
      break;
    case AST_FOR_RANGE:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.for_range.start_expr));
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.for_range.end_expr));
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.for_range.step_expr));
      peak = gc_max_i(peak, gcc_count_block(ctx, s->as.for_range.body,
                                            s->as.for_range.body_count, cur + 1, false));
      break;
    case AST_FOR_PAIR:
      peak = gc_max_i(peak, gcc_count_block(ctx, s->as.for_pair.body,
                                            s->as.for_pair.body_count, cur + 2, false));
      break;
    case AST_FOR_EACH:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.for_each.list_expr));
      peak = gc_max_i(peak, gcc_count_block(ctx, s->as.for_each.body,
                                            s->as.for_each.body_count, cur + 2, false));
      break;
    case AST_REPEAT_WHILE:
    case AST_REPEAT_UNTIL:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.repeat_loop.condition));
      peak = gc_max_i(peak, gcc_count_block(ctx, s->as.repeat_loop.body,
                                            s->as.repeat_loop.body_count, cur, false));
      break;
    case AST_REPEAT_TIMES:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.repeat_times.count_expr));
      peak = gc_max_i(peak, gcc_count_block(ctx, s->as.repeat_times.body,
                                            s->as.repeat_times.body_count, cur, false));
      break;
    case AST_GIVE:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.give_stmt.expr));
      break;
    case AST_GLOBAL:
      for (int g = 0; g < s->as.global_stmt.count; g++) {
        if (ctx->nfn_globals < 64)
          ctx->fn_globals[ctx->nfn_globals] = s->as.global_stmt.names[g];
        ctx->nfn_globals++;
      }
      break;
    case AST_FAIL:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.fail_stmt.message));
      break;
    case AST_TRY:
      peak = gc_max_i(peak, gcc_count_block(ctx, s->as.try_stmt.body,
                                            s->as.try_stmt.body_count, cur, false));
      gcc_add_var(ctx, s->as.try_stmt.err_name);
      peak = gc_max_i(peak, gcc_count_block(ctx, s->as.try_stmt.handler,
                                            s->as.try_stmt.handler_count, cur + 1, false));
      break;
    case AST_SWAP:
      if (!s->as.swap_stmt.is_pair) {
        peak = gc_max_i(peak, cur + gcc_count_expr(s->as.swap_stmt.left));
        peak = gc_max_i(peak, cur + gcc_count_expr(s->as.swap_stmt.right));
      }
      break;
    case AST_ARRANGE_STMT:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.arrange_stmt.indices_expr));
      break;
    case AST_SHOW:
      for (int j = 0; j < s->as.show_stmt.count; j++)
        peak = gc_max_i(peak, cur + gcc_count_expr(s->as.show_stmt.items[j]));
      break;
    case AST_ASK:
      gcc_add_var(ctx, s->as.ask_stmt.var_name);
      cur += 1;
      peak = gc_max_i(peak, cur);
      break;
    case AST_EXPR_STMT:
      peak = gc_max_i(peak, cur + gcc_count_expr(s->as.expr_stmt.expr));
      break;
    default:
      break;
    }
  }
  return peak;
}

static int count_fn_gc_slots(ASTNode *program, ASTNode *fn) {
  GcCountCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.program = program;
  int pc = fn->as.func_def.param_count;
  for (int p = 0; p < pc; p++)
    gcc_add_var(&ctx, fn->as.func_def.params[p]);
  int peak = gcc_count_block(&ctx, fn->as.func_def.body,
                             fn->as.func_def.body_count, pc, false);
  gcc_free(&ctx);
  return peak;
}

static int count_main_gc_slots(ASTNode *program) {
  GcCountCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.program = program;
  int peak = gcc_count_block(&ctx, program->as.program.statements,
                             program->as.program.count, 0, true);
  gcc_free(&ctx);
  return peak;
}

static const char *ffi_c_type(uint8_t t) {
  switch (t) {
  case ENLNG_FFI_VOID: return "void";
  case ENLNG_FFI_I64:  return "int64_t";
  case ENLNG_FFI_I32:  return "int32_t";
  case ENLNG_FFI_F64:  return "double";
  case ENLNG_FFI_CSTR: return "const char *";
  case ENLNG_FFI_PTR:  return "void *";
  default:             return "void";
  }
}

static void emit_ffi_function(CodeGen *cg, ASTNode *stmt) {
  int pc = stmt->as.func_def.param_count;
  const uint8_t *arg_types = stmt->as.func_def.ffi_arg_types;
  uint8_t ret_type = stmt->as.func_def.ffi_ret_type;

  emit(cg, "EnlngVal enlng_user_%s(", stmt->as.func_def.name);
  if (pc == 0) {
    emit(cg, "void");
  } else {
    for (int p = 0; p < pc; p++) {
      emit(cg, "EnlngVal %s", cn(stmt->as.func_def.params[p]));
      if (p < pc - 1)
        emit(cg, ", ");
    }
  }
  emit(cg, ") {\n");
  emit(cg, "    static void *_ffi_fn = NULL;\n");
  emit(cg, "    if (!_ffi_fn) _ffi_fn = enlng_ffi_sym(");
  emit_escaped_string(cg, stmt->as.func_def.ffi_lib);
  emit(cg, ", ");
  emit_escaped_string(cg, stmt->as.func_def.ffi_sym);
  emit(cg, ");\n");
  emit(cg, "    if (!_ffi_fn) return enlng_make_null();\n");

  for (int p = 0; p < pc; p++) {
    const char *pname = cn(stmt->as.func_def.params[p]);
    uint8_t at = arg_types ? arg_types[p] : ENLNG_FFI_I64;
    switch (at) {
    case ENLNG_FFI_I64:
      emit(cg, "    if (%s.type != ENLNG_VAL_INT) {\n", pname);
      emit(cg, "        char _fmsg[320];\n");
      emit(cg, "        snprintf(_fmsg, sizeof(_fmsg), \"Input %d of C function '%%.120s' needs a whole number, but got %%s.\", ", p + 1);
      emit_escaped_string(cg, stmt->as.func_def.ffi_sym ? stmt->as.func_def.ffi_sym : "");
      emit(cg, ", enlng_kind(%s));\n", pname);
      emit(cg, "        enlng_throw(_fmsg);\n");
      emit(cg, "    }\n");
      emit(cg, "    int64_t _fa%d = %s.as.i;\n", p, pname);
      break;
    case ENLNG_FFI_I32:
      emit(cg, "    if (%s.type != ENLNG_VAL_INT) {\n", pname);
      emit(cg, "        char _fmsg[320];\n");
      emit(cg, "        snprintf(_fmsg, sizeof(_fmsg), \"Input %d of C function '%%.120s' needs a small number, but got %%s.\", ", p + 1);
      emit_escaped_string(cg, stmt->as.func_def.ffi_sym ? stmt->as.func_def.ffi_sym : "");
      emit(cg, ", enlng_kind(%s));\n", pname);
      emit(cg, "        enlng_throw(_fmsg);\n");
      emit(cg, "    }\n");
      emit(cg, "    int32_t _fa%d = (int32_t)%s.as.i;\n", p, pname);
      break;
    case ENLNG_FFI_F64:
      emit(cg, "    double _fa%d = 0.0;\n", p);
      emit(cg, "    if (%s.type == ENLNG_VAL_FLOAT) _fa%d = %s.as.f;\n", pname, p, pname);
      emit(cg, "    else if (%s.type == ENLNG_VAL_INT) _fa%d = (double)%s.as.i;\n", pname, p, pname);
      emit(cg, "    else {\n");
      emit(cg, "        char _fmsg[320];\n");
      emit(cg, "        snprintf(_fmsg, sizeof(_fmsg), \"Input %d of C function '%%.120s' needs a number, but got %%s.\", ", p + 1);
      emit_escaped_string(cg, stmt->as.func_def.ffi_sym ? stmt->as.func_def.ffi_sym : "");
      emit(cg, ", enlng_kind(%s));\n", pname);
      emit(cg, "        enlng_throw(_fmsg);\n");
      emit(cg, "    }\n");
      break;
    case ENLNG_FFI_CSTR:
      emit(cg, "    const char *_fa%d = NULL;\n", p);
      emit(cg, "    if (%s.type == ENLNG_VAL_STRING) _fa%d = %s.as.s;\n", pname, p, pname);
      emit(cg, "    else if (%s.type == ENLNG_VAL_NULL) _fa%d = NULL;\n", pname, p);
      emit(cg, "    else {\n");
      emit(cg, "        char _fmsg[320];\n");
      emit(cg, "        snprintf(_fmsg, sizeof(_fmsg), \"Input %d of C function '%%.120s' needs text, but got %%s.\", ", p + 1);
      emit_escaped_string(cg, stmt->as.func_def.ffi_sym ? stmt->as.func_def.ffi_sym : "");
      emit(cg, ", enlng_kind(%s));\n", pname);
      emit(cg, "        enlng_throw(_fmsg);\n");
      emit(cg, "    }\n");
      break;
    case ENLNG_FFI_PTR:
      emit(cg, "    void *_fa%d = NULL;\n", p);
      emit(cg, "    if (%s.type == ENLNG_VAL_NULL) _fa%d = NULL;\n", pname, p);
      emit(cg, "    else if (%s.type == ENLNG_VAL_INT) _fa%d = (void *)(intptr_t)%s.as.i;\n", pname, p, pname);
      emit(cg, "    else {\n");
      emit(cg, "        char _fmsg[320];\n");
      emit(cg, "        snprintf(_fmsg, sizeof(_fmsg), \"Input %d of C function '%%.120s' needs a pointer, but got %%s.\", ", p + 1);
      emit_escaped_string(cg, stmt->as.func_def.ffi_sym ? stmt->as.func_def.ffi_sym : "");
      emit(cg, ", enlng_kind(%s));\n", pname);
      emit(cg, "        enlng_throw(_fmsg);\n");
      emit(cg, "    }\n");
      break;
    default:
      emit(cg, "    enlng_throw(\"Unknown C library input kind.\");\n");
      emit(cg, "    int64_t _fa%d = 0;\n", p);
      break;
    }
  }

  emit(cg, "    typedef %s (*_ffi_fn_t)(", ffi_c_type(ret_type));
  if (pc == 0) {
    emit(cg, "void");
  } else {
    for (int p = 0; p < pc; p++) {
      emit(cg, "%s", ffi_c_type(arg_types ? arg_types[p] : ENLNG_FFI_I64));
      if (p < pc - 1)
        emit(cg, ", ");
    }
  }
  emit(cg, ");\n");
  emit(cg, "    _ffi_fn_t _cfn;\n");
  emit(cg, "    memcpy(&_cfn, &_ffi_fn, sizeof(_cfn));\n");

  switch (ret_type) {
  case ENLNG_FFI_VOID:
    emit(cg, "    _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    return enlng_make_null();\n");
    break;
  case ENLNG_FFI_I64:
    emit(cg, "    return enlng_make_int((int64_t)_cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, "));\n");
    break;
  case ENLNG_FFI_I32:
    emit(cg, "    return enlng_make_int((int64_t)(int32_t)_cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, "));\n");
    break;
  case ENLNG_FFI_F64:
    emit(cg, "    return enlng_make_float((double)_cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, "));\n");
    break;
  case ENLNG_FFI_CSTR:
    emit(cg, "    const char *_fr = _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    return _fr ? enlng_make_string(_fr) : enlng_make_null();\n");
    break;
  case ENLNG_FFI_PTR:
    emit(cg, "    void *_fr = _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    return _fr ? enlng_make_int((int64_t)(intptr_t)_fr) : enlng_make_null();\n");
    break;
  default:
    emit(cg, "    enlng_throw(\"Unknown C library return kind.\");\n");
    emit(cg, "    return enlng_make_null();\n");
    break;
  }
  emit(cg, "}\n\n");
}

char *codegen_generate(CodeGen *cg, ASTNode *program) {
  if (!program || program->type != AST_PROGRAM)
    return NULL;
  cg->program = program;

  emit(cg, "/* "
           "==================================================================="
           "== */\n");
  emit(cg, "/*  NATIVE C99 EXECUTABLE - COMPILED BY ENLANG SOVEREIGN COMPILER "
           "v%s */\n", ENLNG_VERSION);
  emit(cg, "/* "
           "==================================================================="
           "== */\n\n");

  emit(cg, "#include \"enlng_runtime.h\"\n\n");

  /* Forward declare all user functions */
  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *stmt = program->as.program.statements[i];
    if (stmt && stmt->type == AST_FUNCTION) {
      emit(cg, "EnlngVal enlng_user_%s(", stmt->as.func_def.name);
      if (stmt->as.func_def.param_count == 0) {
        emit(cg, "void");
      } else {
        for (int p = 0; p < stmt->as.func_def.param_count; p++) {
          emit(cg, "EnlngVal %s", cn(stmt->as.func_def.params[p]));
          if (p < stmt->as.func_def.param_count - 1)
            emit(cg, ", ");
        }
      }
      emit(cg, ");\n");
    }
  }
  emit(cg, "static EnlngVal enlng_call_value(EnlngVal f, const char *name, int argc, EnlngVal *a);\n");
  emit(cg, "\n");

  /* Names made at the top of the program are visible to functions (read
     only). Each one becomes a file-level variable, and a macro keeps the
     plain spelling working everywhere; a parameter or local of the same
     name shadows it, as it should. */
  int g_count = 0;
  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *stmt = program->as.program.statements[i];
    if (!stmt || stmt->type != AST_DECLARATION || !stmt->as.decl.name)
      continue;
    bool seen = false;
    for (int j = 0; j < i && !seen; j++) {
      ASTNode *o = program->as.program.statements[j];
      seen = o && o->type == AST_DECLARATION && o->as.decl.name &&
             strcmp(o->as.decl.name, stmt->as.decl.name) == 0;
    }
    if (seen)
      continue;
    emit(cg, "static EnlngVal enlng_g_%s;\n", stmt->as.decl.name);
    emit(cg, "#define %s enlng_g_%s\n", cn(stmt->as.decl.name),
         stmt->as.decl.name);
    g_count++;
  }
  if (g_count > 0) {
    emit(cg, "static EnlngVal *_enlng_g_roots[] = {\n");
    for (int i = 0; i < program->as.program.count; i++) {
      ASTNode *stmt = program->as.program.statements[i];
      if (!stmt || stmt->type != AST_DECLARATION || !stmt->as.decl.name)
        continue;
      bool seen = false;
      for (int j = 0; j < i && !seen; j++) {
        ASTNode *o = program->as.program.statements[j];
        seen = o && o->type == AST_DECLARATION && o->as.decl.name &&
               strcmp(o->as.decl.name, stmt->as.decl.name) == 0;
      }
      if (!seen)
        emit(cg, "    &enlng_g_%s,\n", stmt->as.decl.name);
    }
    emit(cg, "};\n");
  }
  emit(cg, "\n");

  /* Emit function definitions */
  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *stmt = program->as.program.statements[i];
    if (stmt && stmt->type == AST_FUNCTION) {
      if (stmt->as.func_def.is_ffi) {
        emit_ffi_function(cg, stmt);
        continue;
      }
      int nslots = count_fn_gc_slots(program, stmt);
      emit(cg, "EnlngVal enlng_user_%s(", stmt->as.func_def.name);
      if (stmt->as.func_def.param_count == 0) {
        emit(cg, "void");
      } else {
        for (int p = 0; p < stmt->as.func_def.param_count; p++) {
          emit(cg, "EnlngVal %s", cn(stmt->as.func_def.params[p]));
          if (p < stmt->as.func_def.param_count - 1)
            emit(cg, ", ");
        }
      }
      emit(cg, ") {\n");
      emit(cg, "    EnlngVal *_gc_slots[%d];\n", nslots ? nslots : 1);
      emit(cg, "    EnlngRootFrame _gc_frame = { enlng_native_roots, _gc_slots, 0 };\n");
      emit(cg, "    enlng_native_roots = &_gc_frame;\n");
      scope_clear(cg);
      fn_global_count = 0;
      for (int p = 0; p < stmt->as.func_def.param_count; p++) {
        scope_add(cg, stmt->as.func_def.params[p]);
        emit(cg, "    _gc_slots[_gc_frame.count++] = &%s;\n",
             cn(stmt->as.func_def.params[p]));
      }

      cg_in_main = false;
      cg->indent_level = 1;
      for (int b = 0; b < stmt->as.func_def.body_count; b++) {
        /* Implicit return check: if last statement is an expression */
        ASTNode *bstmt = stmt->as.func_def.body[b];
        if (b == stmt->as.func_def.body_count - 1 &&
            bstmt->type == AST_EXPR_STMT) {
          emit_indent(cg);
          emit(cg, "{ EnlngVal _ret = ");
          generate_expression(cg, bstmt->as.expr_stmt.expr);
          emit(cg, "; enlng_native_roots = _gc_frame.prev; return _ret; }\n");
        } else {
          generate_statement(cg, bstmt);
        }
      }

      emit_indent(cg);
      emit(cg, "enlng_native_roots = _gc_frame.prev;\n");
      emit_indent(cg);
      emit(cg, "return enlng_make_null();\n");
      emit(cg, "}\n\n");
    }
  }

  /* Calling a function held in a value: find it by name, check the inputs. */
  emit(cg, "static EnlngVal enlng_call_value(EnlngVal f, const char *name, int argc, EnlngVal *a) {\n");
  emit(cg, "    if (f.type != ENLNG_VAL_FUNC) {\n");
  emit(cg, "        enlng_not_a_function(name, f);\n");
  emit(cg, "        return enlng_make_null();\n");
  emit(cg, "    }\n");
  emit(cg, "    if (f.as.fn->builtin)\n");
  emit(cg, "        return enlng_call_builtin_value(f.as.fn->name, argc, a);\n");
  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *stmt = program->as.program.statements[i];
    if (!stmt || stmt->type != AST_FUNCTION)
      continue;
    int pc = stmt->as.func_def.param_count;
    int hc = stmt->as.func_def.hidden_count;
    int own = pc - hc;
    int lo = stmt->as.func_def.has_defaults ? stmt->as.func_def.min_count : own;
    const char *shown = stmt->as.func_def.shown ? stmt->as.func_def.shown
                                                : stmt->as.func_def.name;
    emit(cg, "    if (strcmp(f.as.fn->name, \"%s\") == 0) {\n", stmt->as.func_def.name);
    emit(cg, "        if (argc < %d || argc > %d) enlng_wrong_arity_range(\"%s\", %d, %d, argc);\n",
         lo, own, shown, lo, own);
    emit(cg, "        return enlng_user_%s(", stmt->as.func_def.name);
    for (int p = 0; p < pc; p++) {
      if (p < lo)
        emit(cg, "a[%d]", p);
      else if (p < own)
        emit(cg, "(argc > %d ? a[%d] : enlng_make_null())", p, p);
      else
        emit(cg, "f.as.fn->caps[%d]", p - own);
      emit(cg, "%s", p < pc - 1 ? ", " : "");
    }
    emit(cg, ");\n    }\n");
  }
  emit(cg, "    (void)a;\n");
  emit(cg, "    return enlng_make_null();\n");
  emit(cg, "}\n\n");

  emit(cg, "static EnlngVal enlng_hook_call(EnlngVal f, int argc, EnlngVal *a) {\n");
  emit(cg, "    EnlngRootFrame *_saved_roots = enlng_native_roots;\n");
  emit(cg, "    int _base = enlng_try_stack.eg_depth;\n");
  emit(cg, "    if (_base < ENLNG_MAX_TRY) {\n");
  emit(cg, "        enlng_try_stack.eg_depth = _base + 1;\n");
  emit(cg, "        if (setjmp(enlng_try_stack.eg_jb[_base]) == 0) {\n");
  emit(cg, "            EnlngVal _r = enlng_call_value(f, \"function\", argc, a);\n");
  emit(cg, "            enlng_try_stack.eg_depth = _base;\n");
  emit(cg, "            return _r;\n");
  emit(cg, "        }\n");
  emit(cg, "        enlng_try_stack.eg_depth = _base;\n");
  emit(cg, "        enlng_native_roots = _saved_roots;\n");
  emit(cg, "        enlng_throw(enlng_try_stack.eg_msg);\n");
  emit(cg, "    }\n");
  emit(cg, "    return enlng_call_value(f, \"function\", argc, a);\n");
  emit(cg, "}\n\n");

  /* Emit main() */
  int main_slots = count_main_gc_slots(program);
  emit(cg, "int main(int argc, char* argv[]) {\n");
  emit(cg, "    enlng_console_utf8();\n");
  emit(cg, "    enlng_call_hook = enlng_hook_call;\n");
  emit(cg, "    enlng_set_args(argc - 1, argv + 1);\n");
  if (g_count > 0) {
    emit(cg, "    enlng_native_globals = _enlng_g_roots;\n");
    emit(cg, "    enlng_native_global_count = %d;\n", g_count);
  }
  emit(cg, "    EnlngVal *_gc_slots[%d];\n", main_slots ? main_slots : 1);
  emit(cg, "    EnlngRootFrame _gc_frame = { enlng_native_roots, _gc_slots, 0 };\n");
  emit(cg, "    enlng_native_roots = &_gc_frame;\n");
  cg_in_main = true;
  cg->indent_level = 1;
  scope_clear(cg);
  fn_global_count = 0;

  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *stmt = program->as.program.statements[i];
    if (stmt && stmt->type == AST_DECLARATION) {
      /* a top-level name is the file-level variable, not a local of main */
      scope_add(cg, stmt->as.decl.name);
      emit_indent(cg);
      emit(cg, "%s = ", cn(stmt->as.decl.name));
      if (stmt->as.decl.is_frozen)
        emit(cg, "enlng_freeze_val(");
      generate_expression(cg, stmt->as.decl.init_expr);
      if (stmt->as.decl.is_frozen)
        emit(cg, ")");
      emit(cg, ";\n");
    } else if (stmt && stmt->type != AST_FUNCTION) {
      generate_statement(cg, stmt);
    }
  }

  emit_indent(cg);
  emit(cg, "enlng_native_roots = _gc_frame.prev;\n");
  emit_indent(cg);
  emit(cg, "return 0;\n");
  emit(cg, "}\n");

  return cg->buffer;
}
