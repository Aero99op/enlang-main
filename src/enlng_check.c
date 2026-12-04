/* =====================================================================
 *  src/enlng_check.c — Enlng Wave 3 Pure-C99 Gradual Static Type Checker
 *
 *  Included directly by enlng.c after src/enlng_parser.c so it reads AST
 *  annotations, generic parameters (<T>), and OOP class/contract tables
 *  directly without duplicating parser state. Zero heap leaks on exit.
 * ===================================================================== */

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  int line;
  int col;
  int severity; /* 1 = Error, 2 = Warning */
  char code[24];
  char message[256];
} EnlngCheckDiag;

typedef struct {
  EnlngCheckDiag *items;
  int count;
  int cap;
} TcDiagList;

typedef struct {
  char *name;
  char *type;
  bool explicit_ann;
  int depth;
} TcSym;

typedef struct {
  ASTNode *prog;
  TcDiagList *diags;
  ASTNode **fns;
  int nfn;
  TcSym *syms;
  int nsym;
  int cap_sym;
  int depth;
  ASTNode *cur_fn;
  char **gvar_names;
  char **gvar_types;
  int ngvars;
} TcCtx;

static void tc_emit(TcDiagList *d, int line, int col, int sev,
                    const char *code, const char *msg) {
  if (!d)
    return;
  if (d->count >= d->cap) {
    d->cap = d->cap ? d->cap * 2 : 16;
    d->items = (EnlngCheckDiag *)realloc(d->items,
                                         sizeof(EnlngCheckDiag) * (size_t)d->cap);
  }
  EnlngCheckDiag *it = &d->items[d->count++];
  it->line = line > 0 ? line : 1;
  it->col = col > 0 ? col : 1;
  it->severity = sev;
  snprintf(it->code, sizeof(it->code), "%s", code ? code : "E_TYPE");
  snprintf(it->message, sizeof(it->message), "%s", msg ? msg : "Type error");
}

static bool tc_is_type_var_name(const char *t, const ASTNode *fn) {
  if (!t || !t[0])
    return false;
  if (fn && fn->type == AST_FUNCTION) {
    for (int i = 0; i < fn->as.func_def.type_param_count; i++) {
      if (fn->as.func_def.type_params[i] &&
          strcmp(fn->as.func_def.type_params[i], t) == 0)
        return true;
    }
  }
  if (strlen(t) == 1 && isupper((unsigned char)t[0]))
    return true;
  return false;
}

static void tc_norm_base(const char *in, char *base_out, size_t bsz,
                         char *arg_out, size_t asz) {
  base_out[0] = '\0';
  if (arg_out && asz > 0)
    arg_out[0] = '\0';
  if (!in || !in[0]) {
    snprintf(base_out, bsz, "any");
    return;
  }
  const char *lt = strchr(in, '<');
  char raw[128];
  if (lt) {
    size_t bl = (size_t)(lt - in);
    if (bl >= sizeof(raw))
      bl = sizeof(raw) - 1;
    memcpy(raw, in, bl);
    raw[bl] = '\0';
    if (arg_out && asz > 0) {
      const char *gt = strrchr(lt + 1, '>');
      size_t al = gt ? (size_t)(gt - (lt + 1)) : strlen(lt + 1);
      if (al >= asz)
        al = asz - 1;
      memcpy(arg_out, lt + 1, al);
      arg_out[al] = '\0';
    }
  } else {
    snprintf(raw, sizeof(raw), "%s", in);
  }
  if (strcmp(raw, "whole number") == 0 || strcmp(raw, "small number") == 0 ||
      strcmp(raw, "unsigned whole number") == 0 || strcmp(raw, "int") == 0 ||
      strcmp(raw, "i64") == 0)
    snprintf(base_out, bsz, "int");
  else if (strcmp(raw, "decimal") == 0 || strcmp(raw, "small float") == 0 ||
           strcmp(raw, "float") == 0 || strcmp(raw, "f64") == 0)
    snprintf(base_out, bsz, "float");
  else if (strcmp(raw, "str") == 0 || strcmp(raw, "string") == 0 ||
           strcmp(raw, "text") == 0)
    snprintf(base_out, bsz, "text");
  else if (strcmp(raw, "bool") == 0 || strcmp(raw, "boolean") == 0)
    snprintf(base_out, bsz, "boolean");
  else
    snprintf(base_out, bsz, "%s", raw);
}

static const char *tc_split_arg(const char *args, int idx, char *buf, size_t bsz) {
  int cur = 0, depth = 0;
  const char *start = args;
  for (const char *p = args;; p++) {
    char c = *p;
    if (c == '<')
      depth++;
    else if (c == '>' && depth > 0)
      depth--;
    else if ((c == ',' && depth == 0) || c == '\0') {
      if (cur == idx) {
        size_t len = (size_t)(p - start);
        while (len > 0 && *start == ' ') {
          start++;
          len--;
        }
        while (len > 0 && start[len - 1] == ' ')
          len--;
        if (len >= bsz)
          len = bsz - 1;
        memcpy(buf, start, len);
        buf[len] = '\0';
        return buf;
      }
      if (c == '\0')
        break;
      cur++;
      start = p + 1;
    }
  }
  buf[0] = '\0';
  return NULL;
}

static bool tc_compatible(const char *expected, const char *actual) {
  char eb[128], ea[128], ab[128], aa[128];
  tc_norm_base(expected, eb, sizeof(eb), ea, sizeof(ea));
  tc_norm_base(actual, ab, sizeof(ab), aa, sizeof(aa));
  if (strcmp(eb, "any") == 0 || strcmp(ab, "any") == 0)
    return true;
  if (strcmp(eb, "number") == 0 &&
      (strcmp(ab, "int") == 0 || strcmp(ab, "float") == 0 ||
       strcmp(ab, "number") == 0))
    return true;
  if (strcmp(eb, ab) == 0) {
    if (!ea[0] || !aa[0])
      return true;
    for (int i = 0; i < 8; i++) {
      char epart[128], apart[128];
      const char *ep = tc_split_arg(ea, i, epart, sizeof(epart));
      const char *ap = tc_split_arg(aa, i, apart, sizeof(apart));
      if (!ep && !ap)
        break;
      if (!ep || !ap)
        return false;
      if (!tc_compatible(ep, ap))
        return false;
    }
    return true;
  }
  int aci = oop_find_class(ab);
  int eci = oop_find_class(eb);
  if (aci >= 0 && eci >= 0) {
    for (int m = 0; m < g_cls[aci].nmro; m++)
      if (g_cls[aci].mro[m] == eci)
        return true;
    return false;
  }
  if (aci >= 0 && oop_find_contract(eb) >= 0)
    return oop_has_contract(aci, eb);
  return false;
}

static void tc_subst_type(const char *ty, ASTNode *fn, char **names,
                          char **vals, int nbind, char *out, size_t osz) {
  if (!ty || !ty[0]) {
    snprintf(out, osz, "any");
    return;
  }
  if (tc_is_type_var_name(ty, fn)) {
    for (int i = 0; i < nbind; i++) {
      if (strcmp(names[i], ty) == 0) {
        snprintf(out, osz, "%s", vals[i]);
        return;
      }
    }
    snprintf(out, osz, "any");
    return;
  }
  const char *lt = strchr(ty, '<');
  if (!lt) {
    snprintf(out, osz, "%s", ty);
    return;
  }
  size_t bl = (size_t)(lt - ty);
  char args[128];
  const char *gt = strrchr(lt + 1, '>');
  size_t al = gt ? (size_t)(gt - (lt + 1)) : strlen(lt + 1);
  if (al >= sizeof(args))
    al = sizeof(args) - 1;
  memcpy(args, lt + 1, al);
  args[al] = '\0';
  size_t pos = 0;
  if (bl >= osz - 3)
    bl = osz - 4;
  memcpy(out, ty, bl);
  pos += bl;
  out[pos++] = '<';
  for (int i = 0; i < 8; i++) {
    char pbuf[128], sbuf[128];
    const char *p = tc_split_arg(args, i, pbuf, sizeof(pbuf));
    if (!p)
      break;
    tc_subst_type(p, fn, names, vals, nbind, sbuf, sizeof(sbuf));
    if (i > 0 && pos + 1 < osz)
      out[pos++] = ',';
    size_t sl = strlen(sbuf);
    if (pos + sl + 2 >= osz)
      break;
    memcpy(out + pos, sbuf, sl);
    pos += sl;
  }
  if (pos + 1 < osz)
    out[pos++] = '>';
  out[pos] = '\0';
}

static void tc_push_sym(TcCtx *c, const char *name, const char *type, bool explicit_ann) {
  if (!name)
    return;
  for (int i = c->nsym - 1; i >= 0 && c->syms[i].depth == c->depth; i--) {
    if (strcmp(c->syms[i].name, name) == 0) {
      free(c->syms[i].type);
      c->syms[i].type = enlng_strdup(type ? type : "any");
      c->syms[i].explicit_ann = explicit_ann;
      return;
    }
  }
  if (c->nsym >= c->cap_sym) {
    c->cap_sym = c->cap_sym ? c->cap_sym * 2 : 64;
    c->syms = (TcSym *)realloc(c->syms, sizeof(TcSym) * (size_t)c->cap_sym);
  }
  c->syms[c->nsym].name = enlng_strdup(name);
  c->syms[c->nsym].type = enlng_strdup(type ? type : "any");
  c->syms[c->nsym].explicit_ann = explicit_ann;
  c->syms[c->nsym].depth = c->depth;
  c->nsym++;
}

static TcSym *tc_find_sym(TcCtx *c, const char *name) {
  if (!name)
    return NULL;
  for (int i = c->nsym - 1; i >= 0; i--)
    if (strcmp(c->syms[i].name, name) == 0)
      return &c->syms[i];
  return NULL;
}

static void tc_pop_depth(TcCtx *c, int to_depth) {
  while (c->nsym > 0 && c->syms[c->nsym - 1].depth >= to_depth) {
    free(c->syms[c->nsym - 1].name);
    free(c->syms[c->nsym - 1].type);
    c->nsym--;
  }
}

static ASTNode *tc_find_fn(TcCtx *c, const char *name) {
  if (!name)
    return NULL;
  for (int i = 0; i < c->nfn; i++) {
    if (c->fns[i] && c->fns[i]->as.func_def.name &&
        strcmp(c->fns[i]->as.func_def.name, name) == 0)
      return c->fns[i];
  }
  return NULL;
}

static const char *tc_builtin_ret_type(const char *name) {
  if (!name)
    return "any";
  if (strcmp(name, "len") == 0 || strcmp(name, "to_int") == 0 ||
      strcmp(name, "ord") == 0 || strcmp(name, "tensor_ndim") == 0 ||
      strcmp(name, "tensor_size") == 0)
    return "int";
  if (strcmp(name, "to_float") == 0 || strcmp(name, "tensor_dot") == 0 ||
      strcmp(name, "tensor_sum") == 0 || strcmp(name, "tensor_mean") == 0 ||
      strcmp(name, "tensor_min") == 0 || strcmp(name, "tensor_max") == 0 ||
      strcmp(name, "tensor_norm") == 0 || strcmp(name, "tensor_get") == 0)
    return "float";
  if (strcmp(name, "abs") == 0)
    return "number";
  if (strcmp(name, "to_text") == 0 || strcmp(name, "type_of") == 0 ||
      strcmp(name, "chr") == 0 || strcmp(name, "join") == 0 ||
      strcmp(name, "error_type") == 0 || strcmp(name, "tensor_dtype") == 0 ||
      strcmp(name, "tensor_simd_backend") == 0)
    return "text";
  if (strcmp(name, "is_kind") == 0 || strcmp(name, "has_key") == 0 ||
      strcmp(name, "gen_done") == 0)
    return "boolean";
  if (strcmp(name, "split") == 0)
    return "list<text>";
  if (strcmp(name, "keys") == 0 || strcmp(name, "values") == 0 ||
      strcmp(name, "tensor_shape") == 0 || strcmp(name, "tensor_to_list") == 0)
    return "list";
  if (strncmp(name, "tensor", 6) == 0 && strcmp(name, "tensor_set") != 0)
    return "tensor";
  return "any";
}

static void tc_infer_expr(TcCtx *c, ASTNode *e, char *out, size_t osz);

static bool tc_unify_param(TcCtx *c, ASTNode *fn, const char *pt,
                           const char *at, char **bnames, char **bvals,
                           int *nbind, int line, const char *fname, int idx) {
  if (!pt || !pt[0])
    return true;
  if (tc_is_type_var_name(pt, fn)) {
    for (int i = 0; i < *nbind; i++) {
      if (strcmp(bnames[i], pt) == 0) {
        if (!tc_compatible(bvals[i], at) && !tc_compatible(at, bvals[i])) {
          char msg[256];
          snprintf(msg, sizeof(msg),
                   "Type mismatch for generic '%s' in call to '%s' input %d: "
                   "expected '%s', got '%s'.",
                   pt, fname, idx + 1, bvals[i], at);
          tc_emit(c->diags, line, 1, 1, "E_TYPE", msg);
          return false;
        }
        return true;
      }
    }
    if (strcmp(at, "any") != 0 && *nbind < 16) {
      bnames[*nbind] = enlng_strdup(pt);
      bvals[*nbind] = enlng_strdup(at);
      (*nbind)++;
    }
    return true;
  }
  const char *plt = strchr(pt, '<');
  const char *alt = strchr(at, '<');
  if (plt && alt) {
    char pbase[64], abase[64];
    tc_norm_base(pt, pbase, sizeof(pbase), NULL, 0);
    tc_norm_base(at, abase, sizeof(abase), NULL, 0);
    if (!tc_compatible(pbase, abase)) {
      char msg[256];
      snprintf(msg, sizeof(msg),
               "Input %d of '%s' expects '%s', but got '%s'.",
               idx + 1, fname, pt, at);
      tc_emit(c->diags, line, 1, 1, "E_TYPE", msg);
      return false;
    }
    char pargs[128], aargs[128];
    const char *pgt = strrchr(plt + 1, '>');
    const char *agt = strrchr(alt + 1, '>');
    size_t pl = pgt ? (size_t)(pgt - (plt + 1)) : strlen(plt + 1);
    size_t al = agt ? (size_t)(agt - (alt + 1)) : strlen(alt + 1);
    if (pl >= sizeof(pargs)) pl = sizeof(pargs) - 1;
    if (al >= sizeof(aargs)) al = sizeof(aargs) - 1;
    memcpy(pargs, plt + 1, pl); pargs[pl] = '\0';
    memcpy(aargs, alt + 1, al); aargs[al] = '\0';
    for (int i = 0; i < 8; i++) {
      char pb[128], ab[128];
      const char *pp = tc_split_arg(pargs, i, pb, sizeof(pb));
      const char *ap = tc_split_arg(aargs, i, ab, sizeof(ab));
      if (!pp && !ap) break;
      if (!pp || !ap) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Input %d of '%s' expects '%s', but got '%s'.",
                 idx + 1, fname, pt, at);
        tc_emit(c->diags, line, 1, 1, "E_TYPE", msg);
        return false;
      }
      if (!tc_unify_param(c, fn, pp, ap, bnames, bvals, nbind, line, fname, idx))
        return false;
    }
    return true;
  }
  char resolved[128];
  tc_subst_type(pt, fn, bnames, bvals, *nbind, resolved, sizeof(resolved));
  if (!tc_compatible(resolved, at)) {
    char msg[256];
    snprintf(msg, sizeof(msg),
             "Input %d of '%s' expects '%s', but got '%s'.",
             idx + 1, fname, resolved, at);
    tc_emit(c->diags, line, 1, 1, "E_TYPE", msg);
    return false;
  }
  return true;
}

static void tc_check_call(TcCtx *c, ASTNode *n, char *ret_out, size_t rsz) {
  const char *fname = n->as.call_expr.func_name;
  int argc = n->as.call_expr.arg_count;
  snprintf(ret_out, rsz, "any");

  if (!fname)
    return;
  if (n->as.call_expr.builtin_only) {
    for (int i = 0; i < argc; i++) {
      char tmp[128];
      tc_infer_expr(c, n->as.call_expr.args[i], tmp, sizeof(tmp));
    }
    snprintf(ret_out, rsz, "%s", tc_builtin_ret_type(fname));
    return;
  }
  if (strncmp(fname, "oop_", 4) == 0) {
    for (int i = 0; i < argc; i++) {
      char tmp[128];
      tc_infer_expr(c, n->as.call_expr.args[i], tmp, sizeof(tmp));
    }
    return;
  }

  ASTNode *fn = tc_find_fn(c, fname);
  if (!fn) {
    for (int i = 0; i < argc; i++) {
      char tmp[128];
      tc_infer_expr(c, n->as.call_expr.args[i], tmp, sizeof(tmp));
    }
    snprintf(ret_out, rsz, "%s", tc_builtin_ret_type(fname));
    return;
  }

  int own = fn->as.func_def.param_count - fn->as.func_def.hidden_count;
  int va = fn->as.func_def.vararg_idx;
  int kwa = fn->as.func_def.kwarg_idx;
  int fixed = (va >= 0 && va < own) ? va : ((kwa >= 0 && kwa < own) ? kwa : own);
  int lo = fn->as.func_def.has_defaults ? fn->as.func_def.min_count : fixed;
  if (lo > fixed)
    lo = fixed;

  if (!n->as.call_expr.direct_full_args) {
    if (argc < lo || (va < 0 && argc > fixed)) {
      char msg[256];
      if (va >= 0)
        snprintf(msg, sizeof(msg),
                 "'%s' requires at least %d input(s), but got %d.",
                 fname, lo, argc);
      else if (lo == fixed)
        snprintf(msg, sizeof(msg),
                 "'%s' expects %d input(s), but got %d.",
                 fname, fixed, argc);
      else
        snprintf(msg, sizeof(msg),
                 "'%s' expects %d to %d inputs, but got %d.",
                 fname, lo, fixed, argc);
      tc_emit(c->diags, n->line, 1, 1, "E_ARITY", msg);
    }
  }

  char *bnames[16], *bvals[16];
  int nbind = 0;
  for (int i = 0; i < argc; i++) {
    char at[128];
    tc_infer_expr(c, n->as.call_expr.args[i], at, sizeof(at));
    if (i < own && fn->as.func_def.param_types && fn->as.func_def.param_types[i]) {
      bool omitted_default =
          fn->as.func_def.has_defaults && i >= lo &&
          n->as.call_expr.args[i] &&
          n->as.call_expr.args[i]->type == AST_EXPR_LITERAL_NULL;
      if (!omitted_default && strcmp(at, "any") != 0) {
        tc_unify_param(c, fn, fn->as.func_def.param_types[i], at,
                       bnames, bvals, &nbind, n->line, fname, i);
      }
    }
  }
  if (fn->as.func_def.ret_type) {
    tc_subst_type(fn->as.func_def.ret_type, fn, bnames, bvals, nbind, ret_out, rsz);
  }
  for (int i = 0; i < nbind; i++) {
    free(bnames[i]);
    free(bvals[i]);
  }
}

static void tc_infer_expr(TcCtx *c, ASTNode *e, char *out, size_t osz) {
  if (!e) {
    snprintf(out, osz, "null");
    return;
  }
  switch (e->type) {
  case AST_EXPR_LITERAL_INT:
    snprintf(out, osz, "int");
    return;
  case AST_EXPR_LITERAL_FLOAT:
    snprintf(out, osz, "float");
    return;
  case AST_EXPR_LITERAL_STRING:
    snprintf(out, osz, "text");
    return;
  case AST_EXPR_LITERAL_BOOL:
    snprintf(out, osz, "boolean");
    return;
  case AST_EXPR_LITERAL_NULL:
    snprintf(out, osz, "null");
    return;
  case AST_EXPR_LAMBDA:
    snprintf(out, osz, "function");
    return;
  case AST_EXPR_COUNT_OF:
  case AST_EXPR_COUNT_IN:
  case AST_EXPR_FIND:
    snprintf(out, osz, "int");
    return;
  case AST_EXPR_SPLIT:
    snprintf(out, osz, "list<text>");
    return;
  case AST_EXPR_JOIN:
  case AST_EXPR_REPLACE:
  case AST_EXPR_TRIM:
  case AST_EXPR_TO_UPPER:
  case AST_EXPR_TO_LOWER:
    snprintf(out, osz, "text");
    return;
  case AST_EXPR_LIST_LITERAL: {
    if (e->as.list_literal.count == 0) {
      snprintf(out, osz, "list");
      return;
    }
    char first_t[128];
    tc_infer_expr(c, e->as.list_literal.elements[0], first_t, sizeof(first_t));
    bool homo = strcmp(first_t, "any") != 0 && !strchr(first_t, '<');
    for (int i = 1; i < e->as.list_literal.count; i++) {
      char et[128];
      tc_infer_expr(c, e->as.list_literal.elements[i], et, sizeof(et));
      if (homo && strcmp(et, first_t) != 0)
        homo = false;
    }
    if (homo)
      snprintf(out, osz, "list<%s>", first_t);
    else
      snprintf(out, osz, "list");
    return;
  }
  case AST_EXPR_MAP_LITERAL: {
    for (int i = 0; i < e->as.map_literal.count; i++) {
      char tmp[128];
      tc_infer_expr(c, e->as.map_literal.values[i], tmp, sizeof(tmp));
    }
    if (e->as.map_literal.count > 0 && e->as.map_literal.keys[0] &&
        strcmp(e->as.map_literal.keys[0], "__class") == 0 &&
        e->as.map_literal.values[0] &&
        e->as.map_literal.values[0]->type == AST_EXPR_LITERAL_STRING) {
      snprintf(out, osz, "%s", e->as.map_literal.values[0]->as.literal.string_val);
      return;
    }
    snprintf(out, osz, "map");
    return;
  }
  case AST_EXPR_VARIABLE: {
    TcSym *s = tc_find_sym(c, e->as.variable.name);
    if (s && s->type)
      snprintf(out, osz, "%s", s->type);
    else
      snprintf(out, osz, "any");
    return;
  }
  case AST_EXPR_UNARY: {
    char ot[128];
    tc_infer_expr(c, e->as.unary_expr.operand, ot, sizeof(ot));
    if (e->as.unary_expr.op == ENLNG_TOKEN_NOT)
      snprintf(out, osz, "boolean");
    else if (strcmp(ot, "int") == 0 || strcmp(ot, "float") == 0 ||
             strcmp(ot, "number") == 0 || strcmp(ot, "tensor") == 0)
      snprintf(out, osz, "%s", ot);
    else
      snprintf(out, osz, "any");
    return;
  }
  case AST_EXPR_BINARY: {
    char lt[128], rt[128];
    tc_infer_expr(c, e->as.binary_expr.left, lt, sizeof(lt));
    tc_infer_expr(c, e->as.binary_expr.right, rt, sizeof(rt));
    EnlngTokenType op = e->as.binary_expr.op;
    if (op == ENLNG_TOKEN_EQ || op == ENLNG_TOKEN_NEQ || op == ENLNG_TOKEN_LT ||
        op == ENLNG_TOKEN_GT || op == ENLNG_TOKEN_LTE || op == ENLNG_TOKEN_GTE ||
        op == ENLNG_TOKEN_AND || op == ENLNG_TOKEN_OR) {
      snprintf(out, osz, "boolean");
      return;
    }
    if (op == ENLNG_TOKEN_ADD &&
        (strcmp(lt, "text") == 0 || strcmp(rt, "text") == 0)) {
      snprintf(out, osz, "text");
      return;
    }
    if (strcmp(lt, "int") == 0 && strcmp(rt, "int") == 0) {
      snprintf(out, osz, "int");
      return;
    }
    if ((strcmp(lt, "float") == 0 && (strcmp(rt, "int") == 0 || strcmp(rt, "float") == 0)) ||
        (strcmp(rt, "float") == 0 && strcmp(lt, "int") == 0)) {
      snprintf(out, osz, "float");
      return;
    }
    if (strcmp(lt, "tensor") == 0 || strcmp(rt, "tensor") == 0) {
      snprintf(out, osz, "tensor");
      return;
    }
    snprintf(out, osz, "any");
    return;
  }
  case AST_EXPR_TERNARY: {
    char ct[128], yt[128], nt[128];
    tc_infer_expr(c, e->as.ternary.cond, ct, sizeof(ct));
    tc_infer_expr(c, e->as.ternary.yes, yt, sizeof(yt));
    tc_infer_expr(c, e->as.ternary.no, nt, sizeof(nt));
    if (strcmp(yt, nt) == 0)
      snprintf(out, osz, "%s", yt);
    else
      snprintf(out, osz, "any");
    return;
  }
  case AST_EXPR_CALL:
    tc_check_call(c, e, out, osz);
    return;
  case AST_EXPR_INDEX: {
    char tmp[128];
    if (e->as.index_expr.target)
      tc_infer_expr(c, e->as.index_expr.target, tmp, sizeof(tmp));
    tc_infer_expr(c, e->as.index_expr.index_expr, tmp, sizeof(tmp));
    snprintf(out, osz, "any");
    return;
  }
  case AST_EXPR_FIELD: {
    char tmp[128];
    if (e->as.field_expr.target)
      tc_infer_expr(c, e->as.field_expr.target, tmp, sizeof(tmp));
    snprintf(out, osz, "any");
    return;
  }
  default:
    snprintf(out, osz, "any");
    return;
  }
}

static void tc_check_block(TcCtx *c, ASTNode **stmts, int count);

static void tc_check_stmt(TcCtx *c, ASTNode *s) {
  if (!s)
    return;
  switch (s->type) {
  case AST_FUNCTION: {
    ASTNode *prev_fn = c->cur_fn;
    int prev_depth = c->depth;
    c->cur_fn = s;
    c->depth++;
    int own = s->as.func_def.param_count - s->as.func_def.hidden_count;
    for (int i = 0; i < own; i++) {
      const char *pt = (s->as.func_def.param_types && s->as.func_def.param_types[i])
                           ? s->as.func_def.param_types[i]
                           : "any";
      tc_push_sym(c, s->as.func_def.params[i], pt,
                  s->as.func_def.param_types && s->as.func_def.param_types[i] != NULL);
    }
    tc_check_block(c, s->as.func_def.body, s->as.func_def.body_count);
    tc_pop_depth(c, c->depth);
    c->depth = prev_depth;
    c->cur_fn = prev_fn;
    break;
  }
  case AST_DECLARATION: {
    char rt[128];
    tc_infer_expr(c, s->as.decl.init_expr, rt, sizeof(rt));
    if (s->as.decl.type_ann) {
      if (strcmp(rt, "any") != 0 && !tc_compatible(s->as.decl.type_ann, rt)) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Cannot assign value of type '%s' to '%s' (declared as '%s').",
                 rt, s->as.decl.name, s->as.decl.type_ann);
        tc_emit(c->diags, s->line, 1, 1, "E_TYPE", msg);
      }
      tc_push_sym(c, s->as.decl.name, s->as.decl.type_ann, true);
    } else {
      tc_push_sym(c, s->as.decl.name, rt, false);
    }
    break;
  }
  case AST_MUTATION: {
    char rt[128];
    tc_infer_expr(c, s->as.mutation.val_expr, rt, sizeof(rt));
    TcSym *sym = tc_find_sym(c, s->as.mutation.name);
    if (sym && sym->explicit_ann && strcmp(rt, "any") != 0 &&
        !tc_compatible(sym->type, rt)) {
      char msg[256];
      snprintf(msg, sizeof(msg),
               "Cannot assign value of type '%s' to '%s' (declared as '%s').",
               rt, s->as.mutation.name, sym->type);
      tc_emit(c->diags, s->line, 1, 1, "E_TYPE", msg);
    }
    break;
  }
  case AST_GIVE: {
    char rt[128];
    if (s->as.give_stmt.expr)
      tc_infer_expr(c, s->as.give_stmt.expr, rt, sizeof(rt));
    else
      snprintf(rt, sizeof(rt), "null");
    if (c->cur_fn && c->cur_fn->as.func_def.ret_type) {
      const char *want = c->cur_fn->as.func_def.ret_type;
      if (!tc_is_type_var_name(want, c->cur_fn) &&
          strcmp(want, "void") != 0 && strcmp(want, "any") != 0 &&
          strcmp(rt, "any") != 0 && !tc_compatible(want, rt)) {
        char msg[256];
        snprintf(msg, sizeof(msg),
                 "Function '%s' declares return type '%s', but returns '%s'.",
                 c->cur_fn->as.func_def.name ? c->cur_fn->as.func_def.name : "fn",
                 want, rt);
        tc_emit(c->diags, s->line, 1, 1, "E_TYPE", msg);
      }
    }
    break;
  }
  case AST_YIELD: {
    char rt[128];
    if (s->as.yield_stmt.expr)
      tc_infer_expr(c, s->as.yield_stmt.expr, rt, sizeof(rt));
    break;
  }
  case AST_EXPR_STMT: {
    char tmp[128];
    tc_infer_expr(c, s->as.expr_stmt.expr, tmp, sizeof(tmp));
    break;
  }
  case AST_SHOW:
    for (int i = 0; i < s->as.show_stmt.count; i++) {
      char tmp[128];
      tc_infer_expr(c, s->as.show_stmt.items[i], tmp, sizeof(tmp));
    }
    break;
  case AST_WHEN: {
    char tmp[128];
    tc_infer_expr(c, s->as.when_stmt.condition, tmp, sizeof(tmp));
    c->depth++;
    tc_check_block(c, s->as.when_stmt.then_body, s->as.when_stmt.then_count);
    tc_pop_depth(c, c->depth);
    c->depth--;
    if (s->as.when_stmt.else_count > 0) {
      c->depth++;
      tc_check_block(c, s->as.when_stmt.else_body, s->as.when_stmt.else_count);
      tc_pop_depth(c, c->depth);
      c->depth--;
    }
    break;
  }
  case AST_FOR_RANGE: {
    char tmp[128];
    tc_infer_expr(c, s->as.for_range.start_expr, tmp, sizeof(tmp));
    tc_infer_expr(c, s->as.for_range.end_expr, tmp, sizeof(tmp));
    c->depth++;
    tc_push_sym(c, s->as.for_range.var_name, "int", false);
    tc_check_block(c, s->as.for_range.body, s->as.for_range.body_count);
    tc_pop_depth(c, c->depth);
    c->depth--;
    break;
  }
  case AST_FOR_EACH: {
    char ct[128];
    if (s->as.for_each.list_expr)
      tc_infer_expr(c, s->as.for_each.list_expr, ct, sizeof(ct));
    else
      snprintf(ct, sizeof(ct), "any");
    c->depth++;
    tc_push_sym(c, s->as.for_each.item_name, "any", false);
    tc_check_block(c, s->as.for_each.body, s->as.for_each.body_count);
    tc_pop_depth(c, c->depth);
    c->depth--;
    break;
  }
  case AST_REPEAT_WHILE:
  case AST_REPEAT_UNTIL: {
    char tmp[128];
    tc_infer_expr(c, s->as.repeat_loop.condition, tmp, sizeof(tmp));
    c->depth++;
    tc_check_block(c, s->as.repeat_loop.body, s->as.repeat_loop.body_count);
    tc_pop_depth(c, c->depth);
    c->depth--;
    break;
  }
  case AST_REPEAT_TIMES: {
    char tmp[128];
    tc_infer_expr(c, s->as.repeat_times.count_expr, tmp, sizeof(tmp));
    c->depth++;
    tc_check_block(c, s->as.repeat_times.body, s->as.repeat_times.body_count);
    tc_pop_depth(c, c->depth);
    c->depth--;
    break;
  }
  case AST_TRY: {
    c->depth++;
    tc_check_block(c, s->as.try_stmt.body, s->as.try_stmt.body_count);
    tc_pop_depth(c, c->depth);
    c->depth--;
    if (s->as.try_stmt.handler_count > 0) {
      c->depth++;
      tc_push_sym(c, s->as.try_stmt.err_name, "text", false);
      tc_check_block(c, s->as.try_stmt.handler, s->as.try_stmt.handler_count);
      tc_pop_depth(c, c->depth);
      c->depth--;
    }
    break;
  }
  case AST_INDEX_MUTATION: {
    char tmp[128];
    tc_infer_expr(c, s->as.index_mutation.index_expr, tmp, sizeof(tmp));
    tc_infer_expr(c, s->as.index_mutation.val_expr, tmp, sizeof(tmp));
    break;
  }
  default:
    break;
  }
}

static void tc_check_block(TcCtx *c, ASTNode **stmts, int count) {
  for (int i = 0; i < count; i++)
    tc_check_stmt(c, stmts[i]);
}

static void tc_check_contracts(TcCtx *c) {
  for (int ci = 0; ci < g_ncls; ci++) {
    OopClass *cls = &g_cls[ci];
    for (int k = 0; k < cls->ncontracts; k++) {
      int cid = oop_find_contract(cls->contracts[k]);
      if (cid < 0)
        continue;
      OopContract *ct = &g_contracts[cid];
      for (int mi = 0; mi < ct->nmethods; mi++) {
        const char *mname = ct->methods[mi];
        int margc = 0, owner = 0;
        if (!oop_find_method(ci, mname, &margc, &owner)) {
          char msg[256];
          snprintf(msg, sizeof(msg),
                   "Class '%s' follows contract '%s' but is missing required method '%s'.",
                   cls->name, ct->name, mname);
          tc_emit(c->diags, ct->line, 1, 1, "E_CONTRACT", msg);
          continue;
        }
        if (margc != ct->margc[mi]) {
          char msg[256];
          snprintf(msg, sizeof(msg),
                   "Method '%s.%s' takes %d input(s), but contract '%s' requires %d.",
                   cls->name, mname, margc, ct->name, ct->margc[mi]);
          tc_emit(c->diags, ct->line, 1, 1, "E_CONTRACT", msg);
          continue;
        }
        char full[300];
        snprintf(full, sizeof(full), "%s__%s", g_cls[owner].name, mname);
        ASTNode *mfn = tc_find_fn(c, full);
        if (mfn) {
          if (ct->mret_types && ct->mret_types[mi] && mfn->as.func_def.ret_type) {
            if (!tc_compatible(ct->mret_types[mi], mfn->as.func_def.ret_type)) {
              char msg[256];
              snprintf(msg, sizeof(msg),
                       "Method '%s.%s' returns '%s', incompatible with contract '%s' return type '%s'.",
                       cls->name, mname, mfn->as.func_def.ret_type,
                       ct->name, ct->mret_types[mi]);
              tc_emit(c->diags, mfn->line, 1, 1, "E_CONTRACT", msg);
            }
          }
          if (ct->mparam_types && ct->mparam_types[mi] && mfn->as.func_def.param_types) {
            for (int pi = 1; pi <= margc && pi < mfn->as.func_def.param_count; pi++) {
              const char *cpt = ct->mparam_types[mi][pi];
              const char *mpt = mfn->as.func_def.param_types[pi];
              if (cpt && mpt && !tc_compatible(cpt, mpt)) {
                char msg[256];
                snprintf(msg, sizeof(msg),
                         "Method '%s.%s' parameter %d expects '%s', incompatible with contract '%s' '%s'.",
                         cls->name, mname, pi, mpt, ct->name, cpt);
                tc_emit(c->diags, mfn->line, 1, 1, "E_CONTRACT", msg);
              }
            }
          }
        }
      }
    }
  }
}

int enlng_check_program(ASTNode *prog, EnlngCheckDiag **out_diags, int *out_count) {
  TcDiagList dl = {0};
  if (prog && prog->type == AST_PROGRAM) {
    TcCtx ctx = {0};
    ctx.prog = prog;
    ctx.diags = &dl;
    int cap_fn = prog->as.program.count + 8;
    ctx.fns = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)cap_fn);
    for (int i = 0; i < prog->as.program.count; i++) {
      ASTNode *s = prog->as.program.statements[i];
      if (s && s->type == AST_FUNCTION)
        ctx.fns[ctx.nfn++] = s;
    }
    tc_check_contracts(&ctx);
    for (int i = 0; i < prog->as.program.count; i++) {
      ASTNode *s = prog->as.program.statements[i];
      if (s && s->type == AST_DECLARATION)
        tc_check_stmt(&ctx, s);
    }
    for (int i = 0; i < prog->as.program.count; i++) {
      ASTNode *s = prog->as.program.statements[i];
      if (s && s->type == AST_FUNCTION)
        tc_check_stmt(&ctx, s);
    }
    for (int i = 0; i < prog->as.program.count; i++) {
      ASTNode *s = prog->as.program.statements[i];
      if (s && s->type != AST_FUNCTION && s->type != AST_DECLARATION)
        tc_check_stmt(&ctx, s);
    }
    tc_pop_depth(&ctx, 0);
    free(ctx.syms);
    free(ctx.fns);
  }
  if (out_diags)
    *out_diags = dl.items;
  else
    free(dl.items);
  if (out_count)
    *out_count = dl.count;
  return dl.count;
}
