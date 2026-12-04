/*
 * =====================================================================
 *   ENLANG SOVEREIGN PROGRAMMING LANGUAGE COMPILER (Pure C99 Native)
 *   src/enlng_parser.c - Deterministic Recursive Descent Parser (CFG)
 * =====================================================================
 */

#include "enlng_parser.h"
#include <ctype.h>
#include <stdarg.h>

void parser_init(Parser *parser, Token *tokens, int count) {
  parser->tokens = tokens;
  parser->token_count = count;
  parser->cursor = 0;
  parser->c_depth = 0;
  parser->ast_depth = 0;
  parser->stmt_depth = 0;
  parser->has_error = false;
  parser->error_msg[0] = '\0';
  parser->error_line = 0;
}

#define ENLNG_MAX_PARSE_C_DEPTH 180
#define ENLNG_MAX_AST_DEPTH     400
#define ENLNG_MAX_BLOCK_DEPTH   120
#define ENLNG_MAX_STMT_DEPTH    150
#define ENLNG_MAX_IMPORT_DEPTH  32

#define peek parser_peek
#define advance parser_advance

static Token *parser_peek(Parser *p, int offset) {
  if (p->cursor + offset >= p->token_count) {
    return &p->tokens[p->token_count - 1]; /* EOF */
  }
  return &p->tokens[p->cursor + offset];
}

static Token *advance(Parser *p) {
  if (p->cursor < p->token_count) {
    return &p->tokens[p->cursor++];
  }
  return &p->tokens[p->token_count - 1];
}

static bool check(Parser *p, EnlngTokenType type) {
  return peek(p, 0)->type == type;
}

static bool match(Parser *p, EnlngTokenType type) {
  if (check(p, type)) {
    advance(p);
    return true;
  }
  return false;
}

static void set_error(Parser *p, const char *msg, int line) {
  if (!p->has_error) {
    p->has_error = true;
    p->error_line = line;
    snprintf(p->error_msg, sizeof(p->error_msg), "%s", msg);
  }
}

/* A word of the language (stop, times, slc, ...) where a name was expected.
 * The lexer gives these their own token types, so the plain message would
 * not say why an ordinary-looking word was refused. */
static void name_error(Parser *p, const char *msg, int line) {
  Token *t = peek(p, 0);
  if (t && t->text && isalpha((unsigned char)t->text[0]) &&
      t->type != ENLNG_TOKEN_IDENTIFIER &&
      t->type != ENLNG_TOKEN_STRING_LITERAL &&
      t->type != ENLNG_TOKEN_AS && /* "remember as 5": the name is missing */
      !strchr(t->text, ' ')) {
    char buf[256];
    snprintf(buf, sizeof(buf),
             "'%s' is a word of the language and cannot be used as a name. "
             "Pick another name, such as my_%s",
             t->text, t->text);
    set_error(p, buf, line);
    return;
  }
  /* plus, times, and, ... reach the parser as their symbols */
  if (t && (t->type == ENLNG_TOKEN_ADD || t->type == ENLNG_TOKEN_SUB ||
            t->type == ENLNG_TOKEN_MUL || t->type == ENLNG_TOKEN_DIV ||
            t->type == ENLNG_TOKEN_MOD || t->type == ENLNG_TOKEN_AND ||
            t->type == ENLNG_TOKEN_OR || t->type == ENLNG_TOKEN_NOT)) {
    set_error(p, "Words such as plus, minus, times, divided, mod, and, or "
                 "and not are words of the language and cannot be used as "
                 "a name. Pick another name", line);
    return;
  }
  set_error(p, msg, line);
}

static void skip_newlines(Parser *p) {
  while (check(p, ENLNG_TOKEN_NEWLINE)) {
    advance(p);
  }
}

static void skip_ignorable(Parser *p) {
  while (check(p, ENLNG_TOKEN_NEWLINE) || check(p, ENLNG_TOKEN_INDENT) ||
         check(p, ENLNG_TOKEN_DEDENT)) {
    advance(p);
  }
}

static bool paren_call_info(Parser *p, int lparen_off, int *out_close_off,
                            bool *out_empty, bool *out_has_top_comma) {
  if (peek(p, lparen_off)->type != ENLNG_TOKEN_LPAREN)
    return false;
  int k = lparen_off + 1;
  int depth = 1;
  *out_empty = (peek(p, k)->type == ENLNG_TOKEN_RPAREN);
  *out_has_top_comma = false;
  while (peek(p, k)->type != ENLNG_TOKEN_EOF) {
    EnlngTokenType tt = peek(p, k)->type;
    if (tt == ENLNG_TOKEN_LPAREN || tt == ENLNG_TOKEN_LBRACKET ||
        tt == ENLNG_TOKEN_LBRACE) {
      depth++;
    } else if (tt == ENLNG_TOKEN_RPAREN || tt == ENLNG_TOKEN_RBRACKET ||
               tt == ENLNG_TOKEN_RBRACE) {
      depth--;
      if (depth == 0) {
        if (tt != ENLNG_TOKEN_RPAREN)
          return false;
        *out_close_off = k;
        return true;
      }
    } else if (tt == ENLNG_TOKEN_COMMA && depth == 1) {
      *out_has_top_comma = true;
    }
    k++;
  }
  return false;
}

static bool is_fstring_lparen(Parser *p, int lparen_off) {
  Token *lp = peek(p, lparen_off);
  Token *empty_str = peek(p, lparen_off + 1);
  Token *after_str = peek(p, lparen_off + 2);
  return lp->type == ENLNG_TOKEN_LPAREN &&
         empty_str->type == ENLNG_TOKEN_STRING_LITERAL &&
         empty_str->text && empty_str->text[0] == '\0' &&
         lp->line == empty_str->line && lp->col == empty_str->col &&
         (after_str->type == ENLNG_TOKEN_ADD ||
          after_str->type == ENLNG_TOKEN_RPAREN);
}

static bool has_token_on_line(Parser *p, EnlngTokenType type) {
  int i = 0;
  while (true) {
    Token *tok = peek(p, i);
    if (tok->type == ENLNG_TOKEN_NEWLINE || tok->type == ENLNG_TOKEN_EOF ||
        tok->type == ENLNG_TOKEN_DEDENT) {
      return false;
    }
    if (tok->type == type) {
      return true;
    }
    i++;
  }
}

static bool is_operator_or_closing(EnlngTokenType t) {
  return t == ENLNG_TOKEN_ADD || t == ENLNG_TOKEN_SUB || t == ENLNG_TOKEN_MUL ||
         t == ENLNG_TOKEN_DIV || t == ENLNG_TOKEN_MOD || t == ENLNG_TOKEN_EQ ||
         t == ENLNG_TOKEN_NEQ || t == ENLNG_TOKEN_GT || t == ENLNG_TOKEN_LT ||
         t == ENLNG_TOKEN_GTE || t == ENLNG_TOKEN_LTE || t == ENLNG_TOKEN_AND ||
         t == ENLNG_TOKEN_OR || t == ENLNG_TOKEN_RPAREN || t == ENLNG_TOKEN_RBRACKET ||
         t == ENLNG_TOKEN_RBRACE || t == ENLNG_TOKEN_COLON || t == ENLNG_TOKEN_COMMA ||
         t == ENLNG_TOKEN_NEWLINE || t == ENLNG_TOKEN_EOF || t == ENLNG_TOKEN_ASSIGN ||
         t == ENLNG_TOKEN_INC_BY || t == ENLNG_TOKEN_DEC_BY || t == ENLNG_TOKEN_DOT;
}

/* Forward declarations */
static ASTNode *parse_statement(Parser *p);
static ASTNode *ast_new(ASTNodeType type, int line);
static int mod_resolve(Parser *p, const char *alias, const char *member,
                       char *out, size_t outsz, int line);
static bool oop_starts_call(Parser *p);
static bool oop_starts_new(Parser *p);
static ASTNode *parse_oop_call(Parser *p);
static ASTNode *parse_oop_new(Parser *p);

/* ---------------------------------------------------------------------
 * Walking the tree
 * ------------------------------------------------------------------ */
typedef struct {
  char **v;
  int n, cap;
} NameSet;

static bool ns_has(const NameSet *s, const char *name) {
  if (!name)
    return false;
  for (int i = 0; i < s->n; i++)
    if (strcmp(s->v[i], name) == 0)
      return true;
  return false;
}

static void ns_add(NameSet *s, const char *name) {
  if (!name || ns_has(s, name))
    return;
  if (s->n >= s->cap) {
    s->cap = s->cap ? s->cap * 2 : 16;
    s->v = (char **)realloc(s->v, sizeof(char *) * s->cap);
  }
  s->v[s->n++] = (char *)name;
}

typedef void (*AstSlotFn)(ASTNode **slot, void *ctx);

static void ast_body_slots(ASTNode **body, int count, AstSlotFn fn, void *ctx) {
  for (int i = 0; i < count; i++)
    fn(&body[i], ctx);
}

/* Calls fn with the place of every node directly inside n, so a walker can
 * also replace a node. */
static void ast_each_child(ASTNode *n, AstSlotFn fn, void *ctx) {
  switch (n->type) {
  case AST_PROGRAM:
    ast_body_slots(n->as.program.statements, n->as.program.count, fn, ctx);
    break;
  case AST_DECLARATION:
    fn(&n->as.decl.init_expr, ctx);
    break;
  case AST_MUTATION:
    fn(&n->as.mutation.val_expr, ctx);
    break;
  case AST_WHEN:
    fn(&n->as.when_stmt.condition, ctx);
    ast_body_slots(n->as.when_stmt.then_body, n->as.when_stmt.then_count, fn, ctx);
    ast_body_slots(n->as.when_stmt.else_body, n->as.when_stmt.else_count, fn, ctx);
    break;
  case AST_TRY:
    ast_body_slots(n->as.try_stmt.body, n->as.try_stmt.body_count, fn, ctx);
    ast_body_slots(n->as.try_stmt.handler, n->as.try_stmt.handler_count, fn, ctx);
    break;
  case AST_FAIL:
    fn(&n->as.fail_stmt.message, ctx);
    break;
  case AST_FOR_RANGE:
    fn(&n->as.for_range.start_expr, ctx);
    fn(&n->as.for_range.end_expr, ctx);
    fn(&n->as.for_range.step_expr, ctx);
    ast_body_slots(n->as.for_range.body, n->as.for_range.body_count, fn, ctx);
    break;
  case AST_FOR_PAIR:
    ast_body_slots(n->as.for_pair.body, n->as.for_pair.body_count, fn, ctx);
    break;
  case AST_FOR_EACH:
    fn(&n->as.for_each.list_expr, ctx);
    ast_body_slots(n->as.for_each.body, n->as.for_each.body_count, fn, ctx);
    break;
  case AST_REPEAT_WHILE:
  case AST_REPEAT_UNTIL:
    fn(&n->as.repeat_loop.condition, ctx);
    ast_body_slots(n->as.repeat_loop.body, n->as.repeat_loop.body_count, fn, ctx);
    break;
  case AST_REPEAT_TIMES:
    fn(&n->as.repeat_times.count_expr, ctx);
    ast_body_slots(n->as.repeat_times.body, n->as.repeat_times.body_count, fn, ctx);
    break;
  case AST_FUNCTION:
    ast_body_slots(n->as.func_def.body, n->as.func_def.body_count, fn, ctx);
    break;
  case AST_GIVE:
    fn(&n->as.give_stmt.expr, ctx);
    break;
  case AST_SWAP:
    fn(&n->as.swap_stmt.left, ctx);
    fn(&n->as.swap_stmt.right, ctx);
    break;
  case AST_ARRANGE_STMT:
    fn(&n->as.arrange_stmt.indices_expr, ctx);
    break;
  case AST_INDEX_MUTATION:
    fn(&n->as.index_mutation.target_expr, ctx);
    fn(&n->as.index_mutation.index_expr, ctx);
    fn(&n->as.index_mutation.val_expr, ctx);
    break;
  case AST_SHOW:
    ast_body_slots(n->as.show_stmt.items, n->as.show_stmt.count, fn, ctx);
    break;
  case AST_EXPR_STMT:
    fn(&n->as.expr_stmt.expr, ctx);
    break;
  case AST_EXPR_BINARY:
    fn(&n->as.binary_expr.left, ctx);
    fn(&n->as.binary_expr.right, ctx);
    break;
  case AST_EXPR_UNARY:
    fn(&n->as.unary_expr.operand, ctx);
    break;
  case AST_EXPR_INDEX:
    fn(&n->as.index_expr.target, ctx);
    fn(&n->as.index_expr.index_expr, ctx);
    break;
  case AST_EXPR_FIELD:
    fn(&n->as.field_expr.target, ctx);
    break;
  case AST_EXPR_CALL:
    ast_body_slots(n->as.call_expr.args, n->as.call_expr.arg_count, fn, ctx);
    break;
  case AST_EXPR_COUNT_OF:
  case AST_EXPR_REVERSE:
  case AST_EXPR_TRIM:
  case AST_EXPR_TO_UPPER:
  case AST_EXPR_TO_LOWER:
  case AST_EXPR_SUM:
  case AST_EXPR_AVG:
  case AST_EXPR_MAX:
  case AST_EXPR_MIN:
    fn(&n->as.single_target_expr.target, ctx);
    break;
  case AST_EXPR_COUNT_IN:
  case AST_EXPR_SPLIT:
  case AST_EXPR_JOIN:
  case AST_EXPR_FIND:
    fn(&n->as.count_in_expr.target, ctx);
    fn(&n->as.count_in_expr.container, ctx);
    break;
  case AST_EXPR_REPLACE:
    fn(&n->as.replace_expr.target, ctx);
    fn(&n->as.replace_expr.replacement, ctx);
    fn(&n->as.replace_expr.container, ctx);
    break;
  case AST_EXPR_LIST_LITERAL:
    ast_body_slots(n->as.list_literal.elements, n->as.list_literal.count, fn, ctx);
    break;
  case AST_EXPR_MAP_LITERAL:
    ast_body_slots(n->as.map_literal.values, n->as.map_literal.count, fn, ctx);
    break;
  case AST_EXPR_LAMBDA:
    fn(&n->as.lambda_expr.fn, ctx);
    break;
  case AST_EXPR_TERNARY:
    fn(&n->as.ternary.cond, ctx);
    fn(&n->as.ternary.yes, ctx);
    fn(&n->as.ternary.no, ctx);
    break;
  case AST_DEFER:
    ast_body_slots(n->as.defer_stmt.body, n->as.defer_stmt.body_count, fn, ctx);
    break;
  case AST_YIELD:
    fn(&n->as.yield_stmt.expr, ctx);
    break;
  default:
    break;
  }
}

/* The places in a node that hold a name (not the nodes below it). */
typedef void (*AstNameFn)(char **name, void *ctx);

static void ast_each_name(ASTNode *n, AstNameFn fn, void *ctx) {
  switch (n->type) {
  case AST_DECLARATION: fn(&n->as.decl.name, ctx); break;
  case AST_MUTATION: fn(&n->as.mutation.name, ctx); break;
  case AST_FOR_RANGE: fn(&n->as.for_range.var_name, ctx); break;
  case AST_FOR_PAIR:
    fn(&n->as.for_pair.pair_name, ctx);
    fn(&n->as.for_pair.list_name, ctx);
    break;
  case AST_FOR_EACH:
    fn(&n->as.for_each.item_name, ctx);
    fn(&n->as.for_each.list_name, ctx);
    break;
  case AST_TRY: fn(&n->as.try_stmt.err_name, ctx); break;
  case AST_SWAP: fn(&n->as.swap_stmt.pair_name, ctx); break;
  case AST_REVERSE_STMT: fn(&n->as.reverse_stmt.target_name, ctx); break;
  case AST_SORT: fn(&n->as.sort_stmt.target_name, ctx); break;
  case AST_ARRANGE_STMT: fn(&n->as.arrange_stmt.target_name, ctx); break;
  case AST_INDEX_MUTATION: fn(&n->as.index_mutation.arr_name, ctx); break;
  case AST_ASK: fn(&n->as.ask_stmt.var_name, ctx); break;
  case AST_EXPR_VARIABLE: fn(&n->as.variable.name, ctx); break;
  case AST_EXPR_INDEX: fn(&n->as.index_expr.arr_name, ctx); break;
  case AST_EXPR_FIELD: fn(&n->as.field_expr.obj_name, ctx); break;
  case AST_EXPR_CALL: fn(&n->as.call_expr.func_name, ctx); break;
  case AST_GLOBAL:
    for (int i = 0; i < n->as.global_stmt.count; i++)
      fn(&n->as.global_stmt.names[i], ctx);
    break;
  case AST_FUNCTION: fn(&n->as.func_def.name, ctx); break;
  case AST_EXPR_LAMBDA:
    for (int i = 0; i < n->as.lambda_expr.ncap; i++)
      fn(&n->as.lambda_expr.caps[i], ctx);
    break;
  default:
    break;
  }
}

static void ns_add_name(char **name, void *ctx) {
  if (*name)
    ns_add((NameSet *)ctx, *name);
}

/* Every name used anywhere inside a node, inner functions included. */
static void mention_slot(ASTNode **slot, void *ctx) {
  if (!*slot)
    return;
  ast_each_name(*slot, ns_add_name, ctx);
  ast_each_child(*slot, mention_slot, ctx);
}

/* Names a body gives a value to itself, not inside its inner functions. */
static void assigned_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  NameSet *s = (NameSet *)ctx;
  if (!n)
    return;
  switch (n->type) {
  case AST_DECLARATION: ns_add(s, n->as.decl.name); break;
  case AST_MUTATION: ns_add(s, n->as.mutation.name); break;
  case AST_FOR_RANGE: ns_add(s, n->as.for_range.var_name); break;
  case AST_FOR_PAIR: ns_add(s, n->as.for_pair.pair_name); break;
  case AST_FOR_EACH: ns_add(s, n->as.for_each.item_name); break;
  case AST_TRY: ns_add(s, n->as.try_stmt.err_name); break;
  case AST_ASK: ns_add(s, n->as.ask_stmt.var_name); break;
  case AST_FUNCTION: ns_add(s, n->as.func_def.name); return;
  case AST_EXPR_LAMBDA: return;
  default: break;
  }
  ast_each_child(n, assigned_slot, ctx);
}

/* Names a body declares with `global`, not inside its inner functions. */
static void global_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  if (!n || n->type == AST_FUNCTION || n->type == AST_EXPR_LAMBDA)
    return;
  if (n->type == AST_GLOBAL)
    for (int i = 0; i < n->as.global_stmt.count; i++)
      ns_add((NameSet *)ctx, n->as.global_stmt.names[i]);
  ast_each_child(n, global_slot, ctx);
}

/* Forward declarations for closure cell & generator lowering */
static ASTNode *ast_new(ASTNodeType type, int line);
static ASTNode *call1(const char *fname, ASTNode *a, int line);
static ASTNode *call2(const char *fname, ASTNode *a, ASTNode *b, int line);
static ASTNode *call3(const char *fname, ASTNode *a, ASTNode *b, ASTNode *c, int line);
static ASTNode *var_node(const char *name, int line);
static ASTNode *str_node(const char *s, int line);
static ASTNode *int_node(int64_t v, int line);
static ASTNode *bool_node(bool v, int line);
static ASTNode *binary_node(EnlngTokenType op, ASTNode *l, ASTNode *r, int line);
static ASTNode *not_node(ASTNode *e, int line);
static ASTNode *decl_node(const char *name, ASTNode *init, bool frozen, int line);
static ASTNode *expr_stmt_node(ASTNode *e, int line);
static ASTNode *slc_call(ASTNode **args, int line);
static char *hidden_name(const char *what);
static bool tok_is(Token *t, const char *word);

/* ---------------------------------------------------------------------
 * Mutable Closure Upvalue Cells (EnlngCell) & Direct Self-Recursion
 * ------------------------------------------------------------------ */
typedef struct {
  NameSet *out;
  const NameSet *scope;
} CellScanCtx;

static void cell_collect_inner_mentions(ASTNode **slot, void *ctx);
static void cell_collect_mutations(ASTNode **slot, void *ctx);

static void cell_inner_fn_scan(ASTNode *fn, const NameSet *outer_scope,
                                 NameSet *captures, NameSet *mutated) {
  if (!fn || fn->type != AST_FUNCTION)
    return;
  NameSet shadow = {0};
  for (int i = 0; i < fn->as.func_def.param_count; i++)
    ns_add(&shadow, fn->as.func_def.params[i]);
  ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, global_slot, &shadow);
  for (int i = 0; i < fn->as.func_def.body_count; i++) {
    ASTNode *st = fn->as.func_def.body[i];
    if (st && st->type == AST_DECLARATION)
      ns_add(&shadow, st->as.decl.name);
    else if (st && st->type == AST_FUNCTION && st->as.func_def.name)
      ns_add(&shadow, st->as.func_def.name);
  }
  NameSet sub = {0};
  for (int i = 0; i < outer_scope->n; i++) {
    if (!ns_has(&shadow, outer_scope->v[i]))
      ns_add(&sub, outer_scope->v[i]);
  }
  if (sub.n > 0) {
    CellScanCtx mc = {captures, &sub};
    ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count,
                   cell_collect_inner_mentions, &mc);
    CellScanCtx muc = {mutated, &sub};
    ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count,
                   cell_collect_mutations, &muc);
  }
  free(shadow.v);
  free(sub.v);
}

static void cell_collect_inner_mentions_rec(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  CellScanCtx *c = (CellScanCtx *)ctx;
  if (!n)
    return;
  if (n->type == AST_EXPR_LAMBDA) {
    ASTNode *fn = n->as.lambda_expr.fn;
    if (!fn || fn->as.func_def.name)
      return;
    NameSet shadow = {0};
    for (int i = 0; i < fn->as.func_def.param_count; i++)
      ns_add(&shadow, fn->as.func_def.params[i]);
    ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, global_slot, &shadow);
    for (int i = 0; i < fn->as.func_def.body_count; i++) {
      ASTNode *st = fn->as.func_def.body[i];
      if (st && st->type == AST_DECLARATION)
        ns_add(&shadow, st->as.decl.name);
    }
    NameSet sub = {0};
    for (int i = 0; i < c->scope->n; i++)
      if (!ns_has(&shadow, c->scope->v[i]))
        ns_add(&sub, c->scope->v[i]);
    if (sub.n > 0) {
      CellScanCtx sc = {c->out, &sub};
      ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count,
                     cell_collect_inner_mentions_rec, &sc);
    }
    free(shadow.v);
    free(sub.v);
    return;
  }
  if (n->type == AST_FUNCTION) {
    NameSet dummy = {0};
    cell_inner_fn_scan(n, c->scope, c->out, &dummy);
    free(dummy.v);
    return;
  }
  NameSet names = {0};
  ast_each_name(n, ns_add_name, &names);
  for (int i = 0; i < names.n; i++) {
    if (ns_has(c->scope, names.v[i]))
      ns_add(c->out, names.v[i]);
  }
  free(names.v);
  ast_each_child(n, cell_collect_inner_mentions_rec, ctx);
}

static void cell_collect_inner_mentions(ASTNode **slot, void *ctx) {
  cell_collect_inner_mentions_rec(slot, ctx);
}

static void cell_find_captures_in_outer(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  if (!n)
    return;
  if (n->type == AST_EXPR_LAMBDA) {
    if (!n->as.lambda_expr.fn || n->as.lambda_expr.fn->as.func_def.name)
      return;
    cell_collect_inner_mentions_rec(slot, ctx);
    return;
  }
  if (n->type == AST_FUNCTION) {
    cell_collect_inner_mentions_rec(slot, ctx);
    return;
  }
  ast_each_child(n, cell_find_captures_in_outer, ctx);
}

static void cell_collect_mutations(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  CellScanCtx *c = (CellScanCtx *)ctx;
  if (!n)
    return;
  if (n->type == AST_FUNCTION) {
    NameSet dummy_cap = {0};
    cell_inner_fn_scan(n, c->scope, &dummy_cap, c->out);
    free(dummy_cap.v);
    return;
  }
  if (n->type == AST_EXPR_LAMBDA) {
    if (!n->as.lambda_expr.fn || n->as.lambda_expr.fn->as.func_def.name)
      return;
    NameSet dummy_cap = {0};
    cell_inner_fn_scan(n->as.lambda_expr.fn, c->scope, &dummy_cap, c->out);
    free(dummy_cap.v);
    return;
  }
  if (n->type == AST_MUTATION && ns_has(c->scope, n->as.mutation.name)) {
    ns_add(c->out, n->as.mutation.name);
  } else if (n->type == AST_ASK && ns_has(c->scope, n->as.ask_stmt.var_name)) {
    ns_add(c->out, n->as.ask_stmt.var_name);
  } else if (n->type == AST_SWAP && !n->as.swap_stmt.is_pair) {
    if (n->as.swap_stmt.left && n->as.swap_stmt.left->type == AST_EXPR_VARIABLE &&
        ns_has(c->scope, n->as.swap_stmt.left->as.variable.name))
      ns_add(c->out, n->as.swap_stmt.left->as.variable.name);
    if (n->as.swap_stmt.right && n->as.swap_stmt.right->type == AST_EXPR_VARIABLE &&
        ns_has(c->scope, n->as.swap_stmt.right->as.variable.name))
      ns_add(c->out, n->as.swap_stmt.right->as.variable.name);
  }
  ast_each_child(n, cell_collect_mutations, ctx);
}

static ASTNode *call1_bi(const char *fn, ASTNode *a, int line) {
  ASTNode *c = call1(fn, a, line);
  c->as.call_expr.builtin_only = true;
  return c;
}
static ASTNode *call2_bi(const char *fn, ASTNode *a, ASTNode *b, int line) {
  ASTNode *c = call2(fn, a, b, line);
  c->as.call_expr.builtin_only = true;
  return c;
}

static void cell_rewrite_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  const NameSet *boxed = (const NameSet *)ctx;
  if (!n || boxed->n == 0)
    return;

  if (n->type == AST_FUNCTION || n->type == AST_EXPR_LAMBDA) {
    ASTNode *fn = (n->type == AST_FUNCTION) ? n : n->as.lambda_expr.fn;
    if (!fn || (n->type == AST_EXPR_LAMBDA && fn->as.func_def.name))
      return;
    NameSet shadow = {0};
    for (int i = 0; i < fn->as.func_def.param_count; i++)
      ns_add(&shadow, fn->as.func_def.params[i]);
    ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, global_slot, &shadow);
    for (int i = 0; i < fn->as.func_def.body_count; i++) {
      ASTNode *st = fn->as.func_def.body[i];
      if (st && st->type == AST_DECLARATION)
        ns_add(&shadow, st->as.decl.name);
      else if (st && st->type == AST_FUNCTION && st->as.func_def.name)
        ns_add(&shadow, st->as.func_def.name);
    }
    NameSet sub = {0};
    for (int i = 0; i < boxed->n; i++)
      if (!ns_has(&shadow, boxed->v[i]))
        ns_add(&sub, boxed->v[i]);
    if (sub.n > 0)
      ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, cell_rewrite_slot, &sub);
    free(shadow.v);
    free(sub.v);
    return;
  }

  /* Leave already-lowered __cell_* raw handle arguments untouched */
  if (n->type == AST_EXPR_CALL && n->as.call_expr.builtin_only &&
      n->as.call_expr.func_name &&
      (strcmp(n->as.call_expr.func_name, "__cell_get") == 0 ||
       strcmp(n->as.call_expr.func_name, "__cell_set") == 0 ||
       strcmp(n->as.call_expr.func_name, "__cell_new") == 0)) {
    return;
  }

  /* Desugar `swap a and b` when either side is a boxed variable before unwrapping reads */
  if (n->type == AST_SWAP && !n->as.swap_stmt.is_pair) {
    ASTNode *l = n->as.swap_stmt.left;
    ASTNode *r = n->as.swap_stmt.right;
    bool l_box = l && l->type == AST_EXPR_VARIABLE && ns_has(boxed, l->as.variable.name);
    bool r_box = r && r->type == AST_EXPR_VARIABLE && ns_has(boxed, r->as.variable.name);
    if (l_box && r_box) {
      char *tmp = hidden_name("swap_tmp");
      char *ln = l->as.variable.name;
      char *rn = r->as.variable.name;
      ASTNode *w = ast_new(AST_WHEN, n->line);
      w->as.when_stmt.condition = bool_node(true, n->line);
      w->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *) * 3);
      w->as.when_stmt.then_body[0] = decl_node(tmp, call1_bi("__cell_get", var_node(ln, n->line), n->line), false, n->line);
      w->as.when_stmt.then_body[1] = expr_stmt_node(call2_bi("__cell_set", var_node(ln, n->line), call1_bi("__cell_get", var_node(rn, n->line), n->line), n->line), n->line);
      w->as.when_stmt.then_body[2] = expr_stmt_node(call2_bi("__cell_set", var_node(rn, n->line), var_node(tmp, n->line), n->line), n->line);
      w->as.when_stmt.then_count = 3;
      *slot = w;
      return;
    }
  }

  ast_each_child(n, cell_rewrite_slot, ctx);

  switch (n->type) {
  case AST_DECLARATION:
    if (ns_has(boxed, n->as.decl.name)) {
      ASTNode *init = n->as.decl.init_expr ? n->as.decl.init_expr
                                           : ast_new(AST_EXPR_LITERAL_NULL, n->line);
      n->as.decl.init_expr = call1_bi("__cell_new", init, n->line);
    }
    break;
  case AST_MUTATION:
    if (ns_has(boxed, n->as.mutation.name)) {
      char *vn = n->as.mutation.name;
      ASTNode *rhs = n->as.mutation.val_expr;
      ASTNode *nv = rhs;
      if (n->as.mutation.op == ENLNG_TOKEN_INC_BY) {
        nv = binary_node(ENLNG_TOKEN_ADD,
                         call1_bi("__cell_get", var_node(vn, n->line), n->line),
                         rhs, n->line);
      } else if (n->as.mutation.op == ENLNG_TOKEN_DEC_BY) {
        nv = binary_node(ENLNG_TOKEN_SUB,
                         call1_bi("__cell_get", var_node(vn, n->line), n->line),
                         rhs, n->line);
      }
      *slot = expr_stmt_node(call2_bi("__cell_set", var_node(vn, n->line), nv, n->line), n->line);
    }
    break;
  case AST_EXPR_VARIABLE:
    if (ns_has(boxed, n->as.variable.name)) {
      *slot = call1_bi("__cell_get", var_node(n->as.variable.name, n->line), n->line);
    }
    break;
  case AST_EXPR_INDEX:
    if (!n->as.index_expr.target && n->as.index_expr.arr_name &&
        ns_has(boxed, n->as.index_expr.arr_name)) {
      n->as.index_expr.target =
          call1_bi("__cell_get", var_node(n->as.index_expr.arr_name, n->line), n->line);
      n->as.index_expr.arr_name = NULL;
    }
    break;
  case AST_EXPR_FIELD:
    if (!n->as.field_expr.target && n->as.field_expr.obj_name &&
        ns_has(boxed, n->as.field_expr.obj_name)) {
      n->as.field_expr.target =
          call1_bi("__cell_get", var_node(n->as.field_expr.obj_name, n->line), n->line);
      n->as.field_expr.obj_name = NULL;
    }
    break;
  case AST_INDEX_MUTATION:
    if (!n->as.index_mutation.target_expr && n->as.index_mutation.arr_name &&
        ns_has(boxed, n->as.index_mutation.arr_name)) {
      n->as.index_mutation.target_expr =
          call1_bi("__cell_get", var_node(n->as.index_mutation.arr_name, n->line), n->line);
      n->as.index_mutation.arr_name = NULL;
    }
    break;
  case AST_FOR_EACH:
    if (!n->as.for_each.list_expr && n->as.for_each.list_name &&
        ns_has(boxed, n->as.for_each.list_name)) {
      n->as.for_each.list_expr =
          call1_bi("__cell_get", var_node(n->as.for_each.list_name, n->line), n->line);
      n->as.for_each.list_name = enlng_strdup("_each_coll");
    }
    break;
  case AST_EXPR_CALL:
    if (!n->as.call_expr.builtin_only && n->as.call_expr.func_name &&
        ns_has(boxed, n->as.call_expr.func_name)) {
      ASTNode *arglist = ast_new(AST_EXPR_LIST_LITERAL, n->line);
      arglist->as.list_literal.elements = n->as.call_expr.args;
      arglist->as.list_literal.count = n->as.call_expr.arg_count;
      *slot = call2_bi("__call_val",
                       call1_bi("__cell_get", var_node(n->as.call_expr.func_name, n->line), n->line),
                       arglist, n->line);
    }
    break;
  case AST_SORT:
    /* in-place mutation of boxed list reads the list value */
    break;
  default:
    break;
  }
}

static void collect_declared_names(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  NameSet *s = (NameSet *)ctx;
  if (!n || n->type == AST_FUNCTION || n->type == AST_EXPR_LAMBDA)
    return;
  if (n->type == AST_DECLARATION)
    ns_add(s, n->as.decl.name);
  ast_each_child(n, collect_declared_names, ctx);
}

static void box_cells_in_body(ASTNode ***body_ptr, int *body_count_ptr,
                                char **params, int own, bool has_defaults,
                                int min_count, const NameSet *extra_globals,
                                int line) {
  ASTNode **body = *body_ptr;
  int bc = *body_count_ptr;
  NameSet scope = {0}, globs = {0}, decls = {0};
  for (int i = 0; i < own; i++)
    ns_add(&scope, params[i]);
  if (extra_globals)
    for (int i = 0; i < extra_globals->n; i++)
      ns_add(&globs, extra_globals->v[i]);
  ast_body_slots(body, bc, global_slot, &globs);
  ast_body_slots(body, bc, assigned_slot, &scope);
  ast_body_slots(body, bc, collect_declared_names, &decls);
  /* Exclude globals */
  NameSet clean_scope = {0};
  for (int i = 0; i < scope.n; i++) {
    if (!ns_has(&globs, scope.v[i]))
      ns_add(&clean_scope, scope.v[i]);
  }
  int insert_at = 0;
  if (has_defaults) {
    int max_nd = own - min_count;
    while (insert_at < bc && insert_at < max_nd &&
           body[insert_at] && body[insert_at]->type == AST_WHEN)
      insert_at++;
  }
  NameSet captures = {0}, mutated = {0}, boxed = {0};
  CellScanCtx cctx = {&captures, &clean_scope};
  ast_body_slots(body, bc, cell_find_captures_in_outer, &cctx);
  if (captures.n > 0 && insert_at < bc) {
    CellScanCtx mctx = {&mutated, &clean_scope};
    ast_body_slots(body + insert_at, bc - insert_at, cell_collect_mutations, &mctx);
    for (int i = 0; i < captures.n; i++) {
      if (ns_has(&mutated, captures.v[i]))
        ns_add(&boxed, captures.v[i]);
    }
  }
  if (boxed.n > 0) {
    if (insert_at < bc)
      ast_body_slots(body + insert_at, bc - insert_at, cell_rewrite_slot, &boxed);
    NameSet to_wrap = {0}, to_decl_null = {0};
    for (int i = 0; i < boxed.n; i++) {
      const char *v = boxed.v[i];
      bool is_param = false;
      for (int p = 0; p < own; p++) {
        if (strcmp(params[p], v) == 0) {
          is_param = true;
          break;
        }
      }
      if (is_param)
        ns_add(&to_wrap, v);
      else if (!ns_has(&decls, v))
        ns_add(&to_decl_null, v);
    }
    if (to_wrap.n > 0 || to_decl_null.n > 0) {
      int extra = to_wrap.n + to_decl_null.n;
      ASTNode **nb = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(bc + extra));
      for (int i = 0; i < insert_at; i++)
        nb[i] = body[i];
      int k = insert_at;
      for (int i = 0; i < to_wrap.n; i++) {
        ASTNode *m = ast_new(AST_MUTATION, line);
        m->as.mutation.name = enlng_strdup(to_wrap.v[i]);
        m->as.mutation.op = ENLNG_TOKEN_ASSIGN;
        m->as.mutation.val_expr =
            call1_bi("__cell_new", var_node(to_wrap.v[i], line), line);
        nb[k++] = m;
      }
      for (int i = 0; i < to_decl_null.n; i++) {
        nb[k++] = decl_node(to_decl_null.v[i],
                            call1_bi("__cell_new", ast_new(AST_EXPR_LITERAL_NULL, line), line),
                            false, line);
      }
      for (int i = insert_at; i < bc; i++)
        nb[k++] = body[i];
      free(body);
      *body_ptr = nb;
      *body_count_ptr = bc + extra;
    }
    free(to_wrap.v);
    free(to_decl_null.v);
  }
  free(scope.v);
  free(globs.v);
  free(decls.v);
  free(clean_scope.v);
  free(captures.v);
  free(mutated.v);
  free(boxed.v);
}

static void box_cells_in_fn(ASTNode *fn) {
  if (!fn || fn->type != AST_FUNCTION || fn->as.func_def.is_ffi)
    return;
  int own = fn->as.func_def.param_count - fn->as.func_def.hidden_count;
  box_cells_in_body(&fn->as.func_def.body, &fn->as.func_def.body_count,
                    fn->as.func_def.params, own, fn->as.func_def.has_defaults,
                    fn->as.func_def.min_count, NULL, fn->line);
}

typedef struct {
  const char *self_name;
  const char *target_name;
  char **caps;
  int ncap;
  int own_argc;
  bool can_direct;
} SelfRecCtx;

static void self_rec_check_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  SelfRecCtx *c = (SelfRecCtx *)ctx;
  if (!n || !c->can_direct)
    return;
  if (n->type == AST_FUNCTION || n->type == AST_EXPR_LAMBDA) {
    /* If any deeper inner function mentions self_name, keep self closure! */
    NameSet used = {0};
    mention_slot(slot, &used);
    if (ns_has(&used, c->self_name))
      c->can_direct = false;
    free(used.v);
    return;
  }
  if (n->type == AST_EXPR_VARIABLE && n->as.variable.name &&
      strcmp(n->as.variable.name, c->self_name) == 0) {
    c->can_direct = false;
    return;
  }
  if (n->type == AST_MUTATION && n->as.mutation.name &&
      strcmp(n->as.mutation.name, c->self_name) == 0) {
    c->can_direct = false;
    return;
  }
  if (n->type == AST_DECLARATION && n->as.decl.name &&
      strcmp(n->as.decl.name, c->self_name) == 0) {
    c->can_direct = false;
    return;
  }
  if (n->type == AST_EXPR_CALL && !n->as.call_expr.builtin_only &&
      n->as.call_expr.func_name &&
      strcmp(n->as.call_expr.func_name, c->self_name) == 0 &&
      n->as.call_expr.arg_count != c->own_argc) {
    /* Mismatched call arity should preserve existing arity/default checks */
    c->can_direct = false;
    return;
  }
  ast_each_child(n, self_rec_check_slot, ctx);
}

static void self_rec_rewrite_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  SelfRecCtx *c = (SelfRecCtx *)ctx;
  if (!n || n->type == AST_FUNCTION || n->type == AST_EXPR_LAMBDA)
    return;
  ast_each_child(n, self_rec_rewrite_slot, ctx);
  if (n->type == AST_EXPR_CALL && !n->as.call_expr.builtin_only &&
      n->as.call_expr.func_name &&
      strcmp(n->as.call_expr.func_name, c->self_name) == 0) {
    n->as.call_expr.func_name = enlng_strdup(c->target_name);
    n->as.call_expr.direct_full_args = true;
    int oldc = n->as.call_expr.arg_count;
    n->as.call_expr.args = (ASTNode **)realloc(
        n->as.call_expr.args, sizeof(ASTNode *) * (size_t)(oldc + c->ncap + 1));
    for (int i = 0; i < c->ncap; i++)
      n->as.call_expr.args[oldc + i] = var_node(c->caps[i], n->line);
    n->as.call_expr.arg_count = oldc + c->ncap;
  }
}

typedef struct {
  const NameSet *top_decls;
} TopMutCtx;

static void inject_top_decl_globals(ASTNode *fn, const NameSet *top_decls) {
  if (!fn || fn->type != AST_FUNCTION)
    return;
  NameSet shadow = {0};
  for (int i = 0; i < fn->as.func_def.param_count; i++)
    ns_add(&shadow, fn->as.func_def.params[i]);
  ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, global_slot, &shadow);
  for (int i = 0; i < fn->as.func_def.body_count; i++) {
    ASTNode *st = fn->as.func_def.body[i];
    if (st && st->type == AST_DECLARATION)
      ns_add(&shadow, st->as.decl.name);
    else if (st && st->type == AST_FUNCTION && st->as.func_def.name)
      ns_add(&shadow, st->as.func_def.name);
  }
  NameSet scope = {0}, mutated = {0}, need_gl = {0};
  for (int i = 0; i < top_decls->n; i++)
    if (!ns_has(&shadow, top_decls->v[i]))
      ns_add(&scope, top_decls->v[i]);
  if (scope.n > 0) {
    CellScanCtx mctx = {&mutated, &scope};
    ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count,
                   cell_collect_mutations, &mctx);
    for (int i = 0; i < mutated.n; i++)
      ns_add(&need_gl, mutated.v[i]);
  }
  if (need_gl.n > 0) {
    ASTNode *gl = ast_new(AST_GLOBAL, fn->line);
    gl->as.global_stmt.count = need_gl.n;
    gl->as.global_stmt.names = (char **)malloc(sizeof(char *) * (size_t)need_gl.n);
    for (int i = 0; i < need_gl.n; i++)
      gl->as.global_stmt.names[i] = enlng_strdup(need_gl.v[i]);
    int bc = fn->as.func_def.body_count;
    ASTNode **nb = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(bc + 1));
    nb[0] = gl;
    for (int i = 0; i < bc; i++)
      nb[i + 1] = fn->as.func_def.body[i];
    free(fn->as.func_def.body);
    fn->as.func_def.body = nb;
    fn->as.func_def.body_count = bc + 1;
  }
  free(shadow.v);
  free(scope.v);
  free(mutated.v);
  free(need_gl.v);
}

/* Recursively propagate top-level `global` declarations to lambdas nested in top-level statements */
static void top_lambda_globals_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  const NameSet *top_decls = (const NameSet *)ctx;
  if (!n)
    return;
  if (n->type == AST_EXPR_LAMBDA) {
    inject_top_decl_globals(n->as.lambda_expr.fn, top_decls);
    ast_body_slots(n->as.lambda_expr.fn->as.func_def.body,
                   n->as.lambda_expr.fn->as.func_def.body_count,
                   top_lambda_globals_slot, ctx);
    return;
  }
  if (n->type == AST_FUNCTION) {
    inject_top_decl_globals(n, top_decls);
    ast_body_slots(n->as.func_def.body, n->as.func_def.body_count,
                   top_lambda_globals_slot, ctx);
    return;
  }
  ast_each_child(n, top_lambda_globals_slot, ctx);
}

/* ---------------------------------------------------------------------
 * Inner functions and `function with x: ...`
 *
 * Each one becomes a function at the top of the program with a hidden name.
 * The outer names it uses become extra inputs at the end, and the place
 * where it was written makes a function value that keeps their values at
 * that moment. `function inner with x:` inside a function also sets the
 * name inner to that value, and inner can call itself.
 * ------------------------------------------------------------------ */
typedef struct {
  const char *owner;
  NameSet *visible; /* outer names an inner function may keep */
} LiftCtx;

static ASTNode **g_lifted = NULL;
static int g_nlifted = 0, g_lift_counter = 0;

static void lift_slot(ASTNode **slot, void *ctx);

static void lift_body(ASTNode **body, int count, const char *owner, NameSet *visible) {
  LiftCtx c = {owner, visible};
  ast_body_slots(body, count, lift_slot, &c);
}

static void lift_one(ASTNode *lam, const char *self, LiftCtx *c) {
  ASTNode *fn = lam->as.lambda_expr.fn;
  NameSet own = {0}, used = {0}, globals = {0};
  for (int i = 0; i < fn->as.func_def.param_count; i++)
    ns_add(&own, fn->as.func_def.params[i]);
  if (self)
    ns_add(&own, self);
  ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, mention_slot, &used);
  ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, global_slot, &globals);

  char **caps = (char **)malloc(sizeof(char *) * (used.n + 1));
  int ncap = 0;
  for (int i = 0; i < used.n; i++)
    if (!ns_has(&own, used.v[i]) && !ns_has(&globals, used.v[i]) &&
        ns_has(c->visible, used.v[i]))
      caps[ncap++] = used.v[i];

  char hidden[300];
  snprintf(hidden, sizeof(hidden), "%s__%s_%d", c->owner, self ? self : "fn",
           ++g_lift_counter);
  fn->as.func_def.name = enlng_strdup(hidden);
  fn->as.func_def.shown = enlng_strdup(self ? self : "unnamed");
  int pc = fn->as.func_def.param_count;
  fn->as.func_def.params =
      (char **)realloc(fn->as.func_def.params, sizeof(char *) * (pc + ncap + 1));
  for (int i = 0; i < ncap; i++)
    fn->as.func_def.params[pc + i] = caps[i];
  fn->as.func_def.param_count = pc + ncap;
  fn->as.func_def.hidden_count = ncap;
  lam->as.lambda_expr.caps = caps;
  lam->as.lambda_expr.ncap = ncap;

  bool did_direct_self = false;
  if (self) {
    SelfRecCtx sctx = {self, fn->as.func_def.name, caps, ncap, pc, true};
    if (!fn->as.func_def.has_defaults && fn->as.func_def.vararg_idx < 0 &&
        fn->as.func_def.kwarg_idx < 0) {
      ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count,
                     self_rec_check_slot, &sctx);
      if (sctx.can_direct) {
        ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count,
                       self_rec_rewrite_slot, &sctx);
        did_direct_self = true;
      }
    }
  }

  box_cells_in_fn(fn);

  if (self && !did_direct_self) { /* inner = the function itself, so it can call itself */
    ASTNode *again = ast_new(AST_EXPR_LAMBDA, lam->line);
    again->as.lambda_expr.fn = fn;
    again->as.lambda_expr.caps = caps;
    again->as.lambda_expr.ncap = ncap;
    ASTNode *set = ast_new(AST_MUTATION, lam->line);
    set->as.mutation.name = (char *)self;
    set->as.mutation.op = ENLNG_TOKEN_ASSIGN;
    set->as.mutation.val_expr = again;
    int bc = fn->as.func_def.body_count;
    ASTNode **nb = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(bc + 1));
    nb[0] = set;
    for (int i = 0; i < bc; i++)
      nb[i + 1] = fn->as.func_def.body[i];
    fn->as.func_def.body = nb;
    fn->as.func_def.body_count = bc + 1;
  }

  NameSet inner = {0};
  for (int i = 0; i < fn->as.func_def.param_count; i++)
    ns_add(&inner, fn->as.func_def.params[i]);
  ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, assigned_slot, &inner);
  lift_body(fn->as.func_def.body, fn->as.func_def.body_count, fn->as.func_def.name, &inner);

  g_lifted = (ASTNode **)realloc(g_lifted, sizeof(ASTNode *) * (g_nlifted + 1));
  g_lifted[g_nlifted++] = fn;
  free(own.v);
  free(used.v);
  free(globals.v);
  free(inner.v);
}

static void lift_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  LiftCtx *c = (LiftCtx *)ctx;
  if (!n)
    return;
  if (n->type == AST_FUNCTION) { /* an inner function: inner = its value */
    char *self = n->as.func_def.name;
    n->as.func_def.name = NULL;
    ASTNode *lam = ast_new(AST_EXPR_LAMBDA, n->line);
    lam->as.lambda_expr.fn = n;
    ASTNode *set = ast_new(AST_MUTATION, n->line);
    set->as.mutation.name = self;
    set->as.mutation.op = ENLNG_TOKEN_ASSIGN;
    set->as.mutation.val_expr = lam;
    *slot = set;
    lift_one(lam, self, c);
    return;
  }
  if (n->type == AST_EXPR_LAMBDA) {
    if (!n->as.lambda_expr.fn->as.func_def.name) /* not moved yet */
      lift_one(n, NULL, c);
    return;
  }
  ast_each_child(n, lift_slot, ctx);
}

static void lift_program(ASTNode *prog) {
  int count = prog->as.program.count;
  g_nlifted = 0;
  /* At the top of the program, names made with remember are seen by every
   * function anyway; the others (loop names and the like) are kept. */
  NameSet top = {0}, decls = {0};
  for (int i = 0; i < count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (!s || s->type == AST_FUNCTION)
      continue;
    if (s->type == AST_DECLARATION)
      ns_add(&decls, s->as.decl.name);
    assigned_slot(&prog->as.program.statements[i], &top);
  }
  NameSet main_vis = {0};
  for (int i = 0; i < top.n; i++)
    if (!ns_has(&decls, top.v[i]))
      ns_add(&main_vis, top.v[i]);

  /* Propagate `global <top_decl>` for lambdas created at top level */
  for (int i = 0; i < count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (!s || s->type == AST_FUNCTION)
      continue;
    top_lambda_globals_slot(&prog->as.program.statements[i], &decls);
  }

  for (int i = 0; i < count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (!s)
      continue;
    if (s->type == AST_FUNCTION) {
      box_cells_in_fn(s);
      NameSet vis = {0}, glob = {0}, all = {0};
      for (int k = 0; k < s->as.func_def.param_count; k++)
        ns_add(&all, s->as.func_def.params[k]);
      ast_body_slots(s->as.func_def.body, s->as.func_def.body_count, assigned_slot, &all);
      ast_body_slots(s->as.func_def.body, s->as.func_def.body_count, global_slot, &glob);
      for (int k = 0; k < all.n; k++)
        if (!ns_has(&glob, all.v[k]))
          ns_add(&vis, all.v[k]);
      lift_body(s->as.func_def.body, s->as.func_def.body_count, s->as.func_def.name, &vis);
    } else if (s->type == AST_TRY) {
      box_cells_in_body(&s->as.try_stmt.body, &s->as.try_stmt.body_count,
                        NULL, 0, false, 0, &decls, s->line);
      if (s->as.try_stmt.handler_count > 0)
        box_cells_in_body(&s->as.try_stmt.handler, &s->as.try_stmt.handler_count,
                          NULL, 0, false, 0, &decls, s->line);
      LiftCtx c = {"main", &main_vis};
      lift_slot(&prog->as.program.statements[i], &c);
    } else {
      LiftCtx c = {"main", &main_vis};
      lift_slot(&prog->as.program.statements[i], &c);
    }
  }
  for (int i = 0; i < g_nlifted; i++) {
    if (prog->as.program.count >= prog->as.program.capacity) {
      prog->as.program.capacity = prog->as.program.capacity * 2 + 1;
      prog->as.program.statements = (ASTNode **)realloc(
          prog->as.program.statements, sizeof(ASTNode *) * prog->as.program.capacity);
    }
    prog->as.program.statements[prog->as.program.count++] = g_lifted[i];
  }
  g_nlifted = 0;
}
/* ---------------------------------------------------------------------
 *  OOP: class / method / new / call / tell / ask
 *  A class is rewritten while parsing into ordinary functions and map
 *  expressions, so the interpreter and the native build need no changes.
 * --------------------------------------------------------------------- */
typedef struct {
  char *name;
  int parents[8];
  int nparents;
  char **fields;
  ASTNode **defaults;
  int nfields;
  char **methods;
  int *margc;
  int nmethods;
  int mro[32];
  int nmro;
  char **contracts;
  int ncontracts;
  char **type_params;
  int type_param_count;
} OopClass;

typedef struct {
  char *name;
  char **methods;
  int *margc;
  char ***mparam_types;
  char **mret_types;
  int nmethods;
  char **type_params;
  int type_param_count;
  int line;
} OopContract;

typedef struct {
  char *name;
  int argc;
  int line;
} OopDisp;

static OopClass *g_cls = NULL;
static int g_ncls = 0, g_capcls = 0;
static OopContract *g_contracts = NULL;
static int g_ncontracts = 0, g_capcontracts = 0;
static OopDisp *g_disp = NULL;
static int g_ndisp = 0, g_capdisp = 0;
static char **g_isnames = NULL;
static int *g_isline = NULL;
static int g_nis = 0, g_capis = 0;
static ASTNode **g_extra = NULL;
static int g_nextra = 0, g_capextra = 0;
static int g_parse_depth = 0;
static int g_block_depth = 0; /* how many blocks deep the parser is */
static ASTNode **g_gen = NULL;
static int g_ngen = 0, g_capgen = 0;

static void oop_reset(void) {
  g_block_depth = 0;
  g_ncls = 0;
  g_ncontracts = 0;
  g_ndisp = 0;
  g_nis = 0;
  g_nextra = 0;
  g_ngen = 0;
}

static int oop_find_contract(const char *name) {
  for (int i = 0; i < g_ncontracts; i++)
    if (strcmp(g_contracts[i].name, name) == 0)
      return i;
  return -1;
}

static int oop_find_class(const char *name) {
  for (int i = 0; i < g_ncls; i++)
    if (strcmp(g_cls[i].name, name) == 0)
      return i;
  return -1;
}

static bool oop_has_contract(int ci, const char *cname) {
  if (ci < 0 || ci >= g_ncls || !cname)
    return false;
  for (int m = 0; m < g_cls[ci].nmro; m++) {
    int mc = g_cls[ci].mro[m];
    for (int k = 0; k < g_cls[mc].ncontracts; k++)
      if (strcmp(g_cls[mc].contracts[k], cname) == 0)
        return true;
  }
  return false;
}

static bool oop_is_ident(Token *t, const char *word) {
  return t->type == ENLNG_TOKEN_IDENTIFIER && t->text &&
         strcmp(t->text, word) == 0;
}

static bool oop_build_mro(int self_idx) {
  OopClass *c = &g_cls[self_idx];
  int seq[9][40], len[9], ns = 0;
  for (int i = 0; i < c->nparents; i++) {
    OopClass *pc = &g_cls[c->parents[i]];
    memcpy(seq[ns], pc->mro, sizeof(int) * pc->nmro);
    len[ns++] = pc->nmro;
  }
  if (c->nparents > 0) {
    memcpy(seq[ns], c->parents, sizeof(int) * c->nparents);
    len[ns++] = c->nparents;
  }
  int n = 0;
  c->mro[n++] = self_idx;
  for (;;) {
    bool any = false;
    int cand = -1;
    for (int s = 0; s < ns && cand < 0; s++) {
      if (len[s] == 0)
        continue;
      any = true;
      int h = seq[s][0];
      bool bad = false;
      for (int t = 0; t < ns && !bad; t++)
        for (int k = 1; k < len[t]; k++)
          if (seq[t][k] == h) {
            bad = true;
            break;
          }
      if (!bad)
        cand = h;
    }
    if (!any)
      break;
    if (cand < 0 || n >= 32)
      return false;
    c->mro[n++] = cand;
    for (int s = 0; s < ns; s++)
      if (len[s] > 0 && seq[s][0] == cand) {
        memmove(seq[s], seq[s] + 1, sizeof(int) * (len[s] - 1));
        len[s]--;
      }
  }
  c->nmro = n;
  return true;
}

static bool oop_find_method(int ci, const char *m, int *argc, int *owner) {
  OopClass *c = &g_cls[ci];
  for (int k = 0; k < c->nmro; k++) {
    OopClass *o = &g_cls[c->mro[k]];
    for (int j = 0; j < o->nmethods; j++)
      if (strcmp(o->methods[j], m) == 0) {
        *argc = o->margc[j];
        *owner = c->mro[k];
        return true;
      }
  }
  return false;
}

static void oop_queue_extra(ASTNode *n) {
  if (g_nextra >= g_capextra) {
    g_capextra = g_capextra ? g_capextra * 2 : 16;
    g_extra = (ASTNode **)realloc(g_extra, sizeof(ASTNode *) * g_capextra);
  }
  g_extra[g_nextra++] = n;
}

static ASTNode *oop_string_node(const char *s, int line) {
  ASTNode *n = ast_new(AST_EXPR_LITERAL_STRING, line);
  n->as.literal.string_val = enlng_strdup(s);
  return n;
}

static ASTNode *oop_call_node(const char *fname, ASTNode **args, int argc,
                              int line) {
  ASTNode *n = ast_new(AST_EXPR_CALL, line);
  n->as.call_expr.func_name = enlng_strdup(fname);
  n->as.call_expr.args = args;
  n->as.call_expr.arg_count = argc;
  return n;
}

/* ---------------------------------------------------------------------
 * Small builders for the sentences that are written in terms of others
 * ------------------------------------------------------------------ */
static ASTNode *call1(const char *fname, ASTNode *a, int line) {
  ASTNode **args = (ASTNode **)malloc(sizeof(ASTNode *));
  args[0] = a;
  return oop_call_node(fname, args, 1, line);
}

static ASTNode *call2(const char *fname, ASTNode *a, ASTNode *b, int line) {
  ASTNode **args = (ASTNode **)malloc(sizeof(ASTNode *) * 2);
  args[0] = a;
  args[1] = b;
  return oop_call_node(fname, args, 2, line);
}

static ASTNode *call3(const char *fname, ASTNode *a, ASTNode *b, ASTNode *c,
                      int line) {
  ASTNode **args = (ASTNode **)malloc(sizeof(ASTNode *) * 3);
  args[0] = a;
  args[1] = b;
  args[2] = c;
  return oop_call_node(fname, args, 3, line);
}

static ASTNode *var_node(const char *name, int line) {
  ASTNode *n = ast_new(AST_EXPR_VARIABLE, line);
  n->as.variable.name = enlng_strdup(name);
  return n;
}

static ASTNode *str_node(const char *s, int line) {
  ASTNode *n = ast_new(AST_EXPR_LITERAL_STRING, line);
  n->as.literal.string_val = enlng_strdup(s);
  return n;
}

static ASTNode *int_node(int64_t v, int line) {
  ASTNode *n = ast_new(AST_EXPR_LITERAL_INT, line);
  n->as.literal.int_val = v;
  return n;
}

static ASTNode *bool_node(bool v, int line) {
  ASTNode *n = ast_new(AST_EXPR_LITERAL_BOOL, line);
  n->as.literal.bool_val = v;
  return n;
}

static ASTNode *binary_node(EnlngTokenType op, ASTNode *l, ASTNode *r, int line) {
  ASTNode *n = ast_new(AST_EXPR_BINARY, line);
  n->as.binary_expr.op = op;
  n->as.binary_expr.left = l;
  n->as.binary_expr.right = r;
  return n;
}

static ASTNode *not_node(ASTNode *e, int line) {
  ASTNode *n = ast_new(AST_EXPR_UNARY, line);
  n->as.unary_expr.op = ENLNG_TOKEN_NOT;
  n->as.unary_expr.operand = e;
  return n;
}

static ASTNode *decl_node(const char *name, ASTNode *init, bool frozen, int line) {
  ASTNode *n = ast_new(AST_DECLARATION, line);
  n->as.decl.name = enlng_strdup(name);
  n->as.decl.init_expr = init;
  n->as.decl.is_frozen = frozen;
  return n;
}

static ASTNode *expr_stmt_node(ASTNode *e, int line) {
  ASTNode *n = ast_new(AST_EXPR_STMT, line);
  n->as.expr_stmt.expr = e;
  return n;
}

/* function with param: body -- for list building */
static ASTNode *lambda1(const char *param, ASTNode *body, int line) {
  ASTNode *fn = ast_new(AST_FUNCTION, line);
  ASTNode *give = ast_new(AST_GIVE, line);
  give->as.give_stmt.expr = body;
  fn->as.func_def.body = (ASTNode **)malloc(sizeof(ASTNode *));
  fn->as.func_def.body[0] = give;
  fn->as.func_def.body_count = 1;
  fn->as.func_def.params = (char **)malloc(sizeof(char *));
  fn->as.func_def.params[0] = enlng_strdup(param);
  fn->as.func_def.param_count = 1;
  ASTNode *lam = ast_new(AST_EXPR_LAMBDA, line);
  lam->as.lambda_expr.fn = fn;
  return lam;
}

/* A hidden name for a value a sentence needs to keep for a moment. */
static int g_hidden_n = 0;
static char *hidden_name(const char *what) {
  char buf[64];
  snprintf(buf, sizeof(buf), "%s__%d", what, ++g_hidden_n);
  return enlng_strdup(buf);
}

static bool tok_is(Token *t, const char *word) {
  return t && t->type == ENLNG_TOKEN_IDENTIFIER && t->text && strcmp(t->text, word) == 0;
}

static ASTNode *parse_expression(Parser *p);

/* The call behind x[a:b] and slc(x, a, b). It always reaches the built-in,
 * even when a program defines a function named @slc. */
static ASTNode *slc_call(ASTNode **args, int line) {
  ASTNode *n = oop_call_node("slc", args, 3, line);
  n->as.call_expr.builtin_only = true;
  return n;
}

/* After '[' has been read: either an index, x[i], or a slice, x[a:b],
 * x[a:] or x[:b]. A slice becomes a call to the slc built-in, with null
 * for a bound that was left out. */
static ASTNode *parse_index_or_slice(Parser *p, ASTNode *target,
                                     const char *arr_name, int line) {
  ASTNode *start = NULL;
  if (!check(p, ENLNG_TOKEN_COLON))
    start = parse_expression(p);
  if (match(p, ENLNG_TOKEN_COLON)) {
    ASTNode *end = NULL;
    if (!check(p, ENLNG_TOKEN_RBRACKET))
      end = parse_expression(p);
    if (!match(p, ENLNG_TOKEN_RBRACKET))
      set_error(p, "Expected ']' after a slice such as items[1:3]", line);
    if (!target) {
      target = ast_new(AST_EXPR_VARIABLE, line);
      target->as.variable.name = enlng_strdup(arr_name);
    }
    ASTNode **args = (ASTNode **)malloc(sizeof(ASTNode *) * 3);
    args[0] = target;
    args[1] = start ? start : ast_new(AST_EXPR_LITERAL_NULL, line);
    args[2] = end ? end : ast_new(AST_EXPR_LITERAL_NULL, line);
    return slc_call(args, line);
  }
  if (!match(p, ENLNG_TOKEN_RBRACKET))
    set_error(p, "Expected ']' after array index", line);
  ASTNode *n = ast_new(AST_EXPR_INDEX, line);
  n->as.index_expr.target = target;
  n->as.index_expr.arr_name = arr_name ? enlng_strdup(arr_name) : NULL;
  n->as.index_expr.index_expr = start;
  return n;
}

static void oop_note_dispatch(const char *m, int argc, int line) {
  for (int i = 0; i < g_ndisp; i++)
    if (g_disp[i].argc == argc && strcmp(g_disp[i].name, m) == 0)
      return;
  if (g_ndisp >= g_capdisp) {
    g_capdisp = g_capdisp ? g_capdisp * 2 : 16;
    g_disp = (OopDisp *)realloc(g_disp, sizeof(OopDisp) * g_capdisp);
  }
  g_disp[g_ndisp].name = enlng_strdup(m);
  g_disp[g_ndisp].argc = argc;
  g_disp[g_ndisp].line = line;
  g_ndisp++;
}

static void oop_note_is(const char *cls, int line) {
  for (int i = 0; i < g_nis; i++)
    if (strcmp(g_isnames[i], cls) == 0)
      return;
  if (g_nis >= g_capis) {
    g_capis = g_capis ? g_capis * 2 : 8;
    g_isnames = (char **)realloc(g_isnames, sizeof(char *) * g_capis);
    g_isline = (int *)realloc(g_isline, sizeof(int) * g_capis);
  }
  g_isnames[g_nis] = enlng_strdup(cls);
  g_isline[g_nis] = line;
  g_nis++;
}

static ASTNode *parse_additive(Parser *p);
static ASTNode *parse_primary_internal(Parser *p, bool allow_with);
static void parse_block(Parser *p, ASTNode ***out_stmts, int *out_count);
static ASTNode *parse_expression(Parser *p);
static ASTNode *parse_expression(Parser *p);
static ASTNode *parse_additive(Parser *p);
static ASTNode *parse_unary(Parser *p);
static const char *kind_check_of(ASTNode *st, ASTNode *fn, int *param);

/* Desugar an async function/action/define/lambda into an outer function that
 * preserves parameter defaults and leading `check that` guards, and returns
 * `spawn_task(inner_zero_arg_lambda)`. */
static void async_desugar_fn(ASTNode *fn, int line) {
  int nd = fn->as.func_def.has_defaults
               ? fn->as.func_def.param_count - fn->as.func_def.min_count
               : 0;
  int split = nd;
  while (split < fn->as.func_def.body_count) {
    int dummy_at = -1;
    if (!kind_check_of(fn->as.func_def.body[split], fn, &dummy_at))
      break;
    split++;
  }

  int inner_count = fn->as.func_def.body_count - split;
  ASTNode **inner_body = NULL;
  if (inner_count > 0) {
    inner_body = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)inner_count);
    for (int i = 0; i < inner_count; i++)
      inner_body[i] = fn->as.func_def.body[split + i];
  }

  ASTNode *inner_fn = ast_new(AST_FUNCTION, line);
  inner_fn->as.func_def.params = (char **)malloc(sizeof(char *));
  inner_fn->as.func_def.param_count = 0;
  inner_fn->as.func_def.body = inner_body;
  inner_fn->as.func_def.body_count = inner_count;

  ASTNode *lam = ast_new(AST_EXPR_LAMBDA, line);
  lam->as.lambda_expr.fn = inner_fn;

  ASTNode *spawn_call = call1("spawn_task", lam, line);
  spawn_call->as.call_expr.builtin_only = true;

  ASTNode *give = ast_new(AST_GIVE, line);
  give->as.give_stmt.expr = spawn_call;

  ASTNode **outer_body =
      (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(split + 1));
  for (int i = 0; i < split; i++)
    outer_body[i] = fn->as.func_def.body[i];
  outer_body[split] = give;
  free(fn->as.func_def.body);
  fn->as.func_def.body = outer_body;
  fn->as.func_def.body_count = split + 1;
}

static ASTNode *ast_new(ASTNodeType type, int line) {
  ASTNode *node = (ASTNode *)calloc(1, sizeof(ASTNode));
  node->type = type;
  node->line = line;
  if (type == AST_FUNCTION) {
    node->as.func_def.vararg_idx = -1;
    node->as.func_def.kwarg_idx = -1;
  }
  return node;
}

/* Expression parsing with Precedence */
/* Type annotations and generic parameter lists (M2) */
static bool skip_type_expr_tokens(Parser *p, int idx, int *next_idx) {
  Token *t0 = peek(p, idx);
  if (t0->type == ENLNG_TOKEN_LT) {
    int inner = 0;
    if (!skip_type_expr_tokens(p, idx + 1, &inner))
      return false;
    if (peek(p, inner)->type != ENLNG_TOKEN_GT)
      return false;
    *next_idx = inner + 1;
    return true;
  }
  int cur = idx;
  if (tok_is(t0, "unsigned") && tok_is(peek(p, idx + 1), "whole") &&
      tok_is(peek(p, idx + 2), "number")) {
    cur += 3;
  } else if ((tok_is(t0, "whole") && tok_is(peek(p, idx + 1), "number")) ||
             (tok_is(t0, "small") && tok_is(peek(p, idx + 1), "number")) ||
             (tok_is(t0, "small") && tok_is(peek(p, idx + 1), "float"))) {
    cur += 2;
  } else if (t0->type == ENLNG_TOKEN_FUNCTION || t0->type == ENLNG_TOKEN_NULL ||
             t0->type == ENLNG_TOKEN_IDENTIFIER) {
    cur += 1;
  } else {
    return false;
  }
  if (peek(p, cur)->type == ENLNG_TOKEN_LT) {
    cur++;
    for (;;) {
      int sub_next = cur;
      if (!skip_type_expr_tokens(p, cur, &sub_next))
        return false;
      cur = sub_next;
      if (peek(p, cur)->type == ENLNG_TOKEN_COMMA) {
        cur++;
        continue;
      }
      if (peek(p, cur)->type == ENLNG_TOKEN_GT) {
        cur++;
        break;
      }
      return false;
    }
  }
  *next_idx = cur;
  return true;
}

static bool is_with_param_type_colon(Parser *p) {
  if (!check(p, ENLNG_TOKEN_COLON))
    return false;
  Token *t1 = peek(p, 1);
  if (t1->type == ENLNG_TOKEN_NEWLINE || t1->type == ENLNG_TOKEN_INDENT ||
      t1->type == ENLNG_TOKEN_DEDENT || t1->type == ENLNG_TOKEN_EOF)
    return false;
  int after = 1;
  if (!skip_type_expr_tokens(p, 1, &after))
    return false;
  Token *ta = peek(p, after);
  if (ta->type == ENLNG_TOKEN_COMMA || ta->type == ENLNG_TOKEN_AS ||
      ta->type == ENLNG_TOKEN_ASSIGN || ta->type == ENLNG_TOKEN_COLON ||
      ta->type == ENLNG_TOKEN_FROM || tok_is(ta, "gives") ||
      tok_is(ta, "giving") ||
      (ta->type == ENLNG_TOKEN_SUB && peek(p, after + 1)->type == ENLNG_TOKEN_GT))
    return true;
  return false;
}

static char *parse_type_expr(Parser *p, int line) {
  if (match(p, ENLNG_TOKEN_LT)) {
    char *inner = parse_type_expr(p, line);
    if (!match(p, ENLNG_TOKEN_GT))
      set_error(p, "Expected '>' after generic type expression", line);
    return inner;
  }
  const char *base = NULL;
  char *allocated_base = NULL;
  Token *t0 = peek(p, 0);
  if (tok_is(t0, "unsigned") && tok_is(peek(p, 1), "whole") &&
      tok_is(peek(p, 2), "number")) {
    advance(p); advance(p); advance(p);
    base = "unsigned whole number";
  } else if (tok_is(t0, "whole") && tok_is(peek(p, 1), "number")) {
    advance(p); advance(p);
    base = "whole number";
  } else if (tok_is(t0, "small") && tok_is(peek(p, 1), "number")) {
    advance(p); advance(p);
    base = "small number";
  } else if (tok_is(t0, "small") && tok_is(peek(p, 1), "float")) {
    advance(p); advance(p);
    base = "small float";
  } else if (match(p, ENLNG_TOKEN_FUNCTION)) {
    base = "function";
  } else if (match(p, ENLNG_TOKEN_NULL)) {
    base = "null";
  } else if (match(p, ENLNG_TOKEN_IDENTIFIER)) {
    allocated_base = enlng_strdup(t0->text);
    base = allocated_base;
  } else {
    set_error(p, "Expected a type name", line);
    return enlng_strdup("any");
  }

  if (!match(p, ENLNG_TOKEN_LT)) {
    return allocated_base ? allocated_base : enlng_strdup(base);
  }
  size_t cap = strlen(base) + 64, len = strlen(base);
  char *out = (char *)malloc(cap);
  strcpy(out, base);
  if (allocated_base) free(allocated_base);
  out[len++] = '<';
  out[len] = '\0';
  bool first = true;
  do {
    if (!first) {
      if (len + 2 >= cap) { cap *= 2; out = (char *)realloc(out, cap); }
      out[len++] = ',';
      out[len] = '\0';
    }
    first = false;
    char *sub = parse_type_expr(p, line);
    size_t sl = strlen(sub);
    while (len + sl + 4 >= cap) { cap *= 2; out = (char *)realloc(out, cap); }
    memcpy(out + len, sub, sl);
    len += sl;
    out[len] = '\0';
    free(sub);
  } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
  if (!match(p, ENLNG_TOKEN_GT))
    set_error(p, "Expected '>' after generic type arguments", line);
  out[len++] = '>';
  out[len] = '\0';
  return out;
}

static void parse_type_param_list(Parser *p, char ***out_tp, int *out_cnt, int line) {
  *out_tp = NULL;
  *out_cnt = 0;
  if (!match(p, ENLNG_TOKEN_LT))
    return;
  int cap = 4, cnt = 0;
  char **tps = (char **)malloc(sizeof(char *) * (size_t)cap);
  do {
    Token *tp = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      name_error(p, "Expected generic type parameter name inside '<...>'", line);
      break;
    }
    if (cnt >= cap) {
      cap *= 2;
      tps = (char **)realloc(tps, sizeof(char *) * (size_t)cap);
    }
    tps[cnt++] = enlng_strdup(tp->text);
  } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
  if (!match(p, ENLNG_TOKEN_GT))
    set_error(p, "Expected '>' after generic type parameter list", line);
  *out_tp = tps;
  *out_cnt = cnt;
}

static char *parse_optional_ret_type(Parser *p, int line) {
  if (peek(p, 0)->type == ENLNG_TOKEN_SUB && peek(p, 1)->type == ENLNG_TOKEN_GT) {
    advance(p);
    advance(p);
    return parse_type_expr(p, line);
  }
  if (tok_is(peek(p, 0), "gives") || tok_is(peek(p, 0), "giving")) {
    advance(p);
    return parse_type_expr(p, line);
  }
  return NULL;
}

/* The inputs of a function: "with a, b as 5" or "(a, b = 5)". An input may
 * have a default, which is used when the call leaves it out (or gives null).
 * Inputs with a default come last. */
typedef struct {
  char **names;
  ASTNode **defaults;
  char **types;
  int count;
  bool has_defaults;
  int min_count;
  int vararg_idx;
  int kwarg_idx;
} ParamList;

static void free_param_list(ParamList *pl) {
  for (int i = 0; i < pl->count; i++) {
    free(pl->names[i]);
    if (pl->types)
      free(pl->types[i]);
  }
  free(pl->names);
  free(pl->defaults);
  free(pl->types);
}

static bool match_ellipsis(Parser *p) {
  if (peek(p, 0)->type == ENLNG_TOKEN_DOT &&
      peek(p, 1)->type == ENLNG_TOKEN_DOT &&
      peek(p, 2)->type == ENLNG_TOKEN_DOT) {
    advance(p);
    advance(p);
    advance(p);
    return true;
  }
  return false;
}

static void parse_param_list(Parser *p, ParamList *pl, bool paren, int line) {
  int cap = 4;
  pl->names = (char **)malloc(sizeof(char *) * cap);
  pl->defaults = (ASTNode **)calloc((size_t)cap, sizeof(ASTNode *));
  pl->types = (char **)calloc((size_t)cap, sizeof(char *));
  pl->count = 0;
  pl->has_defaults = false;
  pl->min_count = 0;
  pl->vararg_idx = -1;
  pl->kwarg_idx = -1;
  if (paren && check(p, ENLNG_TOKEN_RPAREN))
    return;
  do {
    bool is_va = false, is_kw = false;
    if (match_ellipsis(p)) {
      is_va = true;
    } else if (peek(p, 0)->type == ENLNG_TOKEN_MUL && peek(p, 1)->type == ENLNG_TOKEN_MUL) {
      advance(p);
      advance(p);
      is_kw = true;
    } else if (match(p, ENLNG_TOKEN_MUL)) {
      is_va = true;
    }
    Token *pt = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      name_error(p, paren ? "Expected a name for an input of the function"
                          : "Expected a parameter name after 'with'",
                 line);
      return;
    }
    if (!is_va && !is_kw && match_ellipsis(p)) {
      is_kw = true;
    }
    if (pl->kwarg_idx >= 0) {
      set_error(p, "Keyword-options parameter (**opts / opts...) must be the last parameter.", line);
      return;
    }
    if (is_va && pl->vararg_idx >= 0) {
      set_error(p, "A function can have at most one variadic (...items / *items) parameter.", line);
      return;
    }
    if (!is_va && !is_kw && pl->vararg_idx >= 0) {
      set_error(p, "Normal parameters cannot appear after a variadic (...items) parameter.", line);
      return;
    }
    if (pl->count >= cap) {
      cap *= 2;
      pl->names = (char **)realloc(pl->names, sizeof(char *) * cap);
      pl->defaults = (ASTNode **)realloc(pl->defaults, sizeof(ASTNode *) * cap);
      pl->types = (char **)realloc(pl->types, sizeof(char *) * cap);
    }
    pl->names[pl->count] = enlng_strdup(pt->text);
    pl->defaults[pl->count] = NULL;
    pl->types[pl->count] = NULL;
    if (paren && match(p, ENLNG_TOKEN_COLON)) {
      pl->types[pl->count] = parse_type_expr(p, line);
    } else if (!paren && is_with_param_type_colon(p) && match(p, ENLNG_TOKEN_COLON)) {
      pl->types[pl->count] = parse_type_expr(p, line);
    }
    if (is_va) {
      pl->vararg_idx = pl->count;
    } else if (is_kw) {
      pl->kwarg_idx = pl->count;
    } else if (!paren && check(p, ENLNG_TOKEN_AS) && peek(p, 1)->type == ENLNG_TOKEN_LT) {
      advance(p); /* as */
      pl->types[pl->count] = parse_type_expr(p, line);
      if (match(p, ENLNG_TOKEN_AS) || match(p, ENLNG_TOKEN_ASSIGN)) {
        pl->defaults[pl->count] = parse_expression(p);
        pl->has_defaults = true;
      } else if (pl->has_defaults) {
        set_error(p, "Inputs with a default value must come last. Move this one "
                     "before the inputs that have a default.", line);
        return;
      } else {
        pl->min_count = pl->count + 1;
      }
    } else if (match(p, ENLNG_TOKEN_AS) || match(p, ENLNG_TOKEN_ASSIGN)) {
      pl->defaults[pl->count] = parse_expression(p);
      pl->has_defaults = true;
    } else if (pl->has_defaults) {
      set_error(p, "Inputs with a default value must come last. Move this one "
                   "before the inputs that have a default.", line);
      return;
    } else {
      pl->min_count = pl->count + 1;
    }
    pl->count++;
  } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
}

/* Gives the function the inputs, and at the top of its body puts
 * "when name is null: name = default" for each input with a default. */
static void apply_params(ASTNode *fn, ParamList *pl) {
  fn->as.func_def.params = pl->names;
  fn->as.func_def.param_types = pl->types;
  fn->as.func_def.param_count = pl->count;
  fn->as.func_def.has_defaults = pl->has_defaults;
  fn->as.func_def.min_count = pl->min_count;
  fn->as.func_def.vararg_idx = (pl->count > 0 && pl->vararg_idx >= 0) ? pl->vararg_idx : -1;
  fn->as.func_def.kwarg_idx = (pl->count > 0 && pl->kwarg_idx >= 0) ? pl->kwarg_idx : -1;
  if (!pl->has_defaults)
    return;
  int nd = 0;
  for (int i = 0; i < pl->count; i++)
    if (pl->defaults[i])
      nd++;
  if (nd == 0)
    return;
  int bc = fn->as.func_def.body_count;
  ASTNode **nb = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(bc + nd));
  int k = 0;
  for (int i = 0; i < pl->count; i++) {
    if (!pl->defaults[i])
      continue;
    int line = pl->defaults[i]->line;
    ASTNode *var = ast_new(AST_EXPR_VARIABLE, line);
    var->as.variable.name = enlng_strdup(pl->names[i]);
    ASTNode *cond = ast_new(AST_EXPR_BINARY, line);
    cond->as.binary_expr.op = ENLNG_TOKEN_EQ;
    cond->as.binary_expr.left = var;
    cond->as.binary_expr.right = ast_new(AST_EXPR_LITERAL_NULL, line);
    ASTNode *set = ast_new(AST_MUTATION, line);
    set->as.mutation.name = enlng_strdup(pl->names[i]);
    set->as.mutation.op = ENLNG_TOKEN_ASSIGN;
    set->as.mutation.val_expr = pl->defaults[i];
    ASTNode *w = ast_new(AST_WHEN, line);
    w->as.when_stmt.condition = cond;
    w->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *));
    w->as.when_stmt.then_body[0] = set;
    w->as.when_stmt.then_count = 1;
    nb[k++] = w;
  }
  for (int i = 0; i < bc; i++)
    nb[nd + i] = fn->as.func_def.body[i];
  fn->as.func_def.body = nb;
  fn->as.func_def.body_count = bc + nd;
}

static ASTNode *parse_atom(Parser *p, bool allow_with);
static ASTNode *parse_or_expr(Parser *p);
static ASTNode *parse_list_source(Parser *p, const char *var, int line);
static ASTNode *parse_primary_internal(Parser *p, bool allow_with);
static inline ASTNode *parse_primary(Parser *p) {
  return parse_primary_internal(p, true);
}

/* One input of a call. `width as 3` (or `width = 3` in brackets) gives the
 * input by name; names[i] is set then. */
static ASTNode *parse_call_arg(Parser *p, char ***names, int i, int cap,
                               bool paren) {
  if (peek(p, 0)->type == ENLNG_TOKEN_IDENTIFIER &&
      (peek(p, 1)->type == ENLNG_TOKEN_AS ||
       (paren && peek(p, 1)->type == ENLNG_TOKEN_ASSIGN))) {
    if (!*names)
      *names = (char **)calloc((size_t)cap, sizeof(char *));
    (*names)[i] = enlng_strdup(advance(p)->text);
    advance(p);
  }
  return paren ? parse_expression(p) : parse_additive(p);
}

static ASTNode *parse_atom(Parser *p, bool allow_with) {
  Token *t = peek(p, 0);

  /* every n in numbers where n > 10 */
  if (tok_is(t, "every") && peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER &&
      peek(p, 2)->type == ENLNG_TOKEN_IN) {
    advance(p);
    const char *var = advance(p)->text;
    return call1("_keep_all", parse_list_source(p, var, t->line), t->line);
  }
  /* read bytes from "photo.png" */
  if (tok_is(t, "read") && tok_is(peek(p, 1), "bytes") &&
      peek(p, 2)->type == ENLNG_TOKEN_FROM) {
    advance(p);
    advance(p);
    advance(p);
    return call1("read_bytes", parse_additive(p), t->line);
  }
  /* listen on port 8080 */
  if (tok_is(t, "listen") && peek(p, 1)->type == ENLNG_TOKEN_ON &&
      tok_is(peek(p, 2), "port")) {
    advance(p);
    advance(p);
    advance(p);
    return call1("net_listen", parse_additive(p), t->line);
  }
  /* accept from the server / receive from the client */
  if ((tok_is(t, "accept") || tok_is(t, "receive")) &&
      peek(p, 1)->type == ENLNG_TOKEN_FROM) {
    advance(p);
    advance(p);
    return call1(t->text[0] == 'a' ? "net_accept" : "net_receive",
                 parse_additive(p), t->line);
  }
  /* connect to "example.com" at port 80 */
  if (tok_is(t, "connect") && peek(p, 1)->type == ENLNG_TOKEN_TO) {
    advance(p);
    advance(p);
    ASTNode *host;
    Token *h = peek(p, 0);
    if (h->type == ENLNG_TOKEN_STRING_LITERAL) {
      advance(p);
      host = str_node(h->text, h->line);
    } else if (h->type == ENLNG_TOKEN_IDENTIFIER) {
      advance(p);
      host = var_node(h->text, h->line);
    } else {
      host = parse_unary(p);
    }
    if (!match(p, ENLNG_TOKEN_AT) || !tok_is(peek(p, 0), "port")) {
      set_error(p, "Expected 'at port' and a number, as in: connect to \"example.com\" at port 80",
                t->line);
      return ast_new(AST_EXPR_LITERAL_NULL, t->line);
    }
    advance(p);
    return call2("net_connect", host, parse_additive(p), t->line);
  }

  if (oop_starts_call(p))
    return parse_oop_call(p);
  if (oop_starts_new(p))
    return parse_oop_new(p);

  /* [async] function with x, y: x plus y -- a function made where it is used.
   * With nothing after the colon, the steps follow on indented lines. */
  if (match(p, ENLNG_TOKEN_FUNCTION) ||
      (tok_is(t, "async") && !t->from_at &&
       peek(p, 1)->type == ENLNG_TOKEN_FUNCTION)) {
    bool is_async = false;
    if (t->type != ENLNG_TOKEN_FUNCTION) {
      is_async = true;
      advance(p); /* async */
      advance(p); /* function / define / action */
    }
    ParamList pl = {.vararg_idx = -1, .kwarg_idx = -1};
    bool paren = false;
    if (match(p, ENLNG_TOKEN_WITH) || (paren = match(p, ENLNG_TOKEN_LPAREN))) {
      parse_param_list(p, &pl, paren, t->line);
      if (paren && !match(p, ENLNG_TOKEN_RPAREN))
        set_error(p, "Expected ')' after the inputs of the function", t->line);
    }
    ASTNode *fn = ast_new(AST_FUNCTION, t->line);
    char *lam_ret = parse_optional_ret_type(p, t->line);
    fn->as.func_def.ret_type = lam_ret;
    if (check(p, ENLNG_TOKEN_COLON) && peek(p, 1)->type == ENLNG_TOKEN_NEWLINE) {
      parse_block(p, &fn->as.func_def.body, &fn->as.func_def.body_count);
    } else {
      if (!match(p, ENLNG_TOKEN_COLON)) {
        free_param_list(&pl);
        set_error(p,
                  "Expected ':' and then what the function gives, as in: "
                  "function with x: x times 2",
                  t->line);
        return ast_new(AST_EXPR_LITERAL_NULL, t->line);
      }
      ASTNode *give = ast_new(AST_GIVE, t->line);
      give->as.give_stmt.expr = parse_expression(p);
      fn->as.func_def.body = (ASTNode **)malloc(sizeof(ASTNode *));
      fn->as.func_def.body[0] = give;
      fn->as.func_def.body_count = 1;
    }
    apply_params(fn, &pl);
    if (is_async && !p->has_error)
      async_desugar_fn(fn, t->line);
    ASTNode *lam = ast_new(AST_EXPR_LAMBDA, t->line);
    lam->as.lambda_expr.fn = fn;
    return lam;
  }

  /* slc(items, a) or slc(items, a, b): the same as items[a:] and items[a:b] */
  if (match(p, ENLNG_TOKEN_SLC)) {
    if (!match(p, ENLNG_TOKEN_LPAREN)) {
      set_error(p, "'slc' is a word of the language and cannot be used as a "
                   "name. Use it as slc(items, 1, 3) to take a part of a "
                   "list or text", t->line);
      return ast_new(AST_EXPR_LITERAL_NULL, t->line);
    }
    ASTNode **args = (ASTNode **)malloc(sizeof(ASTNode *) * 3);
    int argc = 0;
    if (!check(p, ENLNG_TOKEN_RPAREN)) {
      do {
        ASTNode *a = parse_expression(p);
        if (argc < 3)
          args[argc] = a;
        argc++;
      } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
    }
    if (!match(p, ENLNG_TOKEN_RPAREN))
      set_error(p, "Expected ')' after the inputs of slc", t->line);
    if (argc < 2 || argc > 3)
      set_error(p, "slc needs 2 or 3 inputs: slc(items, start) or "
                   "slc(items, start, end)", t->line);
    if (argc == 2)
      args[argc++] = ast_new(AST_EXPR_LITERAL_NULL, t->line);
    return slc_call(args, t->line);
  }

  /* Int Literal */
  if (match(p, ENLNG_TOKEN_INT_LITERAL)) {
    ASTNode *n = ast_new(AST_EXPR_LITERAL_INT, t->line);
    n->as.literal.int_val = t->int_val;
    /* 9223372036854775807 is the largest whole number */
    if (t->text && strcmp(t->text, "radix") == 0) {
      set_error(p, "This hex or binary number is too big for a whole number (the "
                   "largest is 9223372036854775807).", t->line);
      return n;
    }
    /* too big for 64 bits: kept exact as a big number */
    if (t->text && (strlen(t->text) > 19 ||
                    (strlen(t->text) == 19 &&
                     strcmp(t->text, "9223372036854775807") > 0))) {
      ASTNode *c = call1("to_number", str_node(t->text, t->line), t->line);
      c->as.call_expr.builtin_only = true;
      return c;
    }
    return n;
  }

  /* Float Literal */
  if (match(p, ENLNG_TOKEN_FLOAT_LITERAL)) {
    ASTNode *n = ast_new(AST_EXPR_LITERAL_FLOAT, t->line);
    n->as.literal.float_val = t->float_val;
    return n;
  }

  /* String Literal */
  if (match(p, ENLNG_TOKEN_STRING_LITERAL)) {
    char *str = enlng_strdup(t->text);
    if (match(p, ENLNG_TOKEN_OF)) {
      ASTNode *tgt = parse_primary_internal(p, allow_with);
      ASTNode *n = ast_new(AST_EXPR_FIELD, t->line);
      n->as.field_expr.target = tgt;
      n->as.field_expr.obj_name =
          (tgt && tgt->type == AST_EXPR_VARIABLE)
              ? enlng_strdup(tgt->as.variable.name)
              : NULL;
      n->as.field_expr.field_name = str;
      return n;
    }
    ASTNode *n = ast_new(AST_EXPR_LITERAL_STRING, t->line);
    n->as.literal.string_val = str;
    return n;
  }

  /* Bool Literal */
  if (match(p, ENLNG_TOKEN_BOOL_LITERAL)) {
    ASTNode *n = ast_new(AST_EXPR_LITERAL_BOOL, t->line);
    n->as.literal.bool_val = (t->int_val != 0);
    return n;
  }

  /* Null Literal */
  if (match(p, ENLNG_TOKEN_NULL)) {
    return ast_new(AST_EXPR_LITERAL_NULL, t->line);
  }

  /* Parentheses: (expr) */
  if (match(p, ENLNG_TOKEN_LPAREN)) {
    ASTNode *n = parse_expression(p);
    if (!match(p, ENLNG_TOKEN_RPAREN)) {
      set_error(p, "Expected ')' after parenthesized expression", t->line);
    }
    return n;
  }

  /* List Literal: [1, 2, 3] */
  if (match(p, ENLNG_TOKEN_LBRACKET)) {
    ASTNode *n = ast_new(AST_EXPR_LIST_LITERAL, t->line);
    int cap = 8;
    int count = 0;
    ASTNode **elems = (ASTNode **)malloc(sizeof(ASTNode *) * cap);

    skip_ignorable(p);
    if (!check(p, ENLNG_TOKEN_RBRACKET)) {
      do {
        skip_ignorable(p);
        if (check(p, ENLNG_TOKEN_RBRACKET))
          break;
        if (count >= cap) {
          cap *= 2;
          elems = (ASTNode **)realloc(elems, sizeof(ASTNode *) * cap);
        }
        elems[count++] = parse_expression(p);
        skip_ignorable(p);
      } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
    }

    skip_ignorable(p);
    if (!match(p, ENLNG_TOKEN_RBRACKET)) {
      set_error(p, "Expected ']' at end of list literal", t->line);
    }
    n->as.list_literal.elements = elems;
    n->as.list_literal.count = count;
    return n;
  }

  /* Map Literal: {"key": val, key2: val2} */
  if (match(p, ENLNG_TOKEN_LBRACE)) {
    ASTNode *n = ast_new(AST_EXPR_MAP_LITERAL, t->line);
    int cap = 8;
    int count = 0;
    char **keys = (char **)malloc(sizeof(char *) * cap);
    ASTNode **values = (ASTNode **)malloc(sizeof(ASTNode *) * cap);

    skip_ignorable(p);
    if (!check(p, ENLNG_TOKEN_RBRACE)) {
      do {
        skip_ignorable(p);
        if (check(p, ENLNG_TOKEN_RBRACE))
          break;
        Token *kt = peek(p, 0);
        char *k = NULL;
        if (match(p, ENLNG_TOKEN_STRING_LITERAL) ||
            match(p, ENLNG_TOKEN_IDENTIFIER)) {
          k = enlng_strdup(kt->text);
        } else {
          set_error(p, "Expected string or identifier as map key", kt->line);
          break;
        }

        skip_ignorable(p);
        if (!match(p, ENLNG_TOKEN_COLON)) {
          set_error(p, "Expected ':' after map key", kt->line);
          free(k);
          break;
        }
        skip_ignorable(p);

        ASTNode *val = parse_expression(p);
        if (count >= cap) {
          cap *= 2;
          keys = (char **)realloc(keys, sizeof(char *) * cap);
          values = (ASTNode **)realloc(values, sizeof(ASTNode *) * cap);
        }
        keys[count] = k;
        values[count] = val;
        count++;
        skip_ignorable(p);
      } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
    }

    skip_ignorable(p);
    if (!match(p, ENLNG_TOKEN_RBRACE)) {
      set_error(p, "Expected '}' at end of map literal", t->line);
    }
    n->as.map_literal.keys = keys;
    n->as.map_literal.values = values;
    n->as.map_literal.count = count;
    return n;
  }

  /* Count of */
  if (match(p, ENLNG_TOKEN_COUNT_OF)) {
    ASTNode *tgt = parse_primary(p);
    if (match(p, ENLNG_TOKEN_IN)) {
      ASTNode *cont = parse_primary(p);
      ASTNode *n = ast_new(AST_EXPR_COUNT_IN, t->line);
      n->as.count_in_expr.target = tgt;
      n->as.count_in_expr.container = cont;
      return n;
    }
    ASTNode *n = ast_new(AST_EXPR_COUNT_OF, t->line);
    n->as.single_target_expr.target = tgt;
    return n;
  }

  /* Reverse (expression): reverse word */
  if (match(p, ENLNG_TOKEN_REVERSE)) {
    ASTNode *n = ast_new(AST_EXPR_REVERSE, t->line);
    n->as.single_target_expr.target = parse_primary(p);
    return n;
  }

  /* Identifiers, Indexing, and Calls */
  if (match(p, ENLNG_TOKEN_IDENTIFIER) || match(p, ENLNG_TOKEN_PAIR)) {
    char *name = enlng_strdup(t->text);

    /* m.helper: a function or name of the file used as m */
    if (check(p, ENLNG_TOKEN_DOT) && peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER) {
      char mangled[300];
      if (mod_resolve(p, name, peek(p, 1)->text, mangled, sizeof(mangled), t->line)) {
        advance(p);
        advance(p);
        free(name);
        name = enlng_strdup(mangled);
      }
    }

    /* Natural count target in container: count "a" in word */
    if (strcmp(name, "count") == 0 && has_token_on_line(p, ENLNG_TOKEN_IN) &&
        !is_operator_or_closing(peek(p, 0)->type) && !check(p, ENLNG_TOKEN_LPAREN) &&
        !check(p, ENLNG_TOKEN_DOT) && !check(p, ENLNG_TOKEN_LBRACKET) &&
        !check(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary(p);
      if (match(p, ENLNG_TOKEN_IN)) {
        ASTNode *cont = parse_primary(p);
        ASTNode *n = ast_new(AST_EXPR_COUNT_IN, t->line);
        n->as.count_in_expr.target = tgt;
        n->as.count_in_expr.container = cont;
        return n;
      }
      set_error(p, "Expected 'in' after count target expression", t->line);
      return NULL;
    }

    /* split target by/with/on sep */
    if (strcmp(name, "split") == 0 &&
        (has_token_on_line(p, ENLNG_TOKEN_BY) || has_token_on_line(p, ENLNG_TOKEN_WITH) ||
         has_token_on_line(p, ENLNG_TOKEN_ON)) &&
        !is_operator_or_closing(peek(p, 0)->type) && !check(p, ENLNG_TOKEN_LPAREN) &&
        !check(p, ENLNG_TOKEN_DOT) && !check(p, ENLNG_TOKEN_LBRACKET) &&
        !check(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary_internal(p, false);
      if (match(p, ENLNG_TOKEN_BY) || match(p, ENLNG_TOKEN_WITH) || match(p, ENLNG_TOKEN_ON)) {
        ASTNode *sep = parse_primary(p);
        ASTNode *n = ast_new(AST_EXPR_SPLIT, t->line);
        n->as.count_in_expr.target = tgt;
        n->as.count_in_expr.container = sep;
        return n;
      }
      set_error(p, "Expected 'by', 'with', or 'on' after split target", t->line);
      return NULL;
    }

    /* join list with sep */
    if (strcmp(name, "join") == 0 &&
        (has_token_on_line(p, ENLNG_TOKEN_WITH) || has_token_on_line(p, ENLNG_TOKEN_BY)) &&
        !is_operator_or_closing(peek(p, 0)->type) && !check(p, ENLNG_TOKEN_LPAREN) &&
        !check(p, ENLNG_TOKEN_DOT) && !check(p, ENLNG_TOKEN_LBRACKET) &&
        !check(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *lst = parse_primary_internal(p, false);
      if (match(p, ENLNG_TOKEN_WITH) || match(p, ENLNG_TOKEN_BY)) {
        ASTNode *sep = parse_primary(p);
        ASTNode *n = ast_new(AST_EXPR_JOIN, t->line);
        n->as.count_in_expr.target = lst;
        n->as.count_in_expr.container = sep;
        return n;
      }
      set_error(p, "Expected 'with' or 'by' after join target", t->line);
      return NULL;
    }

    /* replace target with repl in container */
    if (strcmp(name, "replace") == 0 &&
        has_token_on_line(p, ENLNG_TOKEN_WITH) && has_token_on_line(p, ENLNG_TOKEN_IN) &&
        !is_operator_or_closing(peek(p, 0)->type) && !check(p, ENLNG_TOKEN_LPAREN) &&
        !check(p, ENLNG_TOKEN_DOT) && !check(p, ENLNG_TOKEN_LBRACKET) &&
        !check(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary_internal(p, false);
      if (match(p, ENLNG_TOKEN_WITH)) {
        ASTNode *repl = parse_primary_internal(p, false);
        if (match(p, ENLNG_TOKEN_IN)) {
          ASTNode *cont = parse_primary(p);
          ASTNode *n = ast_new(AST_EXPR_REPLACE, t->line);
          n->as.replace_expr.target = tgt;
          n->as.replace_expr.replacement = repl;
          n->as.replace_expr.container = cont;
          return n;
        }
        set_error(p, "Expected 'in' after replace replacement expression", t->line);
        return NULL;
      }
      set_error(p, "Expected 'with' after replace target expression", t->line);
      return NULL;
    }

    /* find target in container */
    if (strcmp(name, "find") == 0 && has_token_on_line(p, ENLNG_TOKEN_IN) &&
        !is_operator_or_closing(peek(p, 0)->type) && !check(p, ENLNG_TOKEN_LPAREN) &&
        !check(p, ENLNG_TOKEN_DOT) && !check(p, ENLNG_TOKEN_LBRACKET) &&
        !check(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary(p);
      if (match(p, ENLNG_TOKEN_IN)) {
        ASTNode *cont = parse_primary(p);
        ASTNode *n = ast_new(AST_EXPR_FIND, t->line);
        n->as.count_in_expr.target = tgt;
        n->as.count_in_expr.container = cont;
        return n;
      }
      set_error(p, "Expected 'in' after find target expression", t->line);
      return NULL;
    }

    /* trim target */
    if (strcmp(name, "trim") == 0 &&
        !is_operator_or_closing(peek(p, 0)->type) && !check(p, ENLNG_TOKEN_LPAREN) &&
        !check(p, ENLNG_TOKEN_DOT) && !check(p, ENLNG_TOKEN_LBRACKET) &&
        !check(p, ENLNG_TOKEN_OF)) {
      free(name);
      if (check(p, ENLNG_TOKEN_IDENTIFIER) && strcmp(peek(p, 0)->text, "spaces") == 0) {
        advance(p);
        match(p, ENLNG_TOKEN_FROM);
      }
      ASTNode *tgt = parse_primary(p);
      ASTNode *n = ast_new(AST_EXPR_TRIM, t->line);
      n->as.single_target_expr.target = tgt;
      return n;
    }

    /* uppercase of / lowercase of */
    if (strcmp(name, "uppercase") == 0 && match(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary(p);
      ASTNode *n = ast_new(AST_EXPR_TO_UPPER, t->line);
      n->as.single_target_expr.target = tgt;
      return n;
    }
    if (strcmp(name, "lowercase") == 0 && match(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary(p);
      ASTNode *n = ast_new(AST_EXPR_TO_LOWER, t->line);
      n->as.single_target_expr.target = tgt;
      return n;
    }

    /* sum of / average of / highest of / lowest of */
    if (strcmp(name, "sum") == 0 && match(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary(p);
      ASTNode *n = ast_new(AST_EXPR_SUM, t->line);
      n->as.single_target_expr.target = tgt;
      return n;
    }
    if ((strcmp(name, "average") == 0 || strcmp(name, "avg") == 0) && match(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary(p);
      ASTNode *n = ast_new(AST_EXPR_AVG, t->line);
      n->as.single_target_expr.target = tgt;
      return n;
    }
    if ((strcmp(name, "highest") == 0 || strcmp(name, "max") == 0) && match(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary(p);
      ASTNode *n = ast_new(AST_EXPR_MAX, t->line);
      n->as.single_target_expr.target = tgt;
      return n;
    }
    if ((strcmp(name, "lowest") == 0 || strcmp(name, "min") == 0) && match(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary(p);
      ASTNode *n = ast_new(AST_EXPR_MIN, t->line);
      n->as.single_target_expr.target = tgt;
      return n;
    }
    if (strcmp(name, "first") == 0 && match(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary(p);
      ASTNode *idx_expr = ast_new(AST_EXPR_LITERAL_STRING, t->line);
      idx_expr->as.literal.string_val = enlng_strdup("at_first");
      ASTNode *n = ast_new(AST_EXPR_INDEX, t->line);
      n->as.index_expr.target = tgt;
      n->as.index_expr.arr_name = (tgt && tgt->type == AST_EXPR_VARIABLE) ? enlng_strdup(tgt->as.variable.name) : NULL;
      n->as.index_expr.index_expr = idx_expr;
      return n;
    }
    if (strcmp(name, "last") == 0 && match(p, ENLNG_TOKEN_OF)) {
      free(name);
      ASTNode *tgt = parse_primary(p);
      ASTNode *idx_expr = ast_new(AST_EXPR_LITERAL_STRING, t->line);
      idx_expr->as.literal.string_val = enlng_strdup("at_last");
      ASTNode *n = ast_new(AST_EXPR_INDEX, t->line);
      n->as.index_expr.target = tgt;
      n->as.index_expr.arr_name = (tgt && tgt->type == AST_EXPR_VARIABLE) ? enlng_strdup(tgt->as.variable.name) : NULL;
      n->as.index_expr.index_expr = idx_expr;
      return n;
    }

    /* Special position keywords: at_first and at_last evaluate to string literals */
    if ((strcmp(name, "at_first") == 0 || strcmp(name, "at_last") == 0) &&
        !check(p, ENLNG_TOKEN_LPAREN) && !check(p, ENLNG_TOKEN_DOT) &&
        !check(p, ENLNG_TOKEN_LBRACKET) && !check(p, ENLNG_TOKEN_OF)) {
      ASTNode *n = ast_new(AST_EXPR_LITERAL_STRING, t->line);
      n->as.literal.string_val = name;
      return n;
    }

    /* Field access via 'of': field of object (e.g. resource of request, left of pair, name of user) */
    if (match(p, ENLNG_TOKEN_OF)) {
      if (p->c_depth >= ENLNG_MAX_PARSE_C_DEPTH ||
          p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
        free(name);
        set_error(p, "Expression is nested too deeply", t->line);
        return ast_new(AST_EXPR_LITERAL_NULL, t->line);
      }
      p->c_depth++;
      p->ast_depth++;
      ASTNode *tgt = parse_primary_internal(p, allow_with);
      p->ast_depth--;
      p->c_depth--;
      ASTNode *n = ast_new(AST_EXPR_FIELD, t->line);
      n->as.field_expr.target = tgt;
      n->as.field_expr.obj_name =
          (tgt && tgt->type == AST_EXPR_VARIABLE)
              ? enlng_strdup(tgt->as.variable.name)
              : NULL;
      n->as.field_expr.field_name = name;
      return n;
    }

    /* Field access: pair.left / pair.right */
    if (match(p, ENLNG_TOKEN_DOT)) {
      Token *field_tok = peek(p, 0);
      if (match(p, ENLNG_TOKEN_IDENTIFIER)) {
        ASTNode *n = ast_new(AST_EXPR_FIELD, t->line);
        n->as.field_expr.obj_name = name;
        n->as.field_expr.field_name = enlng_strdup(field_tok->text);
        return n;
      }
    }

    /* Array index: arr[i] */
    if (match(p, ENLNG_TOKEN_LBRACKET))
      return parse_index_or_slice(p, NULL, name, t->line);

    /* Direct s at_last or s at_first */
    if (check(p, ENLNG_TOKEN_IDENTIFIER) &&
        (strcmp(peek(p, 0)->text, "at_last") == 0 || strcmp(peek(p, 0)->text, "at_first") == 0)) {
      Token *ptok = advance(p);
      ASTNode *idx_expr = ast_new(AST_EXPR_LITERAL_STRING, t->line);
      idx_expr->as.literal.string_val = enlng_strdup(ptok->text);
      ASTNode *n = ast_new(AST_EXPR_INDEX, t->line);
      n->as.index_expr.arr_name = name;
      n->as.index_expr.index_expr = idx_expr;
      return n;
    }

    /* Array / Map index with English 'at': coll at index */
    if (match(p, ENLNG_TOKEN_AT)) {
      ASTNode *idx_expr = parse_unary(p);
      ASTNode *n = ast_new(AST_EXPR_INDEX, t->line);
      n->as.index_expr.arr_name = name;
      n->as.index_expr.index_expr = idx_expr;
      return n;
    }

    /* Function Call with English 'with': func with a, b */
    if (allow_with && match(p, ENLNG_TOKEN_WITH)) {
      ASTNode *n = ast_new(AST_EXPR_CALL, t->line);
      n->as.call_expr.func_name = name;
      int cap = 4;
      int count = 0;
      ASTNode **args = (ASTNode **)malloc(sizeof(ASTNode *) * cap);
      char **names = NULL;

      do {
        if (count >= cap) {
          cap *= 2;
          args = (ASTNode **)realloc(args, sizeof(ASTNode *) * cap);
          if (names)
            names = (char **)realloc(names, sizeof(char *) * cap);
        }
        if (names)
          names[count] = NULL;
        args[count] = parse_call_arg(p, &names, count, cap, false);
        count++;
      } while (!p->has_error &&
               (match(p, ENLNG_TOKEN_COMMA) ||
                (check(p, ENLNG_TOKEN_AND) && peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER &&
                 peek(p, 2)->type == ENLNG_TOKEN_AS && match(p, ENLNG_TOKEN_AND))));

      n->as.call_expr.args = args;
      n->as.call_expr.arg_count = count;
      n->as.call_expr.arg_names = names;
      return n;
    }

    /* Function Call: func(a, b) */
    if (match(p, ENLNG_TOKEN_LPAREN)) {
      ASTNode *n = ast_new(AST_EXPR_CALL, t->line);
      n->as.call_expr.func_name = name;
      int cap = 4;
      int count = 0;
      ASTNode **args = (ASTNode **)malloc(sizeof(ASTNode *) * cap);

      char **names = NULL;
      if (!check(p, ENLNG_TOKEN_RPAREN)) {
        do {
          if (count >= cap) {
            cap *= 2;
            args = (ASTNode **)realloc(args, sizeof(ASTNode *) * cap);
            if (names)
              names = (char **)realloc(names, sizeof(char *) * cap);
          }
          if (names)
            names[count] = NULL;
          args[count] = parse_call_arg(p, &names, count, cap, true);
          count++;
        } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
      }

      if (!match(p, ENLNG_TOKEN_RPAREN)) {
        set_error(p, "Expected ')' after function arguments", t->line);
      }
      n->as.call_expr.args = args;
      n->as.call_expr.arg_count = count;
      n->as.call_expr.arg_names = names;
      return n;
    }

    /* Simple Variable */
    ASTNode *n = ast_new(AST_EXPR_VARIABLE, t->line);
    n->as.variable.name = name;
    return n;
  }

  set_error(p, "Unexpected token in expression", t->line);
  advance(p);
  return ast_new(AST_EXPR_LITERAL_INT, t->line);
}

static ASTNode *parse_primary_internal(Parser *p, bool allow_with) {
  if (p->has_error)
    return ast_new(AST_EXPR_LITERAL_NULL, peek(p, 0)->line);
  ASTNode *node = parse_atom(p, allow_with);
  if (!node || p->has_error)
    return node;

  int chain_added = 0;
  /* Universal Postfix Chaining: node[index], node.field, node at index, node at_first/at_last, node(args) */
  while (!p->has_error) {
    bool is_postfix_call = false;
    if (check(p, ENLNG_TOKEN_LPAREN) &&
        (node->type == AST_EXPR_INDEX || node->type == AST_EXPR_FIELD ||
         node->type == AST_EXPR_CALL || node->type == AST_EXPR_LAMBDA) &&
        p->cursor > 0) {
      Token *prev_tok = &p->tokens[p->cursor - 1];
      Token *lp_tok = peek(p, 0);
      int prev_len = prev_tok->text ? (int)strlen(prev_tok->text) : 1;
      if (lp_tok->line == prev_tok->line && lp_tok->col == prev_tok->col + prev_len)
        is_postfix_call = true;
    }
    if (check(p, ENLNG_TOKEN_LBRACKET) || check(p, ENLNG_TOKEN_DOT) ||
        check(p, ENLNG_TOKEN_AT) || is_postfix_call ||
        (check(p, ENLNG_TOKEN_IDENTIFIER) &&
         (strcmp(peek(p, 0)->text, "at_last") == 0 ||
          strcmp(peek(p, 0)->text, "at_first") == 0))) {
      if (p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
        set_error(p, "Expression has too many chained operations", node->line);
        break;
      }
      p->ast_depth++;
      chain_added++;
    }
    if (is_postfix_call && match(p, ENLNG_TOKEN_LPAREN)) {
      int cap = 4;
      int count = 0;
      ASTNode **args = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)cap);
      if (!check(p, ENLNG_TOKEN_RPAREN)) {
        do {
          if (count >= cap) {
            cap *= 2;
            args = (ASTNode **)realloc(args, sizeof(ASTNode *) * (size_t)cap);
          }
          args[count++] = parse_expression(p);
        } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
      }
      if (!match(p, ENLNG_TOKEN_RPAREN)) {
        set_error(p, "Expected ')' after call arguments", node->line);
        free(args);
        break;
      }
      ASTNode *arglist = ast_new(AST_EXPR_LIST_LITERAL, node->line);
      arglist->as.list_literal.elements = args;
      arglist->as.list_literal.count = count;
      node = call2_bi("__call_val", node, arglist, node->line);
    } else if (match(p, ENLNG_TOKEN_LBRACKET)) {
      node = parse_index_or_slice(
          p, node,
          node->type == AST_EXPR_VARIABLE ? node->as.variable.name : NULL,
          node->line);
    } else if (match(p, ENLNG_TOKEN_DOT)) {
      Token *field_tok = peek(p, 0);
      if (match(p, ENLNG_TOKEN_IDENTIFIER)) {
        ASTNode *f_node = ast_new(AST_EXPR_FIELD, node->line);
        f_node->as.field_expr.target = node;
        f_node->as.field_expr.obj_name =
            (node->type == AST_EXPR_VARIABLE)
                ? enlng_strdup(node->as.variable.name)
                : NULL;
        f_node->as.field_expr.field_name = enlng_strdup(field_tok->text);
        node = f_node;
      } else {
        set_error(p, "Expected field name after '.'", node->line);
        break;
      }
    } else if (check(p, ENLNG_TOKEN_IDENTIFIER) &&
               (strcmp(peek(p, 0)->text, "at_last") == 0 ||
                strcmp(peek(p, 0)->text, "at_first") == 0)) {
      Token *ptok = advance(p);
      ASTNode *idx_expr = ast_new(AST_EXPR_LITERAL_STRING, node->line);
      idx_expr->as.literal.string_val = enlng_strdup(ptok->text);
      ASTNode *idx_node = ast_new(AST_EXPR_INDEX, node->line);
      idx_node->as.index_expr.target = node;
      idx_node->as.index_expr.arr_name =
          (node->type == AST_EXPR_VARIABLE)
              ? enlng_strdup(node->as.variable.name)
              : NULL;
      idx_node->as.index_expr.index_expr = idx_expr;
      node = idx_node;
    } else if (match(p, ENLNG_TOKEN_AT)) {
      ASTNode *idx_expr = parse_unary(p);
      ASTNode *idx_node = ast_new(AST_EXPR_INDEX, node->line);
      idx_node->as.index_expr.target = node;
      idx_node->as.index_expr.arr_name =
          (node->type == AST_EXPR_VARIABLE)
              ? enlng_strdup(node->as.variable.name)
              : NULL;
      idx_node->as.index_expr.index_expr = idx_expr;
      node = idx_node;
    } else {
      break;
    }
  }

  p->ast_depth -= chain_added;
  return node;
}

static bool is_await_operand_start(Token *await_tok, Token *next) {
  if (!next || await_tok->from_at)
    return false;
  EnlngTokenType tt = next->type;
  if (is_operator_or_closing(tt))
    return false;
  if (tt == ENLNG_TOKEN_INDENT || tt == ENLNG_TOKEN_DEDENT ||
      tt == ENLNG_TOKEN_AS || tt == ENLNG_TOKEN_TO || tt == ENLNG_TOKEN_FROM ||
      tt == ENLNG_TOKEN_BY || tt == ENLNG_TOKEN_IN || tt == ENLNG_TOKEN_AT ||
      tt == ENLNG_TOKEN_OF || tt == ENLNG_TOKEN_ON || tt == ENLNG_TOKEN_WITH ||
      tt == ENLNG_TOKEN_WHEN || tt == ENLNG_TOKEN_OTHERWISE ||
      tt == ENLNG_TOKEN_WHERE || tt == ENLNG_TOKEN_TIMES ||
      tt == ENLNG_TOKEN_LBRACKET)
    return false;
  if (tt == ENLNG_TOKEN_LPAREN) {
    /* Tight await(x) preserves calls to a user function named `await`;
     * spaced `await (x)` parses as unary await on `(x)`. */
    if (next->line == await_tok->line &&
        next->col == await_tok->col + (int)strlen(await_tok->text))
      return false;
  }
  if (tt == ENLNG_TOKEN_IDENTIFIER && next->text) {
    if (strcmp(next->text, "squared") == 0 ||
        strcmp(next->text, "at_last") == 0 ||
        strcmp(next->text, "at_first") == 0 ||
        strcmp(next->text, "else") == 0)
      return false;
  }
  return true;
}

static ASTNode *parse_unary(Parser *p) {
  if (p->has_error)
    return ast_new(AST_EXPR_LITERAL_NULL, peek(p, 0)->line);
  Token *t = peek(p, 0);
  if (check(p, ENLNG_TOKEN_NOT) || check(p, ENLNG_TOKEN_SUB)) {
    if (p->c_depth >= ENLNG_MAX_PARSE_C_DEPTH ||
        p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
      set_error(p, "Expression is nested too deeply", t->line);
      return ast_new(AST_EXPR_LITERAL_NULL, t->line);
    }
    p->c_depth++;
    p->ast_depth++;
    Token *op = advance(p);
    ASTNode *n = ast_new(AST_EXPR_UNARY, op->line);
    n->as.unary_expr.op = op->type;
    n->as.unary_expr.operand = parse_unary(p);
    p->ast_depth--;
    p->c_depth--;
    return n;
  }
  if ((tok_is(t, "await") && is_await_operand_start(t, peek(p, 1))) ||
      (tok_is(t, "wait") && !t->from_at &&
       peek(p, 1)->type == ENLNG_TOKEN_FOR)) {
    if (p->c_depth >= ENLNG_MAX_PARSE_C_DEPTH ||
        p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
      set_error(p, "Expression is nested too deeply", t->line);
      return ast_new(AST_EXPR_LITERAL_NULL, t->line);
    }
    p->c_depth++;
    p->ast_depth++;
    int line = t->line;
    bool is_wait_for =
        (tok_is(t, "wait") && peek(p, 1)->type == ENLNG_TOKEN_FOR);
    advance(p); /* await or wait */
    if (is_wait_for)
      advance(p); /* for */
    ASTNode *operand = parse_unary(p);
    p->ast_depth--;
    p->c_depth--;
    ASTNode *c = call1("task_join", operand, line);
    c->as.call_expr.builtin_only = true;
    return c;
  }
  return parse_primary(p);
}

/* 2 to the power of 10, 5 squared */
static ASTNode *parse_power(Parser *p) {
  ASTNode *base = parse_unary(p);
  int chain_added = 0;
  while (!p->has_error) {
    if (check(p, ENLNG_TOKEN_TO) && tok_is(peek(p, 1), "power") &&
        peek(p, 2)->type == ENLNG_TOKEN_OF) {
      if (p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
        set_error(p, "Expression has too many chained operations", peek(p, 0)->line);
        break;
      }
      p->ast_depth++;
      chain_added++;
      int line = advance(p)->line;
      advance(p);
      advance(p);
      base = call2("power", base, parse_unary(p), line);
    } else if (tok_is(peek(p, 0), "squared")) {
      if (p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
        set_error(p, "Expression has too many chained operations", peek(p, 0)->line);
        break;
      }
      p->ast_depth++;
      chain_added++;
      int line = advance(p)->line;
      base = call2("power", base, int_node(2, line), line);
    } else {
      break;
    }
  }
  p->ast_depth -= chain_added;
  return base;
}

static ASTNode *parse_multiplicative(Parser *p) {
  ASTNode *left = parse_power(p);
  int chain_added = 0;
  while (!p->has_error &&
         (check(p, ENLNG_TOKEN_MUL) || check(p, ENLNG_TOKEN_DIV) ||
          check(p, ENLNG_TOKEN_MOD))) {
    if (p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
      set_error(p, "Expression has too many chained operations", peek(p, 0)->line);
      break;
    }
    p->ast_depth++;
    chain_added++;
    Token *op = advance(p);
    ASTNode *right = parse_power(p);
    ASTNode *n = ast_new(AST_EXPR_BINARY, op->line);
    n->as.binary_expr.op = op->type;
    n->as.binary_expr.left = left;
    n->as.binary_expr.right = right;
    left = n;
  }
  p->ast_depth -= chain_added;
  return left;
}

static ASTNode *parse_additive(Parser *p) {
  ASTNode *left = parse_multiplicative(p);
  int chain_added = 0;
  while (!p->has_error &&
         (check(p, ENLNG_TOKEN_ADD) || check(p, ENLNG_TOKEN_SUB))) {
    if (p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
      set_error(p, "Expression has too many chained operations", peek(p, 0)->line);
      break;
    }
    p->ast_depth++;
    chain_added++;
    Token *op = advance(p);
    ASTNode *right = parse_multiplicative(p);
    ASTNode *n = ast_new(AST_EXPR_BINARY, op->line);
    n->as.binary_expr.op = op->type;
    n->as.binary_expr.left = left;
    n->as.binary_expr.right = right;
    left = n;
  }
  p->ast_depth -= chain_added;
  return left;
}

static ASTNode *parse_comparison(Parser *p) {
  ASTNode *left = parse_additive(p);
  int chain_added = 0;
  while (!p->has_error &&
         (check(p, ENLNG_TOKEN_EQ) || check(p, ENLNG_TOKEN_NEQ) ||
          check(p, ENLNG_TOKEN_GT) || check(p, ENLNG_TOKEN_LT) ||
          check(p, ENLNG_TOKEN_GTE) || check(p, ENLNG_TOKEN_LTE) ||
          (check(p, ENLNG_TOKEN_IDENTIFIER) && strcmp(peek(p, 0)->text, "contains") == 0))) {
    if (p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
      set_error(p, "Expression has too many chained operations", peek(p, 0)->line);
      break;
    }
    p->ast_depth++;
    chain_added++;
    if (check(p, ENLNG_TOKEN_IDENTIFIER) && strcmp(peek(p, 0)->text, "contains") == 0) {
      Token *op = advance(p);
      ASTNode *right = parse_additive(p);
      ASTNode *call = ast_new(AST_EXPR_CALL, op->line);
      call->as.call_expr.func_name = enlng_strdup("contains");
      call->as.call_expr.arg_count = 2;
      call->as.call_expr.args = (ASTNode **)malloc(sizeof(ASTNode *) * 2);
      call->as.call_expr.args[0] = left;
      call->as.call_expr.args[1] = right;
      left = call;
      continue;
    }
    Token *op = advance(p);
    bool negated = op->type == ENLNG_TOKEN_NEQ;
    /* 3 is in numbers / "x" is not in word */
    if ((op->type == ENLNG_TOKEN_EQ || negated) && match(p, ENLNG_TOKEN_IN)) {
      ASTNode *found = call2("contains", parse_additive(p), left, op->line);
      left = negated ? not_node(found, op->line) : found;
      continue;
    }
    /* x is a number / x is not a whole number */
    if ((op->type == ENLNG_TOKEN_EQ || negated) &&
        (oop_is_ident(peek(p, 0), "a") || oop_is_ident(peek(p, 0), "an"))) {
      const char *kind = NULL;
      int words = 0;
      Token *k1 = peek(p, 1);
      if (tok_is(k1, "whole") && tok_is(peek(p, 2), "number")) {
        kind = "whole number";
        words = 2;
      } else if (tok_is(k1, "small") && tok_is(peek(p, 2), "number")) {
        kind = "small number";
        words = 2;
      } else if (tok_is(k1, "small") && tok_is(peek(p, 2), "float")) {
        kind = "small float";
        words = 2;
      } else if (tok_is(k1, "unsigned") && tok_is(peek(p, 2), "whole") &&
                 tok_is(peek(p, 3), "number")) {
        kind = "unsigned whole number";
        words = 3;
      } else if (tok_is(k1, "number") || tok_is(k1, "decimal") ||
                 tok_is(k1, "list") || tok_is(k1, "map") ||
                 tok_is(k1, "pointer") || tok_is(k1, "boolean") ||
                 tok_is(k1, "bytes") || tok_is(k1, "generator") ||
                 tok_is(k1, "tensor") ||
                 k1->type == ENLNG_TOKEN_FUNCTION ||
                 (k1->text && strcmp(k1->text, "text") == 0)) {
        kind = k1->type == ENLNG_TOKEN_FUNCTION ? "function" : k1->text;
        words = 1;
      }
      if (kind) {
        advance(p); /* a / an */
        for (int w = 0; w < words; w++)
          advance(p);
        ASTNode *is = call2("is_kind", left, str_node(kind, op->line), op->line);
        left = negated ? not_node(is, op->line) : is;
        continue;
      }
    }
    /* "x is a Dog" / "x is not a Dog" / "x is a Contract": skip a / an when a known class or contract follows */
    if ((op->type == ENLNG_TOKEN_EQ || negated) &&
        (oop_is_ident(peek(p, 0), "a") || oop_is_ident(peek(p, 0), "an")) &&
        peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER &&
        (oop_find_class(peek(p, 1)->text) >= 0 ||
         oop_find_contract(peek(p, 1)->text) >= 0))
      advance(p);
    ASTNode *right = parse_additive(p);
    if ((op->type == ENLNG_TOKEN_EQ || negated) && right &&
        right->type == AST_EXPR_VARIABLE &&
        (oop_find_class(right->as.variable.name) >= 0 ||
         oop_find_contract(right->as.variable.name) >= 0)) {
      char fname[300];
      oop_note_is(right->as.variable.name, op->line);
      snprintf(fname, sizeof(fname), "oop_is_%s", right->as.variable.name);
      ASTNode **cargs = (ASTNode **)malloc(sizeof(ASTNode *));
      cargs[0] = left;
      ASTNode *is_cls = oop_call_node(fname, cargs, 1, op->line);
      left = negated ? not_node(is_cls, op->line) : is_cls;
      continue;
    }
    ASTNode *n = ast_new(AST_EXPR_BINARY, op->line);
    n->as.binary_expr.op = op->type;
    n->as.binary_expr.left = left;
    n->as.binary_expr.right = right;
    left = n;
  }
  p->ast_depth -= chain_added;
  return left;
}

static ASTNode *parse_logical_and(Parser *p) {
  ASTNode *left = parse_comparison(p);
  int chain_added = 0;
  while (!p->has_error && check(p, ENLNG_TOKEN_AND)) {
    if (p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
      set_error(p, "Expression has too many chained operations", peek(p, 0)->line);
      break;
    }
    p->ast_depth++;
    chain_added++;
    Token *op = advance(p);
    ASTNode *right = parse_comparison(p);
    ASTNode *n = ast_new(AST_EXPR_BINARY, op->line);
    n->as.binary_expr.op = op->type;
    n->as.binary_expr.left = left;
    n->as.binary_expr.right = right;
    left = n;
  }
  p->ast_depth -= chain_added;
  return left;
}

static ASTNode *parse_or_expr(Parser *p) {
  ASTNode *left = parse_logical_and(p);
  int chain_added = 0;
  while (!p->has_error && check(p, ENLNG_TOKEN_OR)) {
    if (p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
      set_error(p, "Expression has too many chained operations", peek(p, 0)->line);
      break;
    }
    p->ast_depth++;
    chain_added++;
    Token *op = advance(p);
    ASTNode *right = parse_logical_and(p);
    ASTNode *n = ast_new(AST_EXPR_BINARY, op->line);
    n->as.binary_expr.op = op->type;
    n->as.binary_expr.left = left;
    n->as.binary_expr.right = right;
    left = n;
  }
  p->ast_depth -= chain_added;
  return left;
}

/* "every n in numbers where n > 10" and "n times 2 for every n in numbers":
   the loop part, after the name. Gives the list to work on, already kept to
   the items that pass `where`. */
static ASTNode *parse_list_source(Parser *p, const char *var, int line) {
  if (!match(p, ENLNG_TOKEN_IN)) {
    set_error(p, "Expected 'in' and a list, as in: every n in numbers", line);
    return ast_new(AST_EXPR_LITERAL_NULL, line);
  }
  ASTNode *coll = parse_or_expr(p);
  if (match(p, ENLNG_TOKEN_WHERE))
    coll = call2("_keep_where", coll, lambda1(var, parse_or_expr(p), line), line);
  return coll;
}

static ASTNode *parse_expression(Parser *p) {
  if (p->has_error)
    return ast_new(AST_EXPR_LITERAL_NULL, peek(p, 0)->line);
  if (p->c_depth >= ENLNG_MAX_PARSE_C_DEPTH ||
      p->ast_depth >= ENLNG_MAX_AST_DEPTH) {
    set_error(p, "Expression is nested too deeply", peek(p, 0)->line);
    return ast_new(AST_EXPR_LITERAL_NULL, peek(p, 0)->line);
  }
  p->c_depth++;
  p->ast_depth++;
  ASTNode *left = parse_or_expr(p);
  /* n times 2 for every n in numbers [where n > 0] */
  if (!p->has_error && check(p, ENLNG_TOKEN_FOR) &&
      peek(p, 1)->type == ENLNG_TOKEN_EACH &&
      peek(p, 2)->type == ENLNG_TOKEN_IDENTIFIER &&
      peek(p, 3)->type == ENLNG_TOKEN_IN) {
    int line = advance(p)->line;
    advance(p);
    const char *var = advance(p)->text;
    ASTNode *src = parse_list_source(p, var, line);
    left = call2("_map_each", src, lambda1(var, left, line), line);
  }
  /* "adult" if age >= 18 otherwise "child" */
  if (!p->has_error && check(p, ENLNG_TOKEN_WHEN) &&
      has_token_on_line(p, ENLNG_TOKEN_OTHERWISE)) {
    int line = advance(p)->line;
    ASTNode *n = ast_new(AST_EXPR_TERNARY, line);
    n->as.ternary.cond = parse_or_expr(p);
    if (!match(p, ENLNG_TOKEN_OTHERWISE))
      set_error(p, "Expected 'otherwise' and the other value, as in: "
                   "\"adult\" if age >= 18 otherwise \"child\"", line);
    n->as.ternary.yes = left;
    n->as.ternary.no = parse_expression(p);
    left = n;
  }
  p->ast_depth--;
  p->c_depth--;
  return left;
}

/* Gives names a line of run together declares a name of their own, so the
   function made from the line never takes them from outside. */
typedef struct {
  char **from, **to;
  int n;
} TgRename;

static void tg_rename_name(char **name, void *ctx) {
  TgRename *r = (TgRename *)ctx;
  for (int i = 0; *name && i < r->n; i++)
    if (strcmp(*name, r->from[i]) == 0) {
      *name = r->to[i];
      return;
    }
}

static void tg_rename_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  if (!n)
    return;
  ast_each_name(n, tg_rename_name, ctx);
  if (n->type == AST_FUNCTION)
    for (int i = 0; i < n->as.func_def.param_count; i++)
      tg_rename_name(&n->as.func_def.params[i], ctx);
  ast_each_child(n, tg_rename_slot, ctx);
}

/* run together asks which line each statement of its block came from (a
   line such as `remember a and b from x` makes more than one) */
static bool g_want_groups = false;
static int *g_last_groups = NULL;

#define BLOCK_PUSH(x)                                                          \
  do {                                                                         \
    if (count >= cap) {                                                        \
      cap *= 2;                                                                \
      stmts = (ASTNode **)realloc(stmts, sizeof(ASTNode *) * cap);             \
      if (groups)                                                              \
        groups = (int *)realloc(groups, sizeof(int) * cap);                    \
    }                                                                          \
    if (groups)                                                                \
      groups[count] = gid;                                                     \
    stmts[count++] = (x);                                                      \
  } while (0)

/* Parse a block of statements governed by INDENT ... DEDENT */
static void parse_block_inner(Parser *p, ASTNode ***out_stmts, int *out_count) {
  bool want = g_want_groups;
  g_want_groups = false;
  if (!match(p, ENLNG_TOKEN_COLON)) {
    set_error(p, "Expected ':' before block", peek(p, 0)->line);
    return;
  }

  /* Skip optional newlines before indent */
  skip_newlines(p);

  int cap = 8;
  int count = 0, gid = 0;
  ASTNode **stmts = (ASTNode **)malloc(sizeof(ASTNode *) * cap);
  int *groups = want ? (int *)malloc(sizeof(int) * cap) : NULL;

  /* Single line block: when x > 0: swap a, b */
  if (!check(p, ENLNG_TOKEN_INDENT)) {
    if (!check(p, ENLNG_TOKEN_NEWLINE) && !check(p, ENLNG_TOKEN_EOF)) {
      ASTNode *stmt = parse_statement(p);
      BLOCK_PUSH(stmt);
      for (int e = 0; e < g_nextra; e++)
        BLOCK_PUSH(g_extra[e]);
      g_nextra = 0;
    }
    if (want)
      g_last_groups = groups;
    *out_stmts = stmts;
    *out_count = count;
    return;
  }

  /* Indented block */
  match(p, ENLNG_TOKEN_INDENT);
  skip_newlines(p);

  while (!p->has_error && !check(p, ENLNG_TOKEN_DEDENT) &&
         !check(p, ENLNG_TOKEN_EOF)) {
    skip_newlines(p);
    if (check(p, ENLNG_TOKEN_DEDENT) || check(p, ENLNG_TOKEN_EOF))
      break;

    ASTNode *stmt = parse_statement(p);
    if (stmt)
      BLOCK_PUSH(stmt);
    for (int e = 0; e < g_nextra; e++)
      BLOCK_PUSH(g_extra[e]);
    g_nextra = 0;
    gid++;
    skip_newlines(p);
  }

  match(p, ENLNG_TOKEN_DEDENT);
  if (want)
    g_last_groups = groups;
  *out_stmts = stmts;
  *out_count = count;
}

static void parse_block(Parser *p, ASTNode ***out_stmts, int *out_count) {
  if (p->has_error) {
    *out_stmts = NULL;
    *out_count = 0;
    return;
  }
  if (g_block_depth >= ENLNG_MAX_BLOCK_DEPTH) {
    set_error(p, "Blocks are nested too deeply (max depth 120)",
              peek(p, 0)->line);
    *out_stmts = NULL;
    *out_count = 0;
    return;
  }
  g_block_depth++;
  parse_block_inner(p, out_stmts, out_count);
  g_block_depth--;
}

/* ---------------- OOP parsing ---------------- */

static bool oop_starts_class(Parser *p) {
  Token *t = peek(p, 0);
  if (!(oop_is_ident(t, "class") || oop_is_ident(t, "blueprint") ||
        oop_is_ident(t, "model")))
    return false;
  if (peek(p, 1)->type != ENLNG_TOKEN_IDENTIFIER)
    return false;
  Token *t2 = peek(p, 2);
  return t2->type == ENLNG_TOKEN_COLON || t2->type == ENLNG_TOKEN_LT ||
         oop_is_ident(t2, "inherits") || oop_is_ident(t2, "extends") ||
         oop_is_ident(t2, "follows") || oop_is_ident(t2, "implements");
}

static bool oop_starts_contract(Parser *p) {
  Token *t = peek(p, 0);
  if (!(oop_is_ident(t, "contract") || oop_is_ident(t, "interface")))
    return false;
  if (peek(p, 1)->type != ENLNG_TOKEN_IDENTIFIER)
    return false;
  Token *t2 = peek(p, 2);
  return t2->type == ENLNG_TOKEN_COLON || t2->type == ENLNG_TOKEN_LT;
}

static bool oop_starts_call(Parser *p) {
  Token *t = peek(p, 0);
  if (oop_is_ident(t, "call") && peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER &&
      (peek(p, 2)->type == ENLNG_TOKEN_ON ||
       peek(p, 2)->type == ENLNG_TOKEN_FROM))
    return true;
  if (oop_is_ident(t, "tell") && peek(p, 1)->type != ENLNG_TOKEN_ASSIGN &&
      has_token_on_line(p, ENLNG_TOKEN_TO))
    return true;
  if (t->type == ENLNG_TOKEN_ASK &&
      peek(p, 1)->type != ENLNG_TOKEN_STRING_LITERAL &&
      has_token_on_line(p, ENLNG_TOKEN_TO))
    return true;
  return false;
}

static bool oop_starts_new(Parser *p) {
  Token *t = peek(p, 0);
  if (!(oop_is_ident(t, "new") || oop_is_ident(t, "instantiate")))
    return false;
  Token *c = peek(p, 1);
  return c->type == ENLNG_TOKEN_IDENTIFIER && c->text &&
         oop_find_class(c->text) >= 0;
}

static void oop_parse_args(Parser *p, ASTNode ***out, int *count) {
  int cap = 4, n = 0;
  ASTNode **args = (ASTNode **)malloc(sizeof(ASTNode *) * cap);
  if (match(p, ENLNG_TOKEN_WITH)) {
    do {
      if (n >= cap) {
        cap *= 2;
        args = (ASTNode **)realloc(args, sizeof(ASTNode *) * cap);
      }
      args[n++] = parse_additive(p);
    } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
  }
  *out = args;
  *count = n;
}

/* call m on obj [with ...] | call m from Base on obj [with ...]
   tell obj to m [with ...] | ask obj to m [with ...] */
static ASTNode *parse_oop_call(Parser *p) {
  Token *first = advance(p);
  int line = first->line;
  char mname[128];
  char base[128];
  base[0] = '\0';
  ASTNode *obj = NULL;

  if (oop_is_ident(first, "call")) {
    Token *m = advance(p);
    snprintf(mname, sizeof(mname), "%s", m->text);
    if (match(p, ENLNG_TOKEN_FROM)) {
      Token *b = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        set_error(p, "Expected a class name after 'from'", line);
        return ast_new(AST_EXPR_LITERAL_INT, line);
      }
      snprintf(base, sizeof(base), "%s", b->text);
    }
    if (!match(p, ENLNG_TOKEN_ON)) {
      set_error(p, "Expected 'on' and an object after the method name", line);
      return ast_new(AST_EXPR_LITERAL_INT, line);
    }
    obj = parse_primary_internal(p, false);
  } else {
    obj = parse_primary_internal(p, false);
    if (!match(p, ENLNG_TOKEN_TO)) {
      set_error(p, "Expected 'to' and a method name after the object", line);
      return ast_new(AST_EXPR_LITERAL_INT, line);
    }
    Token *m = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      set_error(p, "Expected a method name after 'to'", line);
      return ast_new(AST_EXPR_LITERAL_INT, line);
    }
    snprintf(mname, sizeof(mname), "%s", m->text);
  }

  ASTNode **extra = NULL;
  int nextra = 0;
  oop_parse_args(p, &extra, &nextra);
  ASTNode **args = (ASTNode **)malloc(sizeof(ASTNode *) * (nextra + 1));
  args[0] = obj;
  for (int i = 0; i < nextra; i++)
    args[i + 1] = extra[i];
  free(extra);

  char fname[300];
  if (base[0]) {
    int ci = oop_find_class(base);
    if (ci < 0) {
      char err[256];
      snprintf(err, sizeof(err), "I don't know a class named '%s'", base);
      set_error(p, err, line);
      return ast_new(AST_EXPR_LITERAL_INT, line);
    }
    int argc = 0, owner = 0;
    if (!oop_find_method(ci, mname, &argc, &owner)) {
      char err[256];
      snprintf(err, sizeof(err), "Class '%s' has no method '%s'", base, mname);
      set_error(p, err, line);
      return ast_new(AST_EXPR_LITERAL_INT, line);
    }
    if (argc != nextra) {
      char err[256];
      snprintf(err, sizeof(err),
               "Method '%s' of '%s' takes %d input(s) but got %d", mname, base,
               argc, nextra);
      set_error(p, err, line);
      return ast_new(AST_EXPR_LITERAL_INT, line);
    }
    snprintf(fname, sizeof(fname), "%s__%s", g_cls[owner].name, mname);
  } else {
    oop_note_dispatch(mname, nextra, line);
    snprintf(fname, sizeof(fname), "oop_call_%s_%d", mname, nextra);
  }
  return oop_call_node(fname, args, nextra + 1, line);
}

/* new Class [with field as value, ...] */
static ASTNode *parse_oop_new(Parser *p) {
  Token *nw = advance(p);
  Token *ct = advance(p);
  int line = nw->line;
  if (check(p, ENLNG_TOKEN_LT)) {
    int dummy_after = 0;
    if (skip_type_expr_tokens(p, 0, &dummy_after)) {
      for (int q = 0; q < dummy_after; q++)
        advance(p);
    } else {
      advance(p);
      while (!check(p, ENLNG_TOKEN_GT) && !check(p, ENLNG_TOKEN_NEWLINE) && !check(p, ENLNG_TOKEN_EOF))
        advance(p);
      match(p, ENLNG_TOKEN_GT);
    }
  }
  int ci = oop_find_class(ct->text);
  OopClass *c = &g_cls[ci];

  /* all fields, base classes first, a later class overrides an earlier one */
  int cap = 16, nf = 0;
  char **keys = (char **)malloc(sizeof(char *) * cap);
  ASTNode **vals = (ASTNode **)malloc(sizeof(ASTNode *) * cap);
  for (int k = c->nmro - 1; k >= 0; k--) {
    OopClass *o = &g_cls[c->mro[k]];
    for (int j = 0; j < o->nfields; j++) {
      int at = -1;
      for (int q = 0; q < nf; q++)
        if (strcmp(keys[q], o->fields[j]) == 0)
          at = q;
      if (at < 0) {
        if (nf >= cap) {
          cap *= 2;
          keys = (char **)realloc(keys, sizeof(char *) * cap);
          vals = (ASTNode **)realloc(vals, sizeof(ASTNode *) * cap);
        }
        at = nf++;
        keys[at] = o->fields[j];
      }
      vals[at] = o->defaults[j];
    }
  }

  if (match(p, ENLNG_TOKEN_WITH)) {
    bool more = true;
    while (more && !p->has_error) {
      Token *ft = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        set_error(p, "Expected a field name after 'with'", line);
        break;
      }
      if (!match(p, ENLNG_TOKEN_AS) && !match(p, ENLNG_TOKEN_ASSIGN)) {
        set_error(p, "Expected 'as' and a value after the field name", line);
        break;
      }
      ASTNode *v = parse_additive(p);
      int at = -1;
      for (int q = 0; q < nf; q++)
        if (strcmp(keys[q], ft->text) == 0)
          at = q;
      if (at < 0) {
        char err[256];
        snprintf(err, sizeof(err), "Class '%s' has no field named '%s'",
                 c->name, ft->text);
        set_error(p, err, line);
        break;
      }
      vals[at] = v;
      /* a comma continues the list only when another "field as" follows, so
         [new A with x as 1, new B] still reads as two items */
      more = check(p, ENLNG_TOKEN_COMMA) &&
             peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER &&
             (peek(p, 2)->type == ENLNG_TOKEN_AS ||
              peek(p, 2)->type == ENLNG_TOKEN_ASSIGN);
      if (more)
        advance(p);
    }
  }

  ASTNode *m = ast_new(AST_EXPR_MAP_LITERAL, line);
  m->as.map_literal.count = nf + 1;
  m->as.map_literal.keys = (char **)malloc(sizeof(char *) * (nf + 1));
  m->as.map_literal.values = (ASTNode **)malloc(sizeof(ASTNode *) * (nf + 1));
  m->as.map_literal.keys[0] = enlng_strdup("__class");
  m->as.map_literal.values[0] = oop_string_node(c->name, line);
  for (int i = 0; i < nf; i++) {
    m->as.map_literal.keys[i + 1] = enlng_strdup(keys[i]);
    m->as.map_literal.values[i + 1] = vals[i];
  }
  free(keys);
  free(vals);
  return m;
}

static void oop_parse_params(Parser *p, char ***out, char ***out_types,
                             int *count, int line) {
  int cap = 6, n = 0;
  char **params = (char **)malloc(sizeof(char *) * cap);
  char **ptypes = (char **)calloc((size_t)cap, sizeof(char *));
  params[n++] = enlng_strdup("self");
  if (check(p, ENLNG_TOKEN_WITH) || check(p, ENLNG_TOKEN_LPAREN)) {
    bool paren = check(p, ENLNG_TOKEN_LPAREN);
    advance(p);
    if (!(paren && check(p, ENLNG_TOKEN_RPAREN))) {
      do {
        Token *pt = peek(p, 0);
        if (match(p, ENLNG_TOKEN_IDENTIFIER)) {
          if (n >= cap) {
            cap *= 2;
            params = (char **)realloc(params, sizeof(char *) * cap);
            ptypes = (char **)realloc(ptypes, sizeof(char *) * cap);
          }
          ptypes[n] = NULL;
          if (paren && match(p, ENLNG_TOKEN_COLON)) {
            ptypes[n] = parse_type_expr(p, line);
          } else if (!paren && is_with_param_type_colon(p) && match(p, ENLNG_TOKEN_COLON)) {
            ptypes[n] = parse_type_expr(p, line);
          } else if (!paren && check(p, ENLNG_TOKEN_AS) && peek(p, 1)->type == ENLNG_TOKEN_LT) {
            advance(p);
            ptypes[n] = parse_type_expr(p, line);
          }
          params[n++] = enlng_strdup(pt->text);
        }
      } while (match(p, ENLNG_TOKEN_COMMA));
    }
    if (paren && !match(p, ENLNG_TOKEN_RPAREN))
      set_error(p, "Expected ')' after method parameters", line);
  }
  *out = params;
  if (out_types) *out_types = ptypes;
  else {
    for (int i = 0; i < n; i++) free(ptypes[i]);
    free(ptypes);
  }
  *count = n;
}

static ASTNode *parse_contract_def(Parser *p) {
  Token *kw = advance(p);
  Token *nt = advance(p);
  int line = kw->line;
  if (g_block_depth > 0) {
    set_error(p, "A contract must be written at the top level of the file, not inside a function or block", line);
    return ast_new(AST_GLOBAL, line);
  }
  if (oop_find_contract(nt->text) >= 0 || oop_find_class(nt->text) >= 0) {
    char err[256];
    snprintf(err, sizeof(err), "A contract or class named '%s' already exists", nt->text);
    set_error(p, err, line);
    return ast_new(AST_GLOBAL, line);
  }
  if (g_ncontracts >= g_capcontracts) {
    g_capcontracts = g_capcontracts ? g_capcontracts * 2 : 8;
    g_contracts = (OopContract *)realloc(g_contracts, sizeof(OopContract) * (size_t)g_capcontracts);
  }
  int cid = g_ncontracts++;
  memset(&g_contracts[cid], 0, sizeof(OopContract));
  g_contracts[cid].name = enlng_strdup(nt->text);
  g_contracts[cid].line = line;
  parse_type_param_list(p, &g_contracts[cid].type_params,
                        &g_contracts[cid].type_param_count, line);
  if (!match(p, ENLNG_TOKEN_COLON)) {
    set_error(p, "Expected ':' after contract name", line);
    return ast_new(AST_GLOBAL, line);
  }
  skip_newlines(p);
  if (match(p, ENLNG_TOKEN_INDENT)) {
    skip_newlines(p);
    while (!check(p, ENLNG_TOKEN_DEDENT) && !check(p, ENLNG_TOKEN_EOF) && !p->has_error) {
      Token *t = peek(p, 0);
      if (oop_is_ident(t, "method")) {
        advance(p);
        Token *mt = peek(p, 0);
        if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
          name_error(p, "Expected a method name after 'method' in contract", t->line);
          break;
        }
        char **params = NULL, **ptypes = NULL;
        int pc = 0;
        oop_parse_params(p, &params, &ptypes, &pc, t->line);
        char *ret_t = parse_optional_ret_type(p, t->line);
        if (match(p, ENLNG_TOKEN_COLON)) {
          skip_newlines(p);
          if (check(p, ENLNG_TOKEN_INDENT)) {
            ASTNode **db = NULL; int dc = 0;
            parse_block(p, &db, &dc);
            free(db);
          }
        }
        OopContract *ct = &g_contracts[cid];
        int at = ct->nmethods++;
        ct->methods = (char **)realloc(ct->methods, sizeof(char *) * (size_t)ct->nmethods);
        ct->margc = (int *)realloc(ct->margc, sizeof(int) * (size_t)ct->nmethods);
        ct->mparam_types = (char ***)realloc(ct->mparam_types, sizeof(char **) * (size_t)ct->nmethods);
        ct->mret_types = (char **)realloc(ct->mret_types, sizeof(char *) * (size_t)ct->nmethods);
        ct->methods[at] = enlng_strdup(mt->text);
        ct->margc[at] = pc - 1;
        ct->mparam_types[at] = ptypes;
        ct->mret_types[at] = ret_t;
        for (int i = 0; i < pc; i++) free(params[i]);
        free(params);
      } else {
        set_error(p, "Inside a contract/interface, declare methods with 'method name...'", t->line);
        break;
      }
      skip_newlines(p);
    }
    match(p, ENLNG_TOKEN_DEDENT);
  }
  return ast_new(AST_GLOBAL, line);
}

static ASTNode *parse_class_def(Parser *p) {
  Token *kw = advance(p);
  Token *nt = advance(p);
  int line = kw->line;
  if (g_block_depth > 0) {
    set_error(p, "A class must be written at the top level of the file, not inside a function or a block", line);
    return NULL;
  }
  if (oop_find_class(nt->text) >= 0) {
    char err[256];
    snprintf(err, sizeof(err), "A class named '%s' already exists", nt->text);
    set_error(p, err, line);
    return NULL;
  }
  if (g_ncls >= g_capcls) {
    g_capcls = g_capcls ? g_capcls * 2 : 16;
    g_cls = (OopClass *)realloc(g_cls, sizeof(OopClass) * g_capcls);
  }
  int ci = g_ncls++;
  memset(&g_cls[ci], 0, sizeof(OopClass));
  g_cls[ci].name = enlng_strdup(nt->text);
  parse_type_param_list(p, &g_cls[ci].type_params, &g_cls[ci].type_param_count, line);

  if (oop_is_ident(peek(p, 0), "inherits") ||
      oop_is_ident(peek(p, 0), "extends")) {
    advance(p);
    match(p, ENLNG_TOKEN_FROM);
    do {
      Token *pt = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        set_error(p, "Expected a class name after 'inherits'", line);
        return NULL;
      }
      int pi = oop_find_class(pt->text);
      if (pi < 0 || pi == ci) {
        char err[256];
        snprintf(err, sizeof(err),
                 "I don't know a class named '%s'. Define it before '%s'.",
                 pt->text, nt->text);
        set_error(p, err, line);
        return NULL;
      }
      if (g_cls[ci].nparents >= 8) {
        set_error(p, "A class can inherit from at most 8 classes", line);
        return NULL;
      }
      g_cls[ci].parents[g_cls[ci].nparents++] = pi;
    } while (match(p, ENLNG_TOKEN_COMMA));
  }
  if (!oop_build_mro(ci)) {
    set_error(p, "These base classes cannot be combined: their order conflicts",
              line);
    return NULL;
  }

  if (oop_is_ident(peek(p, 0), "follows") ||
      oop_is_ident(peek(p, 0), "implements")) {
    advance(p);
    do {
      Token *ct = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        set_error(p, "Expected a contract name after 'follows'/'implements'", line);
        return NULL;
      }
      if (oop_find_contract(ct->text) < 0) {
        char err[256];
        snprintf(err, sizeof(err),
                 "I don't know a contract named '%s'. Define it before '%s'.",
                 ct->text, nt->text);
        set_error(p, err, line);
        return NULL;
      }
      int k = g_cls[ci].ncontracts++;
      g_cls[ci].contracts = (char **)realloc(g_cls[ci].contracts,
                                             sizeof(char *) * (size_t)g_cls[ci].ncontracts);
      g_cls[ci].contracts[k] = enlng_strdup(ct->text);
    } while (match(p, ENLNG_TOKEN_COMMA));
  }

  if (!match(p, ENLNG_TOKEN_COLON)) {
    set_error(p, "Expected ':' after the class name", line);
    return NULL;
  }
  skip_newlines(p);
  ASTNode **fns = NULL;
  int nfns = 0;
  if (match(p, ENLNG_TOKEN_INDENT)) {
    skip_newlines(p);
    while (!check(p, ENLNG_TOKEN_DEDENT) && !check(p, ENLNG_TOKEN_EOF) &&
           !p->has_error) {
      Token *t = peek(p, 0);
      if (t->type == ENLNG_TOKEN_REMEMBER) {
        advance(p);
        Token *ft = peek(p, 0);
        if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
          name_error(p, "Expected a field name after 'remember' in a class",
                    t->line);
          return NULL;
        }
        if (match(p, ENLNG_TOKEN_COLON)) {
          char *ftype = parse_type_expr(p, t->line);
          free(ftype);
        }
        if (!match(p, ENLNG_TOKEN_AS) && !match(p, ENLNG_TOKEN_ASSIGN)) {
          set_error(p, "Expected 'as' and a default value for the field",
                    t->line);
          return NULL;
        }
        ASTNode *dv = parse_expression(p);
        OopClass *c = &g_cls[ci];
        int at = -1;
        for (int q = 0; q < c->nfields; q++)
          if (strcmp(c->fields[q], ft->text) == 0)
            at = q;
        if (at < 0) {
          at = c->nfields++;
          c->fields = (char **)realloc(c->fields, sizeof(char *) * c->nfields);
          c->defaults =
              (ASTNode **)realloc(c->defaults, sizeof(ASTNode *) * c->nfields);
          c->fields[at] = enlng_strdup(ft->text);
        }
        c->defaults[at] = dv;
      } else if (oop_is_ident(t, "method")) {
        advance(p);
        Token *mt = peek(p, 0);
        if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
          name_error(p, "Expected a method name after 'method'", t->line);
          return NULL;
        }
        char **params = NULL, **ptypes = NULL;
        int pc = 0;
        oop_parse_params(p, &params, &ptypes, &pc, t->line);
        char *mret = parse_optional_ret_type(p, t->line);
        OopClass *c = &g_cls[ci];
        int at = -1;
        for (int q = 0; q < c->nmethods; q++)
          if (strcmp(c->methods[q], mt->text) == 0)
            at = q;
        if (at < 0) {
          at = c->nmethods++;
          c->methods =
              (char **)realloc(c->methods, sizeof(char *) * c->nmethods);
          c->margc = (int *)realloc(c->margc, sizeof(int) * c->nmethods);
          c->methods[at] = enlng_strdup(mt->text);
        }
        c->margc[at] = pc - 1;
        ASTNode *fn = ast_new(AST_FUNCTION, t->line);
        char fname[300];
        snprintf(fname, sizeof(fname), "%s__%s", c->name, mt->text);
        fn->as.func_def.name = enlng_strdup(fname);
        fn->as.func_def.params = params;
        fn->as.func_def.param_types = ptypes;
        fn->as.func_def.ret_type = mret;
        fn->as.func_def.param_count = pc;
        parse_block(p, &fn->as.func_def.body, &fn->as.func_def.body_count);
        fns = (ASTNode **)realloc(fns, sizeof(ASTNode *) * (nfns + 1));
        fns[nfns++] = fn;
      } else {
        set_error(p,
                  "Inside a class, write 'remember field as value' or "
                  "'method name:'",
                  t->line);
        return NULL;
      }
      skip_newlines(p);
    }
    match(p, ENLNG_TOKEN_DEDENT);
  }
  if (nfns == 0)
    return NULL;
  for (int i = 1; i < nfns; i++)
    oop_queue_extra(fns[i]);
  ASTNode *first = fns[0];
  free(fns);
  return first;
}

/* Walk the small AST shapes the generated helpers use and stamp one line. */
static void oop_set_line(ASTNode *n, int line) {
  if (!n)
    return;
  n->line = line;
  switch (n->type) {
  case AST_FUNCTION:
    for (int i = 0; i < n->as.func_def.body_count; i++)
      oop_set_line(n->as.func_def.body[i], line);
    break;
  case AST_WHEN:
    oop_set_line(n->as.when_stmt.condition, line);
    for (int i = 0; i < n->as.when_stmt.then_count; i++)
      oop_set_line(n->as.when_stmt.then_body[i], line);
    for (int i = 0; i < n->as.when_stmt.else_count; i++)
      oop_set_line(n->as.when_stmt.else_body[i], line);
    break;
  case AST_DECLARATION:
    oop_set_line(n->as.decl.init_expr, line);
    break;
  case AST_GIVE:
    oop_set_line(n->as.give_stmt.expr, line);
    break;
  case AST_FAIL:
    oop_set_line(n->as.fail_stmt.message, line);
    break;
  case AST_EXPR_STMT:
    oop_set_line(n->as.expr_stmt.expr, line);
    break;
  case AST_EXPR_BINARY:
    oop_set_line(n->as.binary_expr.left, line);
    oop_set_line(n->as.binary_expr.right, line);
    break;
  case AST_EXPR_CALL:
    for (int i = 0; i < n->as.call_expr.arg_count; i++)
      oop_set_line(n->as.call_expr.args[i], line);
    break;
  case AST_EXPR_FIELD:
    oop_set_line(n->as.field_expr.target, line);
    break;
  default:
    break;
  }
}

static void oop_append(char **buf, size_t *len, size_t *cap, const char *fmt,
                       ...) {
  char tmp[1024];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(tmp, sizeof(tmp), fmt, ap);
  va_end(ap);
  size_t add = strlen(tmp);
  if (*len + add + 1 > *cap) {
    while (*len + add + 1 > *cap)
      *cap = *cap ? *cap * 2 : 4096;
    *buf = (char *)realloc(*buf, *cap);
  }
  memcpy(*buf + *len, tmp, add + 1);
  *len += add;
}

static void oop_parse_generated(char *buf, int line) {
  Lexer lx;
  lexer_init(&lx, buf);
  lexer_tokenize(&lx);
  Parser sp;
  parser_init(&sp, lx.tokens, lx.token_count);
  ASTNode *sub = parser_parse_program(&sp);
  if (sub && sub->type == AST_PROGRAM && !sp.has_error) {
    for (int s = 0; s < sub->as.program.count; s++) {
      oop_set_line(sub->as.program.statements[s], line);
      if (g_ngen >= g_capgen) {
        g_capgen = g_capgen ? g_capgen * 2 : 16;
        g_gen = (ASTNode **)realloc(g_gen, sizeof(ASTNode *) * g_capgen);
      }
      g_gen[g_ngen++] = sub->as.program.statements[s];
    }
  }
  lexer_free(&lx);
}

static const char *oop_canon_op(const char *m) {
  if (!m) return NULL;
  if (strcmp(m, "__add__") == 0 || strcmp(m, "add_op") == 0) return "__add__";
  if (strcmp(m, "__sub__") == 0 || strcmp(m, "sub_op") == 0) return "__sub__";
  if (strcmp(m, "__mul__") == 0 || strcmp(m, "mul_op") == 0) return "__mul__";
  if (strcmp(m, "__div__") == 0 || strcmp(m, "div_op") == 0) return "__div__";
  if (strcmp(m, "__mod__") == 0 || strcmp(m, "mod_op") == 0) return "__mod__";
  if (strcmp(m, "__eq__")  == 0 || strcmp(m, "eq_op")  == 0) return "__eq__";
  if (strcmp(m, "__lt__")  == 0 || strcmp(m, "lt_op")  == 0) return "__lt__";
  if (strcmp(m, "__le__")  == 0 || strcmp(m, "le_op")  == 0) return "__le__";
  if (strcmp(m, "__gt__")  == 0 || strcmp(m, "gt_op")  == 0) return "__gt__";
  if (strcmp(m, "__ge__")  == 0 || strcmp(m, "ge_op")  == 0) return "__ge__";
  if (strcmp(m, "__text__") == 0 || strcmp(m, "text_op") == 0) return "__text__";
  if (strcmp(m, "__neg__") == 0 || strcmp(m, "neg_op") == 0) return "__neg__";
  return NULL;
}

/* Build the dispatcher and "is a" helpers as plain Enlng source, parse them,
   and put them in front of the program. */
static void oop_generate_helpers(ASTNode *prog) {
  static const char *const CANON_OPS[12][2] = {
    {"__add__", "add_op"}, {"__sub__", "sub_op"}, {"__mul__", "mul_op"},
    {"__div__", "div_op"}, {"__mod__", "mod_op"}, {"__eq__",  "eq_op"},
    {"__lt__",  "lt_op"},  {"__le__",  "le_op"},  {"__gt__",  "gt_op"},
    {"__ge__",  "ge_op"},  {"__text__", "text_op"}, {"__neg__", "neg_op"}
  };
  bool has_ops = false;
  for (int ci = 0; ci < g_ncls && !has_ops; ci++) {
    for (int m = 0; m < g_cls[ci].nmethods; m++) {
      if (oop_canon_op(g_cls[ci].methods[m])) {
        has_ops = true;
        break;
      }
    }
  }
  if (g_ndisp == 0 && g_nis == 0 && !has_ops)
    return;
  for (int d = 0; d < g_ndisp; d++) {
    char *buf = NULL;
    size_t len = 0, cap = 0;
    int argc = g_disp[d].argc;
    oop_append(&buf, &len, &cap,
               "type enlng\nfunction oop_call_%s_%d with oop_obj",
               g_disp[d].name, argc);
    for (int i = 1; i <= argc; i++)
      oop_append(&buf, &len, &cap, ", oop_a%d", i);
    oop_append(&buf, &len, &cap, ":\n    remember oop_c as __class of oop_obj\n");
    for (int ci = 0; ci < g_ncls; ci++) {
      int margc = 0, owner = 0;
      if (!oop_find_method(ci, g_disp[d].name, &margc, &owner))
        continue;
      oop_append(&buf, &len, &cap, "    when oop_c == \"%s\":\n",
                 g_cls[ci].name);
      if (margc != argc) {
        oop_append(&buf, &len, &cap,
                   "        fail \"Method '%s' of '%s' takes %d input(s) but "
                   "got %d\"\n",
                   g_disp[d].name, g_cls[ci].name, margc, argc);
      } else {
        oop_append(&buf, &len, &cap, "        give %s__%s(oop_obj",
                   g_cls[owner].name, g_disp[d].name);
        for (int i = 1; i <= argc; i++)
          oop_append(&buf, &len, &cap, ", oop_a%d", i);
        oop_append(&buf, &len, &cap, ")\n");
      }
    }
    oop_append(&buf, &len, &cap,
               "    when oop_c == null:\n"
               "        fail \"This value is not an object, so it has no "
               "method '%s'\"\n"
               "    remember oop_msg as \"Class \" + oop_c + \" has no method "
               "'%s'\"\n"
               "    fail oop_msg\n",
               g_disp[d].name, g_disp[d].name);
    oop_parse_generated(buf, g_disp[d].line);
    free(buf);
  }
  for (int k = 0; k < g_nis; k++) {
    int target = oop_find_class(g_isnames[k]);
    int ctarget = target < 0 ? oop_find_contract(g_isnames[k]) : -1;
    char *buf = NULL;
    size_t len = 0, cap = 0;
    oop_append(&buf, &len, &cap,
               "type enlng\nfunction oop_is_%s with oop_obj:\n"
               "    remember oop_c as __class of oop_obj\n",
               g_isnames[k]);
    for (int ci = 0; ci < g_ncls; ci++) {
      bool is_sub = false;
      if (target >= 0) {
        for (int m = 0; m < g_cls[ci].nmro; m++)
          if (g_cls[ci].mro[m] == target)
            is_sub = true;
      } else if (ctarget >= 0) {
        is_sub = oop_has_contract(ci, g_isnames[k]);
      }
      if (is_sub)
        oop_append(&buf, &len, &cap,
                   "    when oop_c == \"%s\":\n        give true\n",
                   g_cls[ci].name);
    }
    oop_append(&buf, &len, &cap, "    give false\n");
    oop_parse_generated(buf, g_isline[k]);
    free(buf);
  }
  if (has_ops) {
    char *buf = NULL;
    size_t len = 0, cap = 0;
    oop_append(&buf, &len, &cap, "type enlng\n");
    for (int ci = 0; ci < g_ncls; ci++) {
      for (int oi = 0; oi < 12; oi++) {
        int margc = 0, owner = 0;
        const char *mname = NULL;
        int owner_canon = -1, owner_alias = -1;
        if (oop_find_method(ci, CANON_OPS[oi][0], &margc, &owner))
          owner_canon = owner;
        int margc_a = 0, owner_a = 0;
        if (oop_find_method(ci, CANON_OPS[oi][1], &margc_a, &owner_a))
          owner_alias = owner_a;
        /* Pick closest in MRO between canon and alias */
        for (int mi = 0; mi < g_cls[ci].nmro; mi++) {
          int mc = g_cls[ci].mro[mi];
          if (mc == owner_canon) { mname = CANON_OPS[oi][0]; owner = mc; break; }
          if (mc == owner_alias) { mname = CANON_OPS[oi][1]; owner = mc; break; }
        }
        if (mname) {
          oop_append(&buf, &len, &cap, "__oop_reg_op(\"%s\", \"%s\", %s__%s)\n",
                     g_cls[ci].name, CANON_OPS[oi][0], g_cls[owner].name, mname);
        }
      }
    }
    oop_parse_generated(buf, 1);
    free(buf);
  }
  int total = prog->as.program.count + g_ngen;
  ASTNode **all = (ASTNode **)malloc(sizeof(ASTNode *) * (total + 1));
  int n = 0;
  for (int i = 0; i < g_ngen; i++)
    all[n++] = g_gen[i];
  for (int i = 0; i < prog->as.program.count; i++)
    all[n++] = prog->as.program.statements[i];
  free(prog->as.program.statements);
  prog->as.program.statements = all;
  prog->as.program.count = n;
  prog->as.program.capacity = total + 1;
  g_ngen = 0;
}

/* when the color is: / structural pattern matching (`when <expr> is:`) */
typedef struct {
  bool is_key;
  bool from_end;
  int64_t idx;
  char *key;
} PatStep;

typedef struct {
  const char *base_var;
  PatStep steps[16];
  int depth;
} PatPath;

static ASTNode *pat_build_subj(const PatPath *path, int line) {
  ASTNode *cur = var_node(path->base_var, line);
  for (int i = 0; i < path->depth; i++) {
    ASTNode *idx = ast_new(AST_EXPR_INDEX, line);
    idx->as.index_expr.target = cur;
    if (path->steps[i].is_key) {
      idx->as.index_expr.index_expr = str_node(path->steps[i].key, line);
    } else if (path->steps[i].from_end) {
      idx->as.index_expr.index_expr = int_node(path->steps[i].idx, line);
    } else {
      idx->as.index_expr.index_expr = int_node(path->steps[i].idx, line);
    }
    cur = idx;
  }
  return cur;
}

static bool tok_is_name(const char *s, const char *w) {
  return s && strcmp(s, w) == 0;
}

static void pat_add_bind(ASTNode ***binds, int *nb, int *cap, ASTNode *st) {
  if (*nb >= *cap) {
    *cap = *cap ? *cap * 2 : 4;
    *binds = (ASTNode **)realloc(*binds, sizeof(ASTNode *) * (size_t)(*cap));
  }
  (*binds)[(*nb)++] = st;
}

typedef struct {
  int after_cnt;
} PatNegCtx;

static void pat_neg_fix_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  PatNegCtx *c = (PatNegCtx *)ctx;
  if (!n)
    return;
  if (n->type == AST_EXPR_INDEX && n->as.index_expr.index_expr &&
      n->as.index_expr.index_expr->type == AST_EXPR_LITERAL_INT &&
      n->as.index_expr.index_expr->as.literal.int_val <= -100000LL) {
    int64_t after_pos = -n->as.index_expr.index_expr->as.literal.int_val - 100000LL;
    n->as.index_expr.index_expr->as.literal.int_val = -(int64_t)(c->after_cnt - after_pos + 1);
  }
  ast_each_child(n, pat_neg_fix_slot, ctx);
}

static const char *pat_parse_kind_or_class(Parser *p, bool *is_class_out) {
  *is_class_out = false;
  if (oop_is_ident(peek(p, 0), "a") || oop_is_ident(peek(p, 0), "an"))
    advance(p);
  Token *k1 = peek(p, 0);
  if (tok_is(k1, "whole") && tok_is(peek(p, 1), "number")) {
    advance(p); advance(p); return "whole number";
  }
  if (tok_is(k1, "small") && tok_is(peek(p, 1), "number")) {
    advance(p); advance(p); return "small number";
  }
  if (tok_is(k1, "small") && tok_is(peek(p, 1), "float")) {
    advance(p); advance(p); return "small float";
  }
  if (tok_is(k1, "unsigned") && tok_is(peek(p, 1), "whole") &&
      tok_is(peek(p, 2), "number")) {
    advance(p); advance(p); advance(p); return "unsigned whole number";
  }
  if (tok_is(k1, "number") || tok_is(k1, "decimal") ||
      tok_is(k1, "list") || tok_is(k1, "map") ||
      tok_is(k1, "pointer") || tok_is(k1, "boolean") ||
      tok_is(k1, "bytes") || tok_is(k1, "generator") ||
      tok_is(k1, "tensor") ||
      k1->type == ENLNG_TOKEN_FUNCTION ||
      (k1->type == ENLNG_TOKEN_IDENTIFIER && k1->text && strcmp(k1->text, "text") == 0)) {
    const char *res = (k1->type == ENLNG_TOKEN_FUNCTION) ? "function" : k1->text;
    advance(p);
    return res;
  }
  if (k1->type == ENLNG_TOKEN_IDENTIFIER && k1->text &&
      oop_find_class(k1->text) >= 0) {
    *is_class_out = true;
    advance(p);
    return k1->text;
  }
  return NULL;
}

static bool pat_starts_arm_pat(Parser *p) {
  Token *t = peek(p, 0);
  if (t->type == ENLNG_TOKEN_EQ || t->type == ENLNG_TOKEN_LBRACKET ||
      t->type == ENLNG_TOKEN_LBRACE || tok_is(t, "_"))
    return true;
  return false;
}

static ASTNode *parse_match_pat_single(Parser *p, const PatPath *path, bool in_nested,
                                       int line, ASTNode ***binds, int *nb, int *bcap) {
  /* Wildcard: _ */
  if (tok_is(peek(p, 0), "_")) {
    advance(p);
    return bool_node(true, line);
  }
  /* Type / Class pattern: is [a|an] <KindOrClass> [as <ident>] */
  if (match(p, ENLNG_TOKEN_EQ)) {
    bool is_cls = false;
    const char *kname = pat_parse_kind_or_class(p, &is_cls);
    if (!kname) {
      set_error(p, "Expected a type or class name after 'is' in pattern, as in: is a whole number as n:", line);
      return bool_node(false, line);
    }
    ASTNode *cond;
    if (is_cls) {
      oop_note_is(kname, line);
      char fn[300];
      snprintf(fn, sizeof(fn), "oop_is_%s", kname);
      cond = call1(fn, pat_build_subj(path, line), line);
    } else {
      cond = call2("is_kind", pat_build_subj(path, line), str_node(kname, line), line);
    }
    if (match(p, ENLNG_TOKEN_AS)) {
      Token *vt = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        name_error(p, "Expected variable name after 'as' in type pattern", line);
        return cond;
      }
      if (!tok_is(vt, "_"))
        pat_add_bind(binds, nb, bcap, decl_node(vt->text, pat_build_subj(path, line), false, line));
    }
    return cond;
  }
  /* List pattern: [] or [p0, p1, ..., ...rest] */
  if (match(p, ENLNG_TOKEN_LBRACKET)) {
    ASTNode *cond = call2("is_kind", pat_build_subj(path, line), str_node("list", line), line);
    if (match(p, ENLNG_TOKEN_RBRACKET)) {
      ASTNode *empty_c = binary_node(ENLNG_TOKEN_EQ,
                                     call1("len", pat_build_subj(path, line), line),
                                     int_node(0, line), line);
      return binary_node(ENLNG_TOKEN_AND, cond, empty_c, line);
    }
    if (path->depth >= 15) {
      set_error(p, "Pattern nesting is too deep", line);
      return cond;
    }
    typedef struct {
      bool is_rest;
      char *rest_name;
      ASTNode *cond;
      ASTNode **binds;
      int nb;
      int cap;
    } ListPatItem;
    int cap = 8, count = 0, rest_idx = -1;
    ListPatItem *items = (ListPatItem *)calloc((size_t)cap, sizeof(ListPatItem));
    /* First parse structure (rest index + sub-patterns) using two-step pass?
       We can parse rest or element in place, fixing negative indices after! */
    ASTNode *elems_cond = NULL;
    do {
      if (count >= cap) {
        cap *= 2;
        items = (ListPatItem *)realloc(items, sizeof(ListPatItem) * (size_t)cap);
        memset(items + count, 0, sizeof(ListPatItem) * (size_t)(cap - count));
      }
      if (match_ellipsis(p) || match(p, ENLNG_TOKEN_MUL)) {
        Token *rt = peek(p, 0);
        if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
          name_error(p, "Expected variable name after '...'", line);
          free(items);
          return cond;
        }
        if (rest_idx >= 0) {
          set_error(p, "List pattern can contain at most one rest (...rest) capture", line);
          free(items);
          return cond;
        }
        rest_idx = count;
        items[count].is_rest = true;
        items[count].rest_name = enlng_strdup(rt->text);
        count++;
      } else {
        PatPath child = *path;
        child.steps[child.depth].is_key = false;
        child.steps[child.depth].from_end = (rest_idx >= 0);
        child.steps[child.depth].idx = (rest_idx < 0) ? count : -(100000LL + (count - rest_idx));
        child.depth++;
        items[count].cond = parse_match_pat_single(p, &child, true, line,
                                                   &items[count].binds, &items[count].nb,
                                                   &items[count].cap);
        count++;
      }
    } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
    if (!match(p, ENLNG_TOKEN_RBRACKET))
      set_error(p, "Expected ']' to close list pattern", line);

    int fixed_cnt = (rest_idx >= 0) ? (count - 1) : count;
    int before_cnt = (rest_idx >= 0) ? rest_idx : count;
    int after_cnt = (rest_idx >= 0) ? (count - 1 - rest_idx) : 0;
    ASTNode *len_chk = binary_node(
        rest_idx >= 0 ? ENLNG_TOKEN_GTE : ENLNG_TOKEN_EQ,
        call1("len", pat_build_subj(path, line), line),
        int_node(fixed_cnt, line), line);
    cond = binary_node(ENLNG_TOKEN_AND, cond, len_chk, line);

    if (rest_idx >= 0 && after_cnt > 0) {
      PatNegCtx pnc = {after_cnt};
      for (int i = rest_idx + 1; i < count; i++) {
        pat_neg_fix_slot(&items[i].cond, &pnc);
        for (int b = 0; b < items[i].nb; b++)
          pat_neg_fix_slot(&items[i].binds[b], &pnc);
      }
    }
    for (int i = 0; i < count; i++) {
      if (items[i].is_rest) {
        if (!tok_is_name(items[i].rest_name, "_")) {
          ASTNode **sargs = (ASTNode **)malloc(sizeof(ASTNode *) * 3);
          sargs[0] = pat_build_subj(path, line);
          sargs[1] = int_node(before_cnt, line);
          sargs[2] = after_cnt > 0
                         ? binary_node(ENLNG_TOKEN_SUB,
                                       call1("len", pat_build_subj(path, line), line),
                                       int_node(after_cnt, line), line)
                         : ast_new(AST_EXPR_LITERAL_NULL, line);
          pat_add_bind(binds, nb, bcap,
                       decl_node(items[i].rest_name, slc_call(sargs, line), false, line));
        }
        free(items[i].rest_name);
      } else {
        if (items[i].cond &&
            !(items[i].cond->type == AST_EXPR_LITERAL_BOOL && items[i].cond->as.literal.bool_val)) {
          elems_cond = elems_cond ? binary_node(ENLNG_TOKEN_AND, elems_cond, items[i].cond, line)
                                  : items[i].cond;
        }
        for (int b = 0; b < items[i].nb; b++)
          pat_add_bind(binds, nb, bcap, items[i].binds[b]);
        free(items[i].binds);
      }
    }
    free(items);
    if (elems_cond)
      cond = binary_node(ENLNG_TOKEN_AND, cond, elems_cond, line);
    return cond;
  }
  /* Map pattern: {} or {"role": "admin", name} or {x: 1, "y": y} */
  if (match(p, ENLNG_TOKEN_LBRACE)) {
    ASTNode *cond = call2("is_kind", pat_build_subj(path, line), str_node("map", line), line);
    if (match(p, ENLNG_TOKEN_RBRACE))
      return cond;
    if (path->depth >= 15) {
      set_error(p, "Pattern nesting is too deep", line);
      return cond;
    }
    do {
      char *key = NULL;
      bool has_sub = false;
      if (check(p, ENLNG_TOKEN_STRING_LITERAL)) {
        key = enlng_strdup(advance(p)->text);
        if (!match(p, ENLNG_TOKEN_COLON)) {
          set_error(p, "Expected ':' after string key in map pattern", line);
          free(key);
          return cond;
        }
        has_sub = true;
      } else if (check(p, ENLNG_TOKEN_IDENTIFIER)) {
        key = enlng_strdup(advance(p)->text);
        if (match(p, ENLNG_TOKEN_COLON))
          has_sub = true;
      } else {
        set_error(p, "Expected key name or string in map pattern", line);
        return cond;
      }
      ASTNode *hkey = call2("has_key", pat_build_subj(path, line), str_node(key, line), line);
      cond = binary_node(ENLNG_TOKEN_AND, cond, hkey, line);
      PatPath child = *path;
      child.steps[child.depth].is_key = true;
      child.steps[child.depth].key = key;
      child.depth++;
      if (!has_sub) {
        if (strcmp(key, "_") != 0)
          pat_add_bind(binds, nb, bcap, decl_node(key, pat_build_subj(&child, line), false, line));
      } else {
        ASTNode *sub_c = parse_match_pat_single(p, &child, true, line, binds, nb, bcap);
        if (sub_c && !(sub_c->type == AST_EXPR_LITERAL_BOOL && sub_c->as.literal.bool_val))
          cond = binary_node(ENLNG_TOKEN_AND, cond, sub_c, line);
      }
      free(key);
    } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
    if (!match(p, ENLNG_TOKEN_RBRACE))
      set_error(p, "Expected '}' to close map pattern", line);
    return cond;
  }
  /* Nested bare lowercase/ident variable binding: `[a, b]` binds `a` and `b` */
  if (in_nested && check(p, ENLNG_TOKEN_IDENTIFIER) &&
      peek(p, 1)->type != ENLNG_TOKEN_TO &&
      peek(p, 1)->type != ENLNG_TOKEN_LPAREN &&
      peek(p, 1)->type != ENLNG_TOKEN_DOT &&
      peek(p, 1)->type != ENLNG_TOKEN_LBRACKET &&
      peek(p, 1)->type != ENLNG_TOKEN_ADD &&
      peek(p, 1)->type != ENLNG_TOKEN_SUB &&
      peek(p, 1)->type != ENLNG_TOKEN_MUL &&
      peek(p, 1)->type != ENLNG_TOKEN_DIV &&
      peek(p, 1)->type != ENLNG_TOKEN_MOD) {
    Token *bt = advance(p);
    if (!tok_is(bt, "_"))
      pat_add_bind(binds, nb, bcap, decl_node(bt->text, pat_build_subj(path, line), false, line));
    return bool_node(true, line);
  }
  /* Range pattern `<lo> to <hi> [as <ident>]` or value pattern */
  ASTNode *val = parse_additive(p);
  if (match(p, ENLNG_TOKEN_TO)) {
    ASTNode *hi = parse_additive(p);
    ASTNode *isnum = call2("is_kind", pat_build_subj(path, line), str_node("number", line), line);
    ASTNode *ge = binary_node(ENLNG_TOKEN_GTE, pat_build_subj(path, line), val, line);
    ASTNode *le = binary_node(ENLNG_TOKEN_LTE, pat_build_subj(path, line), hi, line);
    ASTNode *cond = binary_node(ENLNG_TOKEN_AND, isnum, binary_node(ENLNG_TOKEN_AND, ge, le, line), line);
    if (match(p, ENLNG_TOKEN_AS)) {
      Token *vt = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        name_error(p, "Expected variable name after 'as' in range pattern", line);
        return cond;
      }
      if (!tok_is(vt, "_"))
        pat_add_bind(binds, nb, bcap, decl_node(vt->text, pat_build_subj(path, line), false, line));
    }
    return cond;
  }
  return binary_node(ENLNG_TOKEN_EQ, pat_build_subj(path, line), val, line);
}

static ASTNode *parse_choose_by_value(Parser *p) {
  Token *t = advance(p); /* when */
  ASTNode *subject = parse_additive(p);
  match(p, ENLNG_TOKEN_EQ);
  match(p, ENLNG_TOKEN_COLON);
  skip_newlines(p);
  if (!match(p, ENLNG_TOKEN_INDENT)) {
    set_error(p, "After 'when ... is:' write one value or pattern per line, indented, as in:  \"red\": show \"stop\"",
              t->line);
    return NULL;
  }
  char *tmp = hidden_name("value");
  ASTNode *first = decl_node(tmp, subject, false, t->line);
  typedef struct {
    bool is_otherwise;
    ASTNode *cond;
    ASTNode *guard;
    ASTNode **binds;
    int nb;
    ASTNode **body;
    int bc;
    int line;
  } MatchArm;
  MatchArm *arms = NULL;
  int narms = 0, cap_arms = 0;
  bool any_guard = false;

  for (;;) {
    skip_newlines(p);
    if (match(p, ENLNG_TOKEN_DEDENT) || check(p, ENLNG_TOKEN_EOF))
      break;
    Token *ct = peek(p, 0);
    if (narms >= cap_arms) {
      cap_arms = cap_arms ? cap_arms * 2 : 8;
      arms = (MatchArm *)realloc(arms, sizeof(MatchArm) * (size_t)cap_arms);
    }
    MatchArm *arm = &arms[narms++];
    memset(arm, 0, sizeof(MatchArm));
    arm->line = ct->line;
    if (match(p, ENLNG_TOKEN_OTHERWISE)) {
      if (narms == 1) {
        free(arms);
        set_error(p, "'otherwise' comes after the values, as the last line", ct->line);
        return NULL;
      }
      arm->is_otherwise = true;
      parse_block(p, &arm->body, &arm->bc);
      continue;
    }
    PatPath root_path;
    memset(&root_path, 0, sizeof(root_path));
    root_path.base_var = tmp;
    int bcap = 0;
    do {
      ASTNode *pcond = parse_match_pat_single(p, &root_path, false, ct->line,
                                              &arm->binds, &arm->nb, &bcap);
      arm->cond = arm->cond ? binary_node(ENLNG_TOKEN_OR, arm->cond, pcond, ct->line) : pcond;
    } while (!p->has_error && (match(p, ENLNG_TOKEN_OR) || match(p, ENLNG_TOKEN_COMMA)));
    if (!p->has_error && match(p, ENLNG_TOKEN_WHERE)) {
      arm->guard = parse_expression(p);
      any_guard = true;
    }
    parse_block(p, &arm->body, &arm->bc);
    if (p->has_error) {
      free(arms);
      return NULL;
    }
  }

  if (!any_guard) {
    ASTNode *head = NULL, *last = NULL;
    for (int i = 0; i < narms; i++) {
      MatchArm *arm = &arms[i];
      if (arm->is_otherwise) {
        if (last) {
          last->as.when_stmt.else_body = arm->body;
          last->as.when_stmt.else_count = arm->bc;
        }
        continue;
      }
      ASTNode *w = ast_new(AST_WHEN, arm->line);
      w->as.when_stmt.condition = arm->cond;
      if (arm->nb > 0) {
        int tot = arm->nb + arm->bc;
        ASTNode **nb = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)tot);
        for (int k = 0; k < arm->nb; k++) nb[k] = arm->binds[k];
        for (int k = 0; k < arm->bc; k++) nb[arm->nb + k] = arm->body[k];
        free(arm->binds);
        free(arm->body);
        w->as.when_stmt.then_body = nb;
        w->as.when_stmt.then_count = tot;
      } else {
        w->as.when_stmt.then_body = arm->body;
        w->as.when_stmt.then_count = arm->bc;
      }
      if (!head) {
        head = w;
      } else {
        last->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *));
        last->as.when_stmt.else_body[0] = w;
        last->as.when_stmt.else_count = 1;
      }
      last = w;
    }
    if (head)
      oop_queue_extra(head);
  } else {
    char *done_name = hidden_name("mdone");
    oop_queue_extra(decl_node(done_name, bool_node(false, t->line), false, t->line));
    for (int i = 0; i < narms; i++) {
      MatchArm *arm = &arms[i];
      ASTNode *w = ast_new(AST_WHEN, arm->line);
      ASTNode *not_done = not_node(var_node(done_name, arm->line), arm->line);
      if (arm->is_otherwise) {
        w->as.when_stmt.condition = not_done;
        w->as.when_stmt.then_body = arm->body;
        w->as.when_stmt.then_count = arm->bc;
        oop_queue_extra(w);
        continue;
      }
      w->as.when_stmt.condition = binary_node(ENLNG_TOKEN_AND, not_done, arm->cond, arm->line);
      ASTNode *set_done = ast_new(AST_MUTATION, arm->line);
      set_done->as.mutation.name = enlng_strdup(done_name);
      set_done->as.mutation.op = ENLNG_TOKEN_ASSIGN;
      set_done->as.mutation.val_expr = bool_node(true, arm->line);
      if (arm->guard) {
        ASTNode *gw = ast_new(AST_WHEN, arm->line);
        gw->as.when_stmt.condition = arm->guard;
        gw->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(1 + arm->bc));
        gw->as.when_stmt.then_body[0] = set_done;
        for (int k = 0; k < arm->bc; k++) gw->as.when_stmt.then_body[1 + k] = arm->body[k];
        gw->as.when_stmt.then_count = 1 + arm->bc;
        free(arm->body);
        int tot = arm->nb + 1;
        ASTNode **tb = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)tot);
        for (int k = 0; k < arm->nb; k++) tb[k] = arm->binds[k];
        tb[arm->nb] = gw;
        free(arm->binds);
        w->as.when_stmt.then_body = tb;
        w->as.when_stmt.then_count = tot;
      } else {
        int tot = arm->nb + 1 + arm->bc;
        ASTNode **tb = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)tot);
        for (int k = 0; k < arm->nb; k++) tb[k] = arm->binds[k];
        tb[arm->nb] = set_done;
        for (int k = 0; k < arm->bc; k++) tb[arm->nb + 1 + k] = arm->body[k];
        free(arm->binds);
        free(arm->body);
        w->as.when_stmt.then_body = tb;
        w->as.when_stmt.then_count = tot;
      }
      oop_queue_extra(w);
    }
  }
  free(arms);
  return first;
}

/* Parse a C FFI kind phrase: [a|an] (whole number | i64 | small number | i32 |
 * number | decimal | f64 | small float | f32 | unsigned whole number | u64 |
 * boolean | bool | text | cstr | pointer | ptr | nothing | void).
 * Returns true and sets out_type / out_kind_str. */
static bool parse_ffi_kind(Parser *p, uint8_t *out_type,
                           const char **out_kind_str) {
  if (oop_is_ident(peek(p, 0), "a") || oop_is_ident(peek(p, 0), "an"))
    advance(p);
  if (check(p, ENLNG_TOKEN_NULL)) {
    advance(p);
    *out_type = ENLNG_FFI_VOID;
    *out_kind_str = "nothing";
    return true;
  }
  Token *k1 = peek(p, 0);
  if (tok_is(k1, "void")) {
    advance(p);
    *out_type = ENLNG_FFI_VOID;
    *out_kind_str = "nothing";
    return true;
  }
  if (tok_is(k1, "whole") && tok_is(peek(p, 1), "number")) {
    advance(p);
    advance(p);
    *out_type = ENLNG_FFI_I64;
    *out_kind_str = "whole number";
    return true;
  }
  if (tok_is(k1, "i64")) {
    advance(p);
    *out_type = ENLNG_FFI_I64;
    *out_kind_str = "whole number";
    return true;
  }
  if (tok_is(k1, "small") && tok_is(peek(p, 1), "number")) {
    advance(p);
    advance(p);
    *out_type = ENLNG_FFI_I32;
    *out_kind_str = "small number";
    return true;
  }
  if (tok_is(k1, "i32")) {
    advance(p);
    *out_type = ENLNG_FFI_I32;
    *out_kind_str = "small number";
    return true;
  }
  if (tok_is(k1, "small") && tok_is(peek(p, 1), "float")) {
    advance(p);
    advance(p);
    *out_type = ENLNG_FFI_F32;
    *out_kind_str = "small float";
    return true;
  }
  if (tok_is(k1, "f32")) {
    advance(p);
    *out_type = ENLNG_FFI_F32;
    *out_kind_str = "small float";
    return true;
  }
  if (tok_is(k1, "unsigned") && tok_is(peek(p, 1), "whole") &&
      tok_is(peek(p, 2), "number")) {
    advance(p);
    advance(p);
    advance(p);
    *out_type = ENLNG_FFI_U64;
    *out_kind_str = "unsigned whole number";
    return true;
  }
  if (tok_is(k1, "u64")) {
    advance(p);
    *out_type = ENLNG_FFI_U64;
    *out_kind_str = "unsigned whole number";
    return true;
  }
  if (tok_is(k1, "boolean") || tok_is(k1, "bool")) {
    advance(p);
    *out_type = ENLNG_FFI_BOOL;
    *out_kind_str = "boolean";
    return true;
  }
  if (tok_is(k1, "number") || tok_is(k1, "f64")) {
    advance(p);
    *out_type = ENLNG_FFI_F64;
    *out_kind_str = "number";
    return true;
  }
  if (tok_is(k1, "decimal")) {
    advance(p);
    *out_type = ENLNG_FFI_F64;
    *out_kind_str = "decimal";
    return true;
  }
  if (tok_is(k1, "text") || tok_is(k1, "cstr")) {
    advance(p);
    *out_type = ENLNG_FFI_CSTR;
    *out_kind_str = "text";
    return true;
  }
  if (tok_is(k1, "pointer") || tok_is(k1, "ptr")) {
    advance(p);
    *out_type = ENLNG_FFI_PTR;
    *out_kind_str = "pointer";
    return true;
  }
  return false;
}

/* Parse a C FFI function after `from` has been matched. */
static ASTNode *parse_ffi_function(Parser *p, char *name, ParamList *pl,
                                   int line) {
  if (pl->has_defaults) {
    set_error(p, "C library functions cannot have default values.", line);
    free(name);
    for (int i = 0; i < pl->count; i++)
      free(pl->names[i]);
    free(pl->names);
    free(pl->defaults);
    return NULL;
  }

  Token *lib_tok = peek(p, 0);
  if (!match(p, ENLNG_TOKEN_STRING_LITERAL) || !lib_tok->text ||
      !lib_tok->text[0]) {
    set_error(p, "Expected a library name string after 'from'.", lib_tok->line);
    free(name);
    for (int i = 0; i < pl->count; i++)
      free(pl->names[i]);
    free(pl->names);
    free(pl->defaults);
    return NULL;
  }
  char *ffi_lib = enlng_strdup(lib_tok->text);

  char *ffi_sym = NULL;
  if (match(p, ENLNG_TOKEN_AS)) {
    Token *sym_tok = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_STRING_LITERAL) || !sym_tok->text ||
        !sym_tok->text[0]) {
      set_error(p, "Expected a C symbol name string after 'as'.",
                sym_tok->line);
      free(ffi_lib);
      free(name);
      for (int i = 0; i < pl->count; i++)
        free(pl->names[i]);
      free(pl->names);
      free(pl->defaults);
      return NULL;
    }
    ffi_sym = enlng_strdup(sym_tok->text);
  } else {
    ffi_sym = enlng_strdup(name);
  }

  if (!match(p, ENLNG_TOKEN_COLON)) {
    set_error(p, "Expected ':' before C library function signature block.",
              peek(p, 0)->line);
    free(ffi_lib);
    free(ffi_sym);
    free(name);
    for (int i = 0; i < pl->count; i++)
      free(pl->names[i]);
    free(pl->names);
    free(pl->defaults);
    return NULL;
  }
  if (!check(p, ENLNG_TOKEN_NEWLINE)) {
    set_error(p,
              "Expected a newline and indented signature block after ':' in C "
              "library function.",
              peek(p, 0)->line);
    free(ffi_lib);
    free(ffi_sym);
    free(name);
    for (int i = 0; i < pl->count; i++)
      free(pl->names[i]);
    free(pl->names);
    free(pl->defaults);
    return NULL;
  }
  skip_newlines(p);
  if (!match(p, ENLNG_TOKEN_INDENT)) {
    set_error(p, "Expected an indented signature block for C library function.",
              peek(p, 0)->line);
    free(ffi_lib);
    free(ffi_sym);
    free(name);
    for (int i = 0; i < pl->count; i++)
      free(pl->names[i]);
    free(pl->names);
    free(pl->defaults);
    return NULL;
  }

  uint8_t *arg_types =
      pl->count > 0 ? (uint8_t *)calloc((size_t)pl->count, sizeof(uint8_t))
                    : NULL;
  bool *checked =
      pl->count > 0 ? (bool *)calloc((size_t)pl->count, sizeof(bool)) : NULL;
  ASTNode **body_stmts =
      pl->count > 0 ? (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)pl->count)
                    : NULL;
  int body_count = 0;
  uint8_t ret_type = ENLNG_FFI_VOID;
  bool has_give = false;

  while (!check(p, ENLNG_TOKEN_DEDENT) && !check(p, ENLNG_TOKEN_EOF) &&
         !p->has_error) {
    skip_newlines(p);
    if (check(p, ENLNG_TOKEN_DEDENT) || check(p, ENLNG_TOKEN_EOF))
      break;
    Token *lt = peek(p, 0);
    if (tok_is(lt, "check")) {
      advance(p);
      Token *pt = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        set_error(p,
                  "Expected parameter name after 'check' in C library function.",
                  pt->line);
        break;
      }
      int idx = -1;
      for (int i = 0; i < pl->count; i++) {
        if (strcmp(pl->names[i], pt->text) == 0) {
          idx = i;
          break;
        }
      }
      if (idx < 0) {
        char err[300];
        snprintf(err, sizeof(err),
                 "Unknown parameter '%s' in C library function '%s'.",
                 pt->text, name);
        set_error(p, err, pt->line);
        break;
      }
      if (checked[idx]) {
        char err[300];
        snprintf(err, sizeof(err),
                 "Duplicate check for parameter '%s' in C library function '%s'.",
                 pt->text, name);
        set_error(p, err, pt->line);
        break;
      }
      if (!match(p, ENLNG_TOKEN_EQ)) {
        set_error(p,
                  "Expected 'is' after parameter name in C library function "
                  "check.",
                  peek(p, 0)->line);
        break;
      }
      uint8_t ftype = 0;
      const char *kind_str = NULL;
      if (!parse_ffi_kind(p, &ftype, &kind_str) || ftype == ENLNG_FFI_VOID) {
        set_error(p,
                  "Expected a C type ('whole number'/'i64', 'small number'/'i32', "
                  "'number'/'decimal'/'f64', 'small float'/'f32', "
                  "'unsigned whole number'/'u64', 'boolean'/'bool', "
                  "'text'/'cstr', or 'pointer'/'ptr').",
                  peek(p, 0)->line);
        break;
      }
      if (!check(p, ENLNG_TOKEN_NEWLINE) && !check(p, ENLNG_TOKEN_DEDENT) &&
          !check(p, ENLNG_TOKEN_EOF)) {
        set_error(p,
                  "Unexpected extra tokens on 'check' line in C library "
                  "function.",
                  peek(p, 0)->line);
        break;
      }
      checked[idx] = true;
      arg_types[idx] = ftype;

      ASTNode *w = ast_new(AST_WHEN, lt->line);
      ASTNode *f = ast_new(AST_FAIL, lt->line);
      ASTNode *cond = call2("is_kind", var_node(pl->names[idx], lt->line),
                            str_node(kind_str, lt->line), lt->line);
      w->as.when_stmt.condition = not_node(cond, lt->line);
      f->as.fail_stmt.message =
          str_node("C library function argument has the wrong kind.", lt->line);
      w->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *));
      w->as.when_stmt.then_body[0] = f;
      w->as.when_stmt.then_count = 1;
      body_stmts[body_count++] = w;
    } else if (match(p, ENLNG_TOKEN_GIVE)) {
      if (has_give) {
        set_error(p, "C library function can only have one 'give' declaration.",
                  lt->line);
        break;
      }
      has_give = true;
      {
        uint8_t rtype = 0;
        const char *rkind = NULL;
        if (!parse_ffi_kind(p, &rtype, &rkind)) {
          set_error(p,
                    "Expected a C return type ('whole number'/'i64', "
                    "'small number'/'i32', 'number'/'decimal'/'f64', "
                    "'small float'/'f32', 'unsigned whole number'/'u64', "
                    "'boolean'/'bool', 'text'/'cstr', 'pointer'/'ptr', "
                    "'nothing', or 'void') after 'give'.",
                    peek(p, 0)->line);
          break;
        }
        ret_type = rtype;
      }
      if (!check(p, ENLNG_TOKEN_NEWLINE) && !check(p, ENLNG_TOKEN_DEDENT) &&
          !check(p, ENLNG_TOKEN_EOF)) {
        set_error(p,
                  "Unexpected extra tokens on 'give' line in C library "
                  "function.",
                  peek(p, 0)->line);
        break;
      }
    } else {
      set_error(p,
                "Only 'check that <param> is a <kind>' and 'give a <kind>' "
                "(or 'give nothing') are allowed in a C library function block.",
                lt->line);
      break;
    }
    skip_newlines(p);
  }

  match(p, ENLNG_TOKEN_DEDENT);

  if (!p->has_error) {
    for (int i = 0; i < pl->count; i++) {
      if (!checked[i]) {
        char err[300];
        snprintf(err, sizeof(err),
                 "C library function '%s' is missing a 'check that %s is ...' "
                 "type declaration.",
                 name, pl->names[i]);
        set_error(p, err, line);
        break;
      }
    }
  }

  free(checked);
  if (p->has_error) {
    free(ffi_lib);
    free(ffi_sym);
    free(arg_types);
    free(body_stmts);
    free(name);
    for (int i = 0; i < pl->count; i++)
      free(pl->names[i]);
    free(pl->names);
    free(pl->defaults);
    return NULL;
  }

  ASTNode *n = ast_new(AST_FUNCTION, line);
  n->as.func_def.name = name;
  n->as.func_def.is_ffi = true;
  n->as.func_def.ffi_lib = ffi_lib;
  n->as.func_def.ffi_sym = ffi_sym;
  n->as.func_def.ffi_arg_types = arg_types;
  n->as.func_def.ffi_ret_type = ret_type;
  n->as.func_def.body = body_stmts;
  n->as.func_def.body_count = body_count;
  apply_params(n, pl);
  return n;
}

static ASTNode *parse_statement_inner(Parser *p) {
  skip_newlines(p);
  Token *t = peek(p, 0);

  /* contract / interface Name: method signatures */
  if (oop_starts_contract(p))
    return parse_contract_def(p);

  /* class Name [inherits from A, B]: fields and methods */
  if (oop_starts_class(p))
    return parse_class_def(p);

  /* global total, count: inside a function, `total = ...` then changes the
     name made at the top of the program instead of making a new one */
  if (t->type == ENLNG_TOKEN_IDENTIFIER && strcmp(t->text, "global") == 0 &&
      peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER) {
    advance(p);
    ASTNode *g = ast_new(AST_GLOBAL, t->line);
    int cap = 4;
    g->as.global_stmt.names = (char **)malloc(sizeof(char *) * cap);
    do {
      Token *nt = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        name_error(p, "Expected a name after 'global'", t->line);
        return g;
      }
      if (g->as.global_stmt.count >= cap) {
        cap *= 2;
        g->as.global_stmt.names =
            (char **)realloc(g->as.global_stmt.names, sizeof(char *) * cap);
      }
      g->as.global_stmt.names[g->as.global_stmt.count++] = enlng_strdup(nt->text);
    } while (match(p, ENLNG_TOKEN_COMMA));
    return g;
  }

  /* run together: each line runs at the same time; the names its lines
     remember are there once all of them are done */
  if (tok_is(t, "run") && tok_is(peek(p, 1), "together") &&
      peek(p, 2)->type == ENLNG_TOKEN_COLON) {
    advance(p);
    advance(p);
    ASTNode **body = NULL;
    int count = 0;
    g_want_groups = true;
    parse_block(p, &body, &count);
    int *groups = g_last_groups;
    g_last_groups = NULL;
    if (p->has_error || !groups)
      return NULL;
    char *rt = hidden_name("together");
    int nlines = count ? groups[count - 1] + 1 : 0;
    ASTNode *list = ast_new(AST_EXPR_LIST_LITERAL, t->line);
    list->as.list_literal.elements = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(nlines ? nlines : 1));
    list->as.list_literal.count = 0;
    for (int s = 0; s < count;) {
      int e = s;
      while (e < count && groups[e] == groups[s])
        e++;
      int line = body[s]->line, i = list->as.list_literal.count;
      ASTNode *fn = ast_new(AST_FUNCTION, line);
      fn->as.func_def.params = (char **)malloc(sizeof(char *));
      fn->as.func_def.param_count = 0;
      fn->as.func_def.body = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(e - s + 1));
      fn->as.func_def.body_count = 0;
      ASTNode *names = ast_new(AST_EXPR_LIST_LITERAL, line);
      names->as.list_literal.elements = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(e - s));
      names->as.list_literal.count = 0;
      TgRename rn = {(char **)malloc(sizeof(char *) * (size_t)(e - s)),
                      (char **)malloc(sizeof(char *) * (size_t)(e - s)), 0};
      for (int k = s; k < e; k++)
        if (body[k]->type == AST_DECLARATION) {
          rn.from[rn.n] = body[k]->as.decl.name;
          rn.to[rn.n++] = hidden_name(body[k]->as.decl.name);
        }
      for (int k = s; k < e; k++) {
        ASTNode *st = body[k];
        const char *user_name = st->type == AST_DECLARATION ? st->as.decl.name : NULL;
        tg_rename_slot(&body[k], &rn);
        fn->as.func_def.body[fn->as.func_def.body_count++] = st;
        if (!user_name)
          continue;
        /* the name is there after the block */
        int j = names->as.list_literal.count;
        names->as.list_literal.elements[names->as.list_literal.count++] = var_node(st->as.decl.name, line);
        ASTNode *part = call3("take_part", var_node(rt, line), int_node(i, line), str_node("", line), line);
        oop_queue_extra(decl_node(user_name,
                                  call3("take_part", part, int_node(j, line), str_node("", line), line),
                                  st->as.decl.is_frozen, line));
      }
      ASTNode *give = ast_new(AST_GIVE, line);
      give->as.give_stmt.expr = names;
      fn->as.func_def.body[fn->as.func_def.body_count++] = give;
      ASTNode *lam = ast_new(AST_EXPR_LAMBDA, line);
      lam->as.lambda_expr.fn = fn;
      list->as.list_literal.elements[list->as.list_literal.count++] = lam;
      s = e;
    }
    free(groups);
    return decl_node(rt, call1("run_together", list, t->line), false, t->line);
  }

  /* stop the program */
  if (t->type == ENLNG_TOKEN_STOP && tok_is(peek(p, 1), "program")) {
    advance(p);
    advance(p);
    return expr_stmt_node(oop_call_node("stop_program", NULL, 0, t->line), t->line);
  }

  /* check that total is 10 -- stops with a message when it does not hold */
  if (tok_is(t, "check") && !t->from_at) {
    Token *n1 = peek(p, 1);
    bool is_check_stmt = false;
    if (n1->type == ENLNG_TOKEN_LPAREN) {
      int close_off = 0;
      bool empty = false, has_comma = false;
      if (paren_call_info(p, 1, &close_off, &empty, &has_comma) &&
          !empty && !has_comma) {
        EnlngTokenType after = peek(p, close_off + 1)->type;
        if ((after != ENLNG_TOKEN_NEWLINE && after != ENLNG_TOKEN_DEDENT &&
             after != ENLNG_TOKEN_EOF) ||
            n1->col > t->col + 5) {
          is_check_stmt = true;
        }
      }
    } else if (n1->type != ENLNG_TOKEN_ASSIGN &&
               n1->type != ENLNG_TOKEN_INC_BY &&
               n1->type != ENLNG_TOKEN_DEC_BY &&
               n1->type != ENLNG_TOKEN_AS &&
               !(n1->type == ENLNG_TOKEN_LBRACKET && n1->col == t->col + 5) &&
               !(n1->type == ENLNG_TOKEN_DOT && n1->col == t->col + 5) &&
               n1->type != ENLNG_TOKEN_OF &&
               n1->type != ENLNG_TOKEN_AT &&
               n1->type != ENLNG_TOKEN_WITH &&
               n1->type != ENLNG_TOKEN_NEWLINE &&
               n1->type != ENLNG_TOKEN_DEDENT &&
               n1->type != ENLNG_TOKEN_EOF) {
      is_check_stmt = true;
    }
    if (is_check_stmt) {
      advance(p);
      ASTNode *cond = parse_expression(p);
      ASTNode *w = ast_new(AST_WHEN, t->line);
      ASTNode *f = ast_new(AST_FAIL, t->line);
      if (cond && cond->type == AST_EXPR_BINARY && cond->as.binary_expr.op == ENLNG_TOKEN_EQ) {
        /* keep both sides, so the message can say what came out */
        char *l = hidden_name("check_got");
        char *r = hidden_name("check_want");
        ASTNode *first = decl_node(l, cond->as.binary_expr.left, false, t->line);
        oop_queue_extra(decl_node(r, cond->as.binary_expr.right, false, t->line));
        w->as.when_stmt.condition =
            not_node(binary_node(ENLNG_TOKEN_EQ, var_node(l, t->line), var_node(r, t->line), t->line), t->line);
        ASTNode *msg = binary_node(ENLNG_TOKEN_ADD, str_node("Expected ", t->line),
                                   call1("to_text", var_node(r, t->line), t->line), t->line);
        msg = binary_node(ENLNG_TOKEN_ADD, msg, str_node(" but got ", t->line), t->line);
        msg = binary_node(ENLNG_TOKEN_ADD, msg, call1("to_text", var_node(l, t->line), t->line), t->line);
        f->as.fail_stmt.message = msg;
        w->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *));
        w->as.when_stmt.then_body[0] = f;
        w->as.when_stmt.then_count = 1;
        oop_queue_extra(w);
        return first;
      }
      w->as.when_stmt.condition = not_node(cond, t->line);
      f->as.fail_stmt.message = str_node("This check did not hold.", t->line);
      w->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *));
      w->as.when_stmt.then_body[0] = f;
      w->as.when_stmt.then_count = 1;
      return w;
    }
  }

  /* test "adding works": a named group of checks */
  if (tok_is(t, "test") && peek(p, 1)->type == ENLNG_TOKEN_STRING_LITERAL &&
      peek(p, 2)->type == ENLNG_TOKEN_COLON) {
    advance(p);
    const char *name = advance(p)->text;
    ASTNode *n = ast_new(AST_TRY, t->line);
    ASTNode **body = NULL;
    int count = 0;
    parse_block(p, &body, &count);
    if (p->has_error)
      return n;
    body = (ASTNode **)realloc(body, sizeof(ASTNode *) * (size_t)(count + 1));
    body[count++] = expr_stmt_node(
        call3("test_result", str_node(name, t->line), bool_node(true, t->line),
              str_node("", t->line), t->line), t->line);
    n->as.try_stmt.body = body;
    n->as.try_stmt.body_count = count;
    n->as.try_stmt.err_name = hidden_name("test_problem");
    n->as.try_stmt.handler = (ASTNode **)malloc(sizeof(ASTNode *));
    n->as.try_stmt.handler[0] = expr_stmt_node(
        call3("test_result", str_node(name, t->line), bool_node(false, t->line),
              var_node(n->as.try_stmt.err_name, t->line), t->line), t->line);
    n->as.try_stmt.handler_count = 1;
    return n;
  }

  /* write the data to "copy.png" / send "hello" to the client */
  if ((tok_is(t, "write") || tok_is(t, "send")) &&
      peek(p, 1)->type != ENLNG_TOKEN_ASSIGN && peek(p, 1)->type != ENLNG_TOKEN_AS &&
      peek(p, 1)->type != ENLNG_TOKEN_LPAREN && has_token_on_line(p, ENLNG_TOKEN_TO)) {
    advance(p);
    ASTNode *what = parse_or_expr(p);
    if (!match(p, ENLNG_TOKEN_TO)) {
      set_error(p, t->text[0] == 'w' ? "Expected 'to' and a file name, as in: write the data to \"copy.png\""
                                     : "Expected 'to' and a connection, as in: send \"hello\" to the client",
                t->line);
      return NULL;
    }
    ASTNode *where = parse_or_expr(p);
    return expr_stmt_node(t->text[0] == 'w' ? call2("write_data", what, where, t->line)
                                            : call2("net_send", what, where, t->line),
                          t->line);
  }

  /* close the client */
  if (tok_is(t, "close") && (peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER) &&
      (peek(p, 2)->type == ENLNG_TOKEN_NEWLINE || peek(p, 2)->type == ENLNG_TOKEN_EOF ||
       peek(p, 2)->type == ENLNG_TOKEN_DEDENT)) {
    advance(p);
    return expr_stmt_node(call1("net_close", var_node(advance(p)->text, t->line), t->line), t->line);
  }

  /* serve answer on port 8080 */
  if (tok_is(t, "serve") && peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER &&
      peek(p, 2)->type == ENLNG_TOKEN_ON && tok_is(peek(p, 3), "port")) {
    advance(p);
    const char *fn = advance(p)->text;
    advance(p);
    advance(p);
    return expr_stmt_node(call2("serve", var_node(fn, t->line), parse_additive(p), t->line), t->line);
  }

  /* call m on obj / tell obj to m / ask obj to m, as a statement */
  if (oop_starts_call(p)) {
    ASTNode *e = ast_new(AST_EXPR_STMT, t->line);
    e->as.expr_stmt.expr = parse_oop_call(p);
    return e;
  }

  /* defer <stmt> / defer: block / always do: block */
  if (match(p, ENLNG_TOKEN_DEFER)) {
    ASTNode *n = ast_new(AST_DEFER, t->line);
    if (check(p, ENLNG_TOKEN_COLON)) {
      parse_block(p, &n->as.defer_stmt.body, &n->as.defer_stmt.body_count);
    } else if (check(p, ENLNG_TOKEN_NEWLINE) || check(p, ENLNG_TOKEN_EOF) ||
               check(p, ENLNG_TOKEN_DEDENT)) {
      set_error(p, "Expected ':' or a statement after 'defer'", t->line);
      return NULL;
    } else {
      int saved_nextra = g_nextra;
      ASTNode *one = parse_statement(p);
      int extra = g_nextra - saved_nextra;
      int cnt = (one ? 1 : 0) + (extra > 0 ? extra : 0);
      n->as.defer_stmt.body = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(cnt > 0 ? cnt : 1));
      int bi = 0;
      if (one)
        n->as.defer_stmt.body[bi++] = one;
      for (int e = 0; e < extra; e++)
        n->as.defer_stmt.body[bi++] = g_extra[saved_nextra + e];
      n->as.defer_stmt.body_count = bi;
      g_nextra = saved_nextra;
    }
    return n;
  }
  if (tok_is(t, "always") && tok_is(peek(p, 1), "do") &&
      peek(p, 2)->type == ENLNG_TOKEN_COLON) {
    advance(p); /* always */
    advance(p); /* do */
    ASTNode *n = ast_new(AST_DEFER, t->line);
    parse_block(p, &n->as.defer_stmt.body, &n->as.defer_stmt.body_count);
    return n;
  }

  /* 0. Module Import: use "filename.enlng" / import "filename.enlng" */
  if (match(p, ENLNG_TOKEN_USE)) {
    Token *file_tok = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_STRING_LITERAL)) {
      set_error(p, "Expected string literal path after 'use'", t->line);
      return NULL;
    }
    ASTNode *n = ast_new(AST_USE, t->line);
    n->as.use_stmt.filename = enlng_strdup(file_tok->text);
    if (match(p, ENLNG_TOKEN_AS)) {
      Token *at = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        name_error(p, "Expected a name after 'as', as in: use \"tools.enlng\" as tools",
                   t->line);
        return NULL;
      }
      n->as.use_stmt.alias = enlng_strdup(at->text);
    }
    return n;
  }

  /* 1. Declarations: remember x as 10 / freeze PI as 3.14 */
  if (check(p, ENLNG_TOKEN_REMEMBER) || check(p, ENLNG_TOKEN_FREEZE)) {
    bool is_frozen = (t->type == ENLNG_TOKEN_FREEZE);
    advance(p);

    bool first_rest = match_ellipsis(p) || match(p, ENLNG_TOKEN_MUL);
    Token *id_tok = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      name_error(p, "Expected variable name after remember/freeze", t->line);
      return NULL;
    }
    char *name = enlng_strdup(id_tok->text);

    /* remember the name and the age from the person / remember first, ...rest from xs */
    if (first_rest ||
        ((check(p, ENLNG_TOKEN_AND) || check(p, ENLNG_TOKEN_COMMA)) &&
         (peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER ||
          peek(p, 1)->type == ENLNG_TOKEN_MUL ||
          (peek(p, 1)->type == ENLNG_TOKEN_DOT && peek(p, 2)->type == ENLNG_TOKEN_DOT &&
           peek(p, 3)->type == ENLNG_TOKEN_DOT)))) {
      int cap = 4, count = 1;
      char **names = (char **)malloc(sizeof(char *) * cap);
      bool *is_rest = (bool *)calloc((size_t)cap, sizeof(bool));
      int rest_idx = first_rest ? 0 : -1;
      names[0] = name;
      is_rest[0] = first_rest;
      while ((check(p, ENLNG_TOKEN_AND) || check(p, ENLNG_TOKEN_COMMA))) {
        bool nxt_is_rest = (peek(p, 1)->type == ENLNG_TOKEN_MUL ||
                            (peek(p, 1)->type == ENLNG_TOKEN_DOT &&
                             peek(p, 2)->type == ENLNG_TOKEN_DOT &&
                             peek(p, 3)->type == ENLNG_TOKEN_DOT));
        if (!nxt_is_rest && peek(p, 1)->type != ENLNG_TOKEN_IDENTIFIER)
          break;
        advance(p); /* and / , */
        bool ir = match_ellipsis(p) || match(p, ENLNG_TOKEN_MUL);
        Token *nt = peek(p, 0);
        if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
          name_error(p, "Expected variable name in destructuring", t->line);
          return NULL;
        }
        if (ir) {
          if (rest_idx >= 0) {
            set_error(p, "At most one rest (...rest / *rest) name is allowed in destructuring.", t->line);
            return NULL;
          }
          rest_idx = count;
        }
        if (count >= cap) {
          cap *= 2;
          names = (char **)realloc(names, sizeof(char *) * cap);
          is_rest = (bool *)realloc(is_rest, sizeof(bool) * cap);
        }
        names[count] = enlng_strdup(nt->text);
        is_rest[count] = ir;
        count++;
      }
      if (!match(p, ENLNG_TOKEN_FROM) && !match(p, ENLNG_TOKEN_AS) &&
          !match(p, ENLNG_TOKEN_ASSIGN)) {
        set_error(p, "Expected 'from' and a list or map, as in: remember name and age from person",
                  t->line);
        return NULL;
      }
      char *whole = hidden_name("parts");
      ASTNode *first = decl_node(whole, parse_expression(p), false, t->line);
      if (rest_idx < 0) {
        for (int i = 0; i < count; i++)
          oop_queue_extra(decl_node(names[i],
                                    call3("take_part", var_node(whole, t->line),
                                          int_node(i, t->line), str_node(names[i], t->line), t->line),
                                    is_frozen, t->line));
      } else {
        int before_cnt = rest_idx;
        int after_cnt = count - 1 - rest_idx;
        int need_min = before_cnt + after_cnt;
        ASTNode *chk = ast_new(AST_WHEN, t->line);
        chk->as.when_stmt.condition = binary_node(
            ENLNG_TOKEN_OR,
            not_node(call2("is_kind", var_node(whole, t->line), str_node("list", t->line), t->line), t->line),
            binary_node(ENLNG_TOKEN_LT, call1("len", var_node(whole, t->line), t->line),
                        int_node(need_min, t->line), t->line),
            t->line);
        ASTNode *f = ast_new(AST_FAIL, t->line);
        f->as.fail_stmt.message = str_node("List does not have enough items for rest destructuring.", t->line);
        chk->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *));
        chk->as.when_stmt.then_body[0] = f;
        chk->as.when_stmt.then_count = 1;
        oop_queue_extra(chk);
        for (int i = 0; i < before_cnt; i++) {
          oop_queue_extra(decl_node(names[i],
                                    call3("take_part", var_node(whole, t->line),
                                          int_node(i, t->line), str_node(names[i], t->line), t->line),
                                    is_frozen, t->line));
        }
        ASTNode **sargs = (ASTNode **)malloc(sizeof(ASTNode *) * 3);
        sargs[0] = var_node(whole, t->line);
        sargs[1] = int_node(before_cnt, t->line);
        sargs[2] = after_cnt > 0
                       ? binary_node(ENLNG_TOKEN_SUB,
                                     call1("len", var_node(whole, t->line), t->line),
                                     int_node(after_cnt, t->line), t->line)
                       : ast_new(AST_EXPR_LITERAL_NULL, t->line);
        oop_queue_extra(decl_node(names[rest_idx], slc_call(sargs, t->line), is_frozen, t->line));
        for (int j = 0; j < after_cnt; j++) {
          ASTNode *idx = ast_new(AST_EXPR_INDEX, t->line);
          idx->as.index_expr.arr_name = enlng_strdup(whole);
          idx->as.index_expr.index_expr = int_node(-(after_cnt - j), t->line);
          oop_queue_extra(decl_node(names[rest_idx + 1 + j], idx, is_frozen, t->line));
        }
      }
      free(is_rest);
      return first;
    }

    char *decl_type = NULL;
    if (match(p, ENLNG_TOKEN_COLON))
      decl_type = parse_type_expr(p, t->line);

    if (!match(p, ENLNG_TOKEN_AS) && !match(p, ENLNG_TOKEN_ASSIGN)) {
      set_error(p, "Expected 'as' or '=' in declaration", t->line);
    }

    ASTNode *init_expr = parse_expression(p);
    ASTNode *n = ast_new(AST_DECLARATION, t->line);
    n->as.decl.name = name;
    n->as.decl.is_frozen = is_frozen;
    n->as.decl.type_ann = decl_type;
    n->as.decl.init_expr = init_expr;
    return n;
  }

  /* 2. Variable Assignment: change x to 20 */
  if (match(p, ENLNG_TOKEN_CHANGE)) {
    Token *id_tok = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      name_error(p, "Expected variable name after 'change'", t->line);
      return NULL;
    }
    char *name = enlng_strdup(id_tok->text);
    if (match(p, ENLNG_TOKEN_OF)) {
      Token *obj_tok = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER) && !match(p, ENLNG_TOKEN_PAIR)) {
        set_error(p, "Expected object name after 'of' in change", t->line);
        return NULL;
      }
      char *obj_name = enlng_strdup(obj_tok->text);
      if (!match(p, ENLNG_TOKEN_TO) && !match(p, ENLNG_TOKEN_ASSIGN)) {
        set_error(p, "Expected 'to' or '=' after object in change", t->line);
      }
      ASTNode *val_expr = parse_expression(p);
      ASTNode *n = ast_new(AST_INDEX_MUTATION, t->line);
      n->as.index_mutation.arr_name = obj_name;
      ASTNode *key_node = ast_new(AST_EXPR_LITERAL_STRING, t->line);
      key_node->as.literal.string_val = name;
      n->as.index_mutation.index_expr = key_node;
      n->as.index_mutation.op = ENLNG_TOKEN_ASSIGN;
      n->as.index_mutation.val_expr = val_expr;
      return n;
    }
    if (match(p, ENLNG_TOKEN_AT)) {
      ASTNode *idx = parse_primary(p);
      if (!match(p, ENLNG_TOKEN_TO) && !match(p, ENLNG_TOKEN_ASSIGN)) {
        set_error(p, "Expected 'to' or '=' after index in change", t->line);
      }
      ASTNode *val_expr = parse_expression(p);
      ASTNode *n = ast_new(AST_INDEX_MUTATION, t->line);
      n->as.index_mutation.arr_name = name;
      n->as.index_mutation.index_expr = idx;
      n->as.index_mutation.op = ENLNG_TOKEN_ASSIGN;
      n->as.index_mutation.val_expr = val_expr;
      return n;
    }
    if (!match(p, ENLNG_TOKEN_TO) && !match(p, ENLNG_TOKEN_ASSIGN)) {
      set_error(p, "Expected 'to' or '=' after variable name in change",
                t->line);
    }
    ASTNode *val_expr = parse_expression(p);
    ASTNode *n = ast_new(AST_MUTATION, t->line);
    n->as.mutation.name = name;
    n->as.mutation.op = ENLNG_TOKEN_ASSIGN;
    n->as.mutation.val_expr = val_expr;
    return n;
  }

  /* try: block, then 1+ `on error [Type [or Type2]] [as name]:` blocks. */
  if (t->type == ENLNG_TOKEN_IDENTIFIER && t->text &&
      strcmp(t->text, "try") == 0 && peek(p, 1)->type == ENLNG_TOKEN_COLON) {
    advance(p); /* try */
    ASTNode **try_body = NULL;
    int try_count = 0;
    parse_block(p, &try_body, &try_count);
    typedef struct {
      char **types;
      int ntypes;
      char *err_name;
      ASTNode **body;
      int body_count;
      int line;
    } OnErrClause;
    OnErrClause *clauses = NULL;
    int nclauses = 0, cap_cl = 0;
    for (;;) {
      skip_newlines(p);
      Token *on_tok = peek(p, 0);
      Token *err_tok = peek(p, 1);
      if (on_tok->type != ENLNG_TOKEN_ON ||
          err_tok->type != ENLNG_TOKEN_IDENTIFIER || !err_tok->text ||
          strcmp(err_tok->text, "error") != 0)
        break;
      if (nclauses >= cap_cl) {
        cap_cl = cap_cl ? cap_cl * 2 : 4;
        clauses = (OnErrClause *)realloc(clauses, sizeof(OnErrClause) * (size_t)cap_cl);
      }
      OnErrClause *cl = &clauses[nclauses++];
      memset(cl, 0, sizeof(OnErrClause));
      cl->line = on_tok->line;
      advance(p); /* on */
      advance(p); /* error */
      if (check(p, ENLNG_TOKEN_IDENTIFIER)) {
        int tcap = 4;
        cl->types = (char **)malloc(sizeof(char *) * (size_t)tcap);
        do {
          Token *tt = peek(p, 0);
          if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
            name_error(p, "Expected an error type name after 'on error'", cl->line);
            return NULL;
          }
          if (cl->ntypes >= tcap) {
            tcap *= 2;
            cl->types = (char **)realloc(cl->types, sizeof(char *) * (size_t)tcap);
          }
          cl->types[cl->ntypes++] = enlng_strdup(tt->text);
          /* Expand inheritance subclasses if tt is a declared class */
          int base_ci = oop_find_class(tt->text);
          if (base_ci >= 0) {
            for (int ci = 0; ci < g_ncls; ci++) {
              bool is_sub = false;
              for (int m = 0; m < g_cls[ci].nmro; m++)
                if (g_cls[ci].mro[m] == base_ci)
                  is_sub = true;
              if (is_sub) {
                if (cl->ntypes >= tcap) {
                  tcap *= 2;
                  cl->types = (char **)realloc(cl->types, sizeof(char *) * (size_t)tcap);
                }
                cl->types[cl->ntypes++] = enlng_strdup(g_cls[ci].name);
              }
            }
          }
        } while (match(p, ENLNG_TOKEN_OR) || match(p, ENLNG_TOKEN_COMMA));
      }
      cl->err_name = enlng_strdup("error");
      if (match(p, ENLNG_TOKEN_AS)) {
        Token *name_tok = peek(p, 0);
        if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
          name_error(p, "Expected a name after 'on error as'", cl->line);
          return NULL;
        }
        free(cl->err_name);
        cl->err_name = enlng_strdup(name_tok->text);
      }
      parse_block(p, &cl->body, &cl->body_count);
    }
    if (nclauses == 0) {
      set_error(p, "A 'try' block needs an 'on error:' block right after it, for example:  on error as problem:",
                t->line);
      return NULL;
    }
    ASTNode *n = ast_new(AST_TRY, t->line);
    n->as.try_stmt.body = try_body;
    n->as.try_stmt.body_count = try_count;
    if (nclauses == 1 && clauses[0].ntypes == 0) {
      n->as.try_stmt.err_name = clauses[0].err_name;
      n->as.try_stmt.handler = clauses[0].body;
      n->as.try_stmt.handler_count = clauses[0].body_count;
      free(clauses);
      return n;
    }
    char *em = hidden_name("err_msg");
    char *et = hidden_name("err_type");
    n->as.try_stmt.err_name = em;
    ASTNode *tail = NULL;
    bool has_catchall = false;
    for (int i = nclauses - 1; i >= 0; i--) {
      OnErrClause *cl = &clauses[i];
      ASTNode **cb = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(cl->body_count + 1));
      cb[0] = decl_node(cl->err_name, var_node(em, cl->line), false, cl->line);
      for (int k = 0; k < cl->body_count; k++)
        cb[1 + k] = cl->body[k];
      if (cl->ntypes == 0) {
        has_catchall = true;
        ASTNode *w = ast_new(AST_WHEN, cl->line);
        w->as.when_stmt.condition = bool_node(true, cl->line);
        w->as.when_stmt.then_body = cb;
        w->as.when_stmt.then_count = cl->body_count + 1;
        tail = w;
      } else {
        ASTNode *cond = NULL;
        for (int j = 0; j < cl->ntypes; j++) {
          ASTNode *eq = binary_node(ENLNG_TOKEN_EQ, var_node(et, cl->line),
                                    str_node(cl->types[j], cl->line), cl->line);
          cond = cond ? binary_node(ENLNG_TOKEN_OR, cond, eq, cl->line) : eq;
        }
        ASTNode *w = ast_new(AST_WHEN, cl->line);
        w->as.when_stmt.condition = cond;
        w->as.when_stmt.then_body = cb;
        w->as.when_stmt.then_count = cl->body_count + 1;
        if (tail) {
          w->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *));
          w->as.when_stmt.else_body[0] = tail;
          w->as.when_stmt.else_count = 1;
        } else if (!has_catchall) {
          w->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *));
          w->as.when_stmt.else_body[0] = expr_stmt_node(
              call2_bi("__rethrow", var_node(et, cl->line), var_node(em, cl->line), cl->line),
              cl->line);
          w->as.when_stmt.else_count = 1;
        }
        tail = w;
      }
      free(cl->types);
    }
    n->as.try_stmt.handler = (ASTNode **)malloc(sizeof(ASTNode *) * 2);
    n->as.try_stmt.handler[0] = decl_node(et, oop_call_node("error_type", NULL, 0, t->line), false, t->line);
    n->as.try_stmt.handler[1] = tail;
    n->as.try_stmt.handler_count = 2;
    free(clauses);
    return n;
  }

  /* yield / produce <expr>: emit value from a generator */
  if ((tok_is(t, "yield") || tok_is(t, "produce")) && !t->from_at &&
      peek(p, 1)->type != ENLNG_TOKEN_ASSIGN &&
      peek(p, 1)->type != ENLNG_TOKEN_INC_BY &&
      peek(p, 1)->type != ENLNG_TOKEN_DEC_BY &&
      peek(p, 1)->type != ENLNG_TOKEN_AS &&
      peek(p, 1)->type != ENLNG_TOKEN_DOT &&
      peek(p, 1)->type != ENLNG_TOKEN_LBRACKET) {
    bool is_call = (peek(p, 1)->type == ENLNG_TOKEN_LPAREN &&
                    peek(p, 1)->col == t->col + (int)strlen(t->text));
    if (!is_call) {
      advance(p);
      ASTNode *yn = ast_new(AST_YIELD, t->line);
      if (!check(p, ENLNG_TOKEN_NEWLINE) && !check(p, ENLNG_TOKEN_DEDENT) &&
          !check(p, ENLNG_TOKEN_EOF)) {
        yn->as.yield_stmt.expr = parse_expression(p);
      }
      return yn;
    }
  }

  /* fail "message" / fail Type("msg") / fail Type with "msg" / fail "msg" as Type */
  if (t->type == ENLNG_TOKEN_IDENTIFIER && !t->from_at && t->text &&
      strcmp(t->text, "fail") == 0) {
    Token *n1 = peek(p, 1);
    bool is_fail_stmt = false;
    if (n1->type == ENLNG_TOKEN_STRING_LITERAL ||
        n1->type == ENLNG_TOKEN_IDENTIFIER ||
        n1->type == ENLNG_TOKEN_INT_LITERAL ||
        n1->type == ENLNG_TOKEN_FLOAT_LITERAL ||
        n1->type == ENLNG_TOKEN_BOOL_LITERAL ||
        n1->type == ENLNG_TOKEN_NULL) {
      is_fail_stmt = true;
    } else if (n1->type == ENLNG_TOKEN_LPAREN) {
      if (is_fstring_lparen(p, 1)) {
        is_fail_stmt = true;
      } else {
        int close_off = 0;
        bool empty = false, has_comma = false;
        if (paren_call_info(p, 1, &close_off, &empty, &has_comma) &&
            !empty && !has_comma && n1->col > t->col + 4) {
          is_fail_stmt = true;
        }
      }
    }
    if (is_fail_stmt) {
      advance(p); /* fail */
      Token *t1 = peek(p, 0);
      if (t1->type == ENLNG_TOKEN_IDENTIFIER && t1->text &&
          ((t1->text[0] >= 'A' && t1->text[0] <= 'Z') || oop_find_class(t1->text) >= 0) &&
          (peek(p, 1)->type == ENLNG_TOKEN_LPAREN || peek(p, 1)->type == ENLNG_TOKEN_WITH)) {
        char *etype = enlng_strdup(advance(p)->text);
        ASTNode *msg = NULL;
        if (match(p, ENLNG_TOKEN_LPAREN)) {
          if (!check(p, ENLNG_TOKEN_RPAREN))
            msg = parse_expression(p);
          if (!match(p, ENLNG_TOKEN_RPAREN))
            set_error(p, "Expected ')' after error message in fail", t->line);
        } else if (match(p, ENLNG_TOKEN_WITH)) {
          msg = parse_expression(p);
        }
        if (!msg)
          msg = str_node(etype, t->line);
        return expr_stmt_node(call2_bi("__fail_typed", str_node(etype, t->line), msg, t->line), t->line);
      }
      ASTNode *expr = parse_expression(p);
      if (match(p, ENLNG_TOKEN_AS) && peek(p, 0)->type == ENLNG_TOKEN_IDENTIFIER) {
        char *etype = enlng_strdup(advance(p)->text);
        return expr_stmt_node(call2_bi("__fail_typed", str_node(etype, t->line), expr, t->line), t->line);
      }
      ASTNode *n = ast_new(AST_FAIL, t->line);
      n->as.fail_stmt.message = expr;
      return n;
    }
  }

  /* when the color is:
         "red": show "stop"
         "green" or "blue": show "go"
         otherwise: show "wait"            */
  if (check(p, ENLNG_TOKEN_WHEN)) {
    int k = 1;
    while (peek(p, k)->type != ENLNG_TOKEN_COLON && peek(p, k)->type != ENLNG_TOKEN_NEWLINE &&
           peek(p, k)->type != ENLNG_TOKEN_EOF)
      k++;
    if (peek(p, k)->type == ENLNG_TOKEN_COLON && k >= 3 &&
        peek(p, k - 1)->type == ENLNG_TOKEN_EQ && peek(p, k + 1)->type == ENLNG_TOKEN_NEWLINE)
      return parse_choose_by_value(p);
  }

  /* 3. Conditionals: when cond: block [otherwise: block] */
  if (match(p, ENLNG_TOKEN_WHEN)) {
    ASTNode *cond = parse_expression(p);
    ASTNode *n = ast_new(AST_WHEN, t->line);
    n->as.when_stmt.condition = cond;
    parse_block(p, &n->as.when_stmt.then_body, &n->as.when_stmt.then_count);

    skip_newlines(p);
    if (match(p, ENLNG_TOKEN_OTHERWISE)) {
      if (check(p, ENLNG_TOKEN_WHEN)) {
        ASTNode *nested_when = parse_statement(p);
        if (nested_when) {
          n->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *));
          n->as.when_stmt.else_body[0] = nested_when;
          n->as.when_stmt.else_count = 1;
        }
      } else {
        parse_block(p, &n->as.when_stmt.else_body, &n->as.when_stmt.else_count);
      }
    }
    return n;
  }

  /* 4. Loops: for each pair in list / for item in list: block */
  if (match(p, ENLNG_TOKEN_FOR)) {
    bool has_each = match(p, ENLNG_TOKEN_EACH);

    if (has_each && match(p, ENLNG_TOKEN_PAIR)) {
      /* for each pair in <expr>: */
      char *pair_name = enlng_strdup("pair");
      if (match(p, ENLNG_TOKEN_LPAREN)) {
        /* optional (a, b) notation */
        while (!match(p, ENLNG_TOKEN_RPAREN) && !check(p, ENLNG_TOKEN_EOF))
          advance(p);
      }
      if (!match(p, ENLNG_TOKEN_IN)) {
        set_error(p, "Expected 'in' after 'pair'", t->line);
      }
      ASTNode *list_expr = parse_expression(p);
      char *list_name = NULL;
      if (list_expr && list_expr->type == AST_EXPR_VARIABLE) {
        list_name = enlng_strdup(list_expr->as.variable.name);
      }

      ASTNode *n = ast_new(AST_FOR_PAIR, t->line);
      n->as.for_pair.pair_name = pair_name;
      n->as.for_pair.list_name = list_name ? list_name : enlng_strdup("_pair_list");
      parse_block(p, &n->as.for_pair.body, &n->as.for_pair.body_count);
      return n;
    }

    Token *var_tok = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      name_error(p, "Expected variable name after 'for'", t->line);
      return NULL;
    }
    char *var_name = enlng_strdup(var_tok->text);

    /* for each name and score in results / for each key and value in prices */
    if ((check(p, ENLNG_TOKEN_AND) || check(p, ENLNG_TOKEN_COMMA)) &&
        peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER) {
      int cap = 4, count = 1;
      char **names = (char **)malloc(sizeof(char *) * cap);
      names[0] = var_name;
      while ((check(p, ENLNG_TOKEN_AND) || check(p, ENLNG_TOKEN_COMMA)) &&
             peek(p, 1)->type == ENLNG_TOKEN_IDENTIFIER) {
        advance(p);
        if (count >= cap) {
          cap *= 2;
          names = (char **)realloc(names, sizeof(char *) * cap);
        }
        names[count++] = enlng_strdup(advance(p)->text);
      }
      if (!match(p, ENLNG_TOKEN_IN)) {
        set_error(p, "Expected 'in' and a list, as in: for each name and score in results",
                  t->line);
        return NULL;
      }
      ASTNode *coll = parse_expression(p);
      char *item = hidden_name("item");
      ASTNode *n = ast_new(AST_FOR_EACH, t->line);
      n->as.for_each.item_name = item;
      n->as.for_each.list_name = enlng_strdup("_each_coll");
      n->as.for_each.list_expr = call1("pairs_of", coll, t->line);
      ASTNode **body = NULL;
      int bc = 0;
      parse_block(p, &body, &bc);
      ASTNode **nb = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(bc + count));
      for (int i = 0; i < count; i++)
        nb[i] = decl_node(names[i],
                          call3("take_part", var_node(item, t->line), int_node(i, t->line),
                                str_node(names[i], t->line), t->line),
                          false, t->line);
      for (int i = 0; i < bc; i++)
        nb[count + i] = body[i];
      n->as.for_each.body = nb;
      n->as.for_each.body_count = bc + count;
      return n;
    }

    /* Case A: Range loop: for i from 1 to 5 [by 1]: OR for i in 1 to 5 [by 1]: */
    if (match(p, ENLNG_TOKEN_FROM) || (check(p, ENLNG_TOKEN_IN) && has_token_on_line(p, ENLNG_TOKEN_TO))) {
      if (check(p, ENLNG_TOKEN_IN)) {
        advance(p); /* consume 'in' */
      }
      ASTNode *start_expr = parse_expression(p);
      if (!match(p, ENLNG_TOKEN_TO)) {
        set_error(p, "Expected 'to' in for range loop", t->line);
      }
      ASTNode *end_expr = parse_expression(p);
      ASTNode *step_expr = NULL;
      if (match(p, ENLNG_TOKEN_BY)) {
        step_expr = parse_expression(p);
      }

      ASTNode *n = ast_new(AST_FOR_RANGE, t->line);
      n->as.for_range.var_name = var_name;
      n->as.for_range.start_expr = start_expr;
      n->as.for_range.end_expr = end_expr;
      n->as.for_range.step_expr = step_expr;
      parse_block(p, &n->as.for_range.body, &n->as.for_range.body_count);
      return n;
    }

    /* Case B: Collection loop: for [each] item in <expr>: */
    if (!match(p, ENLNG_TOKEN_IN)) {
      set_error(p, "Expected 'in' or 'from' after loop variable", t->line);
      return NULL;
    }

    ASTNode *coll_expr = parse_expression(p);
    char *list_name = NULL;
    if (coll_expr && coll_expr->type == AST_EXPR_VARIABLE) {
      list_name = enlng_strdup(coll_expr->as.variable.name);
    }

    ASTNode *n = ast_new(AST_FOR_EACH, t->line);
    n->as.for_each.item_name = var_name;
    n->as.for_each.list_name = list_name ? list_name : enlng_strdup("_each_coll");
    n->as.for_each.list_expr = coll_expr;
    parse_block(p, &n->as.for_each.body, &n->as.for_each.body_count);
    return n;
  }

  /* 5. Loops: repeat while / repeat until */
  if (match(p, ENLNG_TOKEN_REPEAT)) {
    if (match(p, ENLNG_TOKEN_WHILE)) {
      ASTNode *cond = parse_expression(p);
      ASTNode *n = ast_new(AST_REPEAT_WHILE, t->line);
      n->as.repeat_loop.condition = cond;
      parse_block(p, &n->as.repeat_loop.body, &n->as.repeat_loop.body_count);
      return n;
    }
    if (match(p, ENLNG_TOKEN_UNTIL)) {
      ASTNode *cond = parse_expression(p);
      ASTNode *n = ast_new(AST_REPEAT_UNTIL, t->line);
      n->as.repeat_loop.condition = cond;
      parse_block(p, &n->as.repeat_loop.body, &n->as.repeat_loop.body_count);
      return n;
    }
    /* repeat N times: */
    ASTNode *cnt = parse_expression(p);
    bool is_times = false;
    if (match(p, ENLNG_TOKEN_TIMES)) {
      is_times = true;
    } else if (check(p, ENLNG_TOKEN_IDENTIFIER) && strcmp(peek(p, 0)->text, "times") == 0) {
      advance(p);
      is_times = true;
    }
    if (is_times) {
      ASTNode *n = ast_new(AST_REPEAT_TIMES, t->line);
      n->as.repeat_times.count_expr = cnt;
      parse_block(p, &n->as.repeat_times.body, &n->as.repeat_times.body_count);
      return n;
    }
  }

  /* Direct while: while left < right: or 'repeat while' */
  if (match(p, ENLNG_TOKEN_WHILE)) {
    ASTNode *cond = parse_expression(p);
    ASTNode *n = ast_new(AST_REPEAT_WHILE, t->line);
    n->as.repeat_loop.condition = cond;
    parse_block(p, &n->as.repeat_loop.body, &n->as.repeat_loop.body_count);
    return n;
  }

  /* Direct until: until sorted: or 'repeat until' */
  if (match(p, ENLNG_TOKEN_UNTIL)) {
    ASTNode *cond = parse_expression(p);
    ASTNode *n = ast_new(AST_REPEAT_UNTIL, t->line);
    n->as.repeat_loop.condition = cond;
    parse_block(p, &n->as.repeat_loop.body, &n->as.repeat_loop.body_count);
    return n;
  }

  /* 6. Functions: [async] function/define/action name with params: block */
  if (match(p, ENLNG_TOKEN_FUNCTION) ||
      (tok_is(t, "async") && !t->from_at &&
       peek(p, 1)->type == ENLNG_TOKEN_FUNCTION)) {
    bool is_async = false;
    if (t->type != ENLNG_TOKEN_FUNCTION) {
      is_async = true;
      advance(p); /* async */
      advance(p); /* function / define / action */
    }
    Token *name_tok = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      name_error(p, "Expected function name", t->line);
      return NULL;
    }
    char *name = enlng_strdup(name_tok->text);

    char **type_params = NULL;
    int type_param_count = 0;
    parse_type_param_list(p, &type_params, &type_param_count, t->line);

    ParamList pl = {.vararg_idx = -1, .kwarg_idx = -1};
    if (match(p, ENLNG_TOKEN_WITH)) {
      parse_param_list(p, &pl, false, t->line);
    } else if (match(p, ENLNG_TOKEN_LPAREN)) {
      parse_param_list(p, &pl, true, t->line);
      if (!match(p, ENLNG_TOKEN_RPAREN)) {
        set_error(p, "Expected ')' after function parameters", t->line);
      }
    }

    char *ret_type = parse_optional_ret_type(p, t->line);

    if (match(p, ENLNG_TOKEN_FROM)) {
      if (is_async) {
        free(name);
        free_param_list(&pl);
        free(ret_type);
        set_error(p, "C library functions cannot be marked async.", t->line);
        return NULL;
      }
      return parse_ffi_function(p, name, &pl, t->line);
    }

    ASTNode *n = ast_new(AST_FUNCTION, t->line);
    n->as.func_def.name = name;
    n->as.func_def.type_params = type_params;
    n->as.func_def.type_param_count = type_param_count;
    n->as.func_def.ret_type = ret_type;
    parse_block(p, &n->as.func_def.body, &n->as.func_def.body_count);
    apply_params(n, &pl);
    if (is_async && !p->has_error)
      async_desugar_fn(n, t->line);
    return n;
  }

  /* 7. Return / Give */
  if (match(p, ENLNG_TOKEN_GIVE)) {
    ASTNode *n = ast_new(AST_GIVE, t->line);
    if (!check(p, ENLNG_TOKEN_NEWLINE) && !check(p, ENLNG_TOKEN_DEDENT) &&
        !check(p, ENLNG_TOKEN_EOF)) {
      n->as.give_stmt.expr = parse_expression(p);
    }
    return n;
  }

  /* 8. Loop Control: stop / skip */
  if (match(p, ENLNG_TOKEN_STOP)) {
    return ast_new(AST_STOP, t->line);
  }
  if (match(p, ENLNG_TOKEN_SKIP)) {
    return ast_new(AST_SKIP, t->line);
  }

  /* 9. Swap: swap a and b / swap pair */
  if (match(p, ENLNG_TOKEN_SWAP)) {
    ASTNode *n = ast_new(AST_SWAP, t->line);
    if (match(p, ENLNG_TOKEN_PAIR)) {
      n->as.swap_stmt.is_pair = true;
      n->as.swap_stmt.pair_name = enlng_strdup("pair");
      return n;
    }
    n->as.swap_stmt.is_pair = false;
    n->as.swap_stmt.left = parse_primary_internal(p, false);
    if (match(p, ENLNG_TOKEN_AND) || match(p, ENLNG_TOKEN_COMMA) ||
        match(p, ENLNG_TOKEN_WITH)) {
      /* optional 'and', ',', or 'with' */
    }
    n->as.swap_stmt.right = parse_primary(p);
    return n;
  }

  /* 10. Reverse Statement: reverse data */
  if (match(p, ENLNG_TOKEN_REVERSE)) {
    Token *target_tok = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      set_error(p, "Expected identifier after 'reverse'", t->line);
      return NULL;
    }
    ASTNode *n = ast_new(AST_REVERSE_STMT, t->line);
    n->as.reverse_stmt.target_name = enlng_strdup(target_tok->text);
    return n;
  }

  /* 10b. Sort Statement: sort list [ascending/descending] */
  if (match(p, ENLNG_TOKEN_SORT)) {
    Token *target_tok = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      set_error(p, "Expected identifier after 'sort'", t->line);
      return NULL;
    }
    char *target_name = enlng_strdup(target_tok->text);
    bool descending = false;
    if (check(p, ENLNG_TOKEN_IDENTIFIER)) {
      if (strcmp(peek(p, 0)->text, "descending") == 0) {
        descending = true;
        advance(p);
      } else if (strcmp(peek(p, 0)->text, "ascending") == 0) {
        descending = false;
        advance(p);
      }
    }
    ASTNode *n = ast_new(AST_SORT, t->line);
    n->as.sort_stmt.target_name = target_name;
    n->as.sort_stmt.descending = descending;
    return n;
  }

  /* 10c. Arrange Statement: arrange target [by|with|to|in|at|of|as] idx1, idx2, ... or [indices] or var */
  if (match(p, ENLNG_TOKEN_ARRANGE)) {
    Token *target_tok = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      set_error(p, "Expected identifier after 'arrange'", t->line);
      return NULL;
    }
    char *target_name = enlng_strdup(target_tok->text);
    if (match(p, ENLNG_TOKEN_BY) || match(p, ENLNG_TOKEN_WITH) ||
        match(p, ENLNG_TOKEN_TO) || match(p, ENLNG_TOKEN_IN) ||
        match(p, ENLNG_TOKEN_AT) || match(p, ENLNG_TOKEN_OF) ||
        match(p, ENLNG_TOKEN_AS)) {
      /* optional connector */
    }
    ASTNode *first_expr = parse_expression(p);
    ASTNode *indices_expr = NULL;
    if (match(p, ENLNG_TOKEN_COMMA)) {
      ASTNode *list_node = ast_new(AST_EXPR_LIST_LITERAL, t->line);
      int cap = 8;
      int count = 0;
      ASTNode **elems = (ASTNode **)malloc(sizeof(ASTNode *) * cap);
      elems[count++] = first_expr;
      do {
        if (count >= cap) {
          cap *= 2;
          elems = (ASTNode **)realloc(elems, sizeof(ASTNode *) * cap);
        }
        elems[count++] = parse_expression(p);
      } while (!p->has_error && match(p, ENLNG_TOKEN_COMMA));
      list_node->as.list_literal.elements = elems;
      list_node->as.list_literal.count = count;
      indices_expr = list_node;
    } else {
      indices_expr = first_expr;
    }
    ASTNode *n = ast_new(AST_ARRANGE_STMT, t->line);
    n->as.arrange_stmt.target_name = target_name;
    n->as.arrange_stmt.indices_expr = indices_expr;
    return n;
  }

  /* 11. Output: show / display / print item1 item2 ... (No curly braces!) */
  if (match(p, ENLNG_TOKEN_SHOW)) {
    ASTNode *n = ast_new(AST_SHOW, t->line);
    int cap = 8;
    int count = 0;
    ASTNode **items = (ASTNode **)malloc(sizeof(ASTNode *) * cap);

    while (!p->has_error && !check(p, ENLNG_TOKEN_NEWLINE) &&
           !check(p, ENLNG_TOKEN_DEDENT) && !check(p, ENLNG_TOKEN_EOF)) {
      if (count >= cap) {
        cap *= 2;
        items = (ASTNode **)realloc(items, sizeof(ASTNode *) * cap);
      }
      items[count++] = parse_expression(p);
      match(p, ENLNG_TOKEN_COMMA); /* optional comma between stream items */
    }
    n->as.show_stmt.items = items;
    n->as.show_stmt.count = count;
    return n;
  }

  /* 12. Input: ask var "Prompt: " */
  if (match(p, ENLNG_TOKEN_ASK)) {
    Token *var_tok = peek(p, 0);
    if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
      name_error(p, "Expected variable name after 'ask'", t->line);
      return NULL;
    }
    char *var_name = enlng_strdup(var_tok->text);
    char *prompt = enlng_strdup("");
    if (check(p, ENLNG_TOKEN_STRING_LITERAL)) {
      prompt = enlng_strdup(peek(p, 0)->text);
      advance(p);
    }
    ASTNode *n = ast_new(AST_ASK, t->line);
    n->as.ask_stmt.var_name = var_name;
    n->as.ask_stmt.prompt = prompt;
    return n;
  }

  /* 13. Mutation: x increases by 1 / x += 1 / x = 10 / arr[i] = val */
  if (check(p, ENLNG_TOKEN_IDENTIFIER)) {
    Token *id_tok = peek(p, 0);
    Token *next_tok = peek(p, 1);

    /* String Mutation Statement: string_remove from s at "1" */
    if (strcmp(id_tok->text, "string_remove") == 0 && next_tok->type != ENLNG_TOKEN_LPAREN) {
      advance(p); /* consume 'string_remove' */
      if (match(p, ENLNG_TOKEN_FROM) || match(p, ENLNG_TOKEN_IN) ||
          match(p, ENLNG_TOKEN_AT) || match(p, ENLNG_TOKEN_OF)) {
        /* optional preposition */
      }
      Token *var_tok = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        set_error(p, "Expected string variable after 'string_remove'", t->line);
        return NULL;
      }
      char *var_name = enlng_strdup(var_tok->text);
      if (match(p, ENLNG_TOKEN_AT) || match(p, ENLNG_TOKEN_FROM) ||
          match(p, ENLNG_TOKEN_IN)) {
        /* optional 'at' */
      }
      ASTNode *pos_expr = parse_unary(p);

      ASTNode *call = ast_new(AST_EXPR_CALL, t->line);
      call->as.call_expr.func_name = enlng_strdup("string_remove");
      call->as.call_expr.arg_count = 2;
      call->as.call_expr.args = (ASTNode **)malloc(sizeof(ASTNode *) * 2);

      ASTNode *var_node = ast_new(AST_EXPR_VARIABLE, t->line);
      var_node->as.variable.name = enlng_strdup(var_name);
      call->as.call_expr.args[0] = var_node;
      call->as.call_expr.args[1] = pos_expr;

      ASTNode *n = ast_new(AST_MUTATION, t->line);
      n->as.mutation.name = var_name;
      n->as.mutation.op = ENLNG_TOKEN_ASSIGN;
      n->as.mutation.val_expr = call;
      return n;
    }

    /* String Mutation Statement: string_replace "s" in s at "1" */
    if (strcmp(id_tok->text, "string_replace") == 0 && next_tok->type != ENLNG_TOKEN_LPAREN) {
      advance(p); /* consume 'string_replace' */
      ASTNode *new_val = parse_primary(p);
      if (match(p, ENLNG_TOKEN_IN) || match(p, ENLNG_TOKEN_FROM) ||
          match(p, ENLNG_TOKEN_BY) || match(p, ENLNG_TOKEN_TO) ||
          match(p, ENLNG_TOKEN_WITH) || match(p, ENLNG_TOKEN_AT)) {
        /* optional preposition */
      }
      Token *var_tok = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        set_error(p, "Expected string variable in 'string_replace'", t->line);
        return NULL;
      }
      char *var_name = enlng_strdup(var_tok->text);
      if (match(p, ENLNG_TOKEN_AT) || match(p, ENLNG_TOKEN_IN) ||
          match(p, ENLNG_TOKEN_BY) || match(p, ENLNG_TOKEN_TO)) {
        /* optional 'at' */
      }
      ASTNode *pos_expr = parse_unary(p);

      ASTNode *call = ast_new(AST_EXPR_CALL, t->line);
      call->as.call_expr.func_name = enlng_strdup("string_replace");
      call->as.call_expr.arg_count = 3;
      call->as.call_expr.args = (ASTNode **)malloc(sizeof(ASTNode *) * 3);

      call->as.call_expr.args[0] = new_val;
      ASTNode *var_node = ast_new(AST_EXPR_VARIABLE, t->line);
      var_node->as.variable.name = enlng_strdup(var_name);
      call->as.call_expr.args[1] = var_node;
      call->as.call_expr.args[2] = pos_expr;

      ASTNode *n = ast_new(AST_MUTATION, t->line);
      n->as.mutation.name = var_name;
      n->as.mutation.op = ENLNG_TOKEN_ASSIGN;
      n->as.mutation.val_expr = call;
      return n;
    }

    /* String Mutation Statement: string_add "p" in s at "7" */
    if ((strcmp(id_tok->text, "string_add") == 0 || strcmp(id_tok->text, "string_insert") == 0) &&
        next_tok->type != ENLNG_TOKEN_LPAREN) {
      advance(p); /* consume 'string_add' */
      ASTNode *item = parse_primary(p);
      if (match(p, ENLNG_TOKEN_IN) || match(p, ENLNG_TOKEN_FROM) ||
          match(p, ENLNG_TOKEN_BY) || match(p, ENLNG_TOKEN_TO) ||
          match(p, ENLNG_TOKEN_WITH) || match(p, ENLNG_TOKEN_AT)) {
        /* optional preposition */
      }
      Token *var_tok = peek(p, 0);
      if (!match(p, ENLNG_TOKEN_IDENTIFIER)) {
        set_error(p, "Expected string variable in 'string_add'", t->line);
        return NULL;
      }
      char *var_name = enlng_strdup(var_tok->text);
      if (match(p, ENLNG_TOKEN_AT) || match(p, ENLNG_TOKEN_IN) ||
          match(p, ENLNG_TOKEN_BY) || match(p, ENLNG_TOKEN_TO)) {
        /* optional 'at' */
      }
      ASTNode *pos_expr = parse_unary(p);

      ASTNode *call = ast_new(AST_EXPR_CALL, t->line);
      call->as.call_expr.func_name = enlng_strdup("string_add");
      call->as.call_expr.arg_count = 3;
      call->as.call_expr.args = (ASTNode **)malloc(sizeof(ASTNode *) * 3);

      call->as.call_expr.args[0] = item;
      ASTNode *var_node = ast_new(AST_EXPR_VARIABLE, t->line);
      var_node->as.variable.name = enlng_strdup(var_name);
      call->as.call_expr.args[1] = var_node;
      call->as.call_expr.args[2] = pos_expr;

      ASTNode *n = ast_new(AST_MUTATION, t->line);
      n->as.mutation.name = var_name;
      n->as.mutation.op = ENLNG_TOKEN_ASSIGN;
      n->as.mutation.val_expr = call;
      return n;
    }

    /* Case A: arr[i] = ... or arr[i] += ... */
    if (next_tok->type == ENLNG_TOKEN_LBRACKET) {
      advance(p); /* consume ident */
      advance(p); /* consume '[' */
      ASTNode *index_expr = parse_expression(p);
      if (check(p, ENLNG_TOKEN_COLON)) {
        set_error(p, "A slice such as items[1:3] is a copy and cannot be assigned to", t->line);
      } else if (!match(p, ENLNG_TOKEN_RBRACKET)) {
        set_error(p, "Expected ']' after index in assignment", t->line);
      }
      /* Nested: g[1][2] = v  ->  the container is the expression g[1]. */
      ASTNode *target_expr = NULL;
      while (check(p, ENLNG_TOKEN_LBRACKET) && !p->has_error) {
        ASTNode *base = target_expr;
        if (!base) {
          base = ast_new(AST_EXPR_VARIABLE, t->line);
          base->as.variable.name = enlng_strdup(id_tok->text);
        }
        ASTNode *inner = ast_new(AST_EXPR_INDEX, t->line);
        inner->as.index_expr.target = base;
        inner->as.index_expr.arr_name =
            (base->type == AST_EXPR_VARIABLE)
                ? enlng_strdup(base->as.variable.name)
                : NULL;
        inner->as.index_expr.index_expr = index_expr;
        target_expr = inner;
        advance(p); /* consume '[' */
        index_expr = parse_expression(p);
        if (!match(p, ENLNG_TOKEN_RBRACKET))
          set_error(p, "Expected ']' after index in assignment", t->line);
      }
      if (check(p, ENLNG_TOKEN_ASSIGN) || check(p, ENLNG_TOKEN_INC_BY) ||
          check(p, ENLNG_TOKEN_DEC_BY)) {
        EnlngTokenType op = advance(p)->type;
        ASTNode *val_expr = parse_expression(p);
        ASTNode *n = ast_new(AST_INDEX_MUTATION, t->line);
        n->as.index_mutation.arr_name =
            target_expr ? NULL : enlng_strdup(id_tok->text);
        n->as.index_mutation.target_expr = target_expr;
        n->as.index_mutation.index_expr = index_expr;
        n->as.index_mutation.op = op;
        n->as.index_mutation.val_expr = val_expr;
        return n;
      }
    }

    /* Case D: coll at index = ... or coll at index increases by ... */
    if (next_tok->type == ENLNG_TOKEN_AT) {
      advance(p); /* consume ident */
      advance(p); /* consume 'at' */
      ASTNode *index_expr = parse_unary(p);
      if (check(p, ENLNG_TOKEN_ASSIGN) || check(p, ENLNG_TOKEN_INC_BY) ||
          check(p, ENLNG_TOKEN_DEC_BY)) {
        EnlngTokenType op = advance(p)->type;
        ASTNode *val_expr = parse_expression(p);
        ASTNode *n = ast_new(AST_INDEX_MUTATION, t->line);
        n->as.index_mutation.arr_name = enlng_strdup(id_tok->text);
        n->as.index_mutation.index_expr = index_expr;
        n->as.index_mutation.op = op;
        n->as.index_mutation.val_expr = val_expr;
        return n;
      }
    }

    /* Case E: field of obj = ... or field of obj += ... */
    if (next_tok->type == ENLNG_TOKEN_OF) {
      Token *obj_tok = peek(p, 2);
      if (obj_tok->type == ENLNG_TOKEN_IDENTIFIER ||
          obj_tok->type == ENLNG_TOKEN_PAIR) {
        Token *op_tok = peek(p, 3);
        if (op_tok->type == ENLNG_TOKEN_ASSIGN ||
            op_tok->type == ENLNG_TOKEN_INC_BY ||
            op_tok->type == ENLNG_TOKEN_DEC_BY) {
          advance(p);                           /* field ident */
          advance(p);                           /* 'of' */
          advance(p);                           /* obj */
          EnlngTokenType op = advance(p)->type; /* op */
          ASTNode *val_expr = parse_expression(p);
          ASTNode *n = ast_new(AST_INDEX_MUTATION, t->line);
          n->as.index_mutation.arr_name = enlng_strdup(obj_tok->text);
          ASTNode *key_node = ast_new(AST_EXPR_LITERAL_STRING, t->line);
          key_node->as.literal.string_val = enlng_strdup(id_tok->text);
          n->as.index_mutation.index_expr = key_node;
          n->as.index_mutation.op = op;
          n->as.index_mutation.val_expr = val_expr;
          return n;
        }
      }
    }

    /* Case C: obj.field = ... or obj.field += ... */
    if (next_tok->type == ENLNG_TOKEN_DOT) {
      Token *field_tok = peek(p, 2);
      if (field_tok->type == ENLNG_TOKEN_IDENTIFIER) {
        Token *op_tok = peek(p, 3);
        if (op_tok->type == ENLNG_TOKEN_ASSIGN ||
            op_tok->type == ENLNG_TOKEN_INC_BY ||
            op_tok->type == ENLNG_TOKEN_DEC_BY) {
          advance(p);                           /* ident */
          advance(p);                           /* '.' */
          advance(p);                           /* field */
          EnlngTokenType op = advance(p)->type; /* op */
          ASTNode *val_expr = parse_expression(p);
          ASTNode *n = ast_new(AST_INDEX_MUTATION, t->line);
          n->as.index_mutation.arr_name = enlng_strdup(id_tok->text);
          ASTNode *key_node = ast_new(AST_EXPR_LITERAL_STRING, t->line);
          key_node->as.literal.string_val = enlng_strdup(field_tok->text);
          n->as.index_mutation.index_expr = key_node;
          n->as.index_mutation.op = op;
          n->as.index_mutation.val_expr = val_expr;
          return n;
        }
      }
    }

    /* Case B: x = ... or x increases by ... */
    if (next_tok->type == ENLNG_TOKEN_INC_BY ||
        next_tok->type == ENLNG_TOKEN_DEC_BY ||
        next_tok->type == ENLNG_TOKEN_ASSIGN) {
      advance(p);                           /* consume ident */
      EnlngTokenType op = advance(p)->type; /* consume operator */
      ASTNode *val_expr = parse_expression(p);

      ASTNode *n = ast_new(AST_MUTATION, t->line);
      n->as.mutation.name = enlng_strdup(id_tok->text);
      n->as.mutation.op = op;
      n->as.mutation.val_expr = val_expr;
      return n;
    }
  }

  /* 14. Fallback: Standalone Expression / Function Call / Implicit Return */
  ASTNode *expr = parse_expression(p);

  /* A lone word followed by a value on the same line ("say "hi"", "write total") is a
   * power word we do not know. Without this check the value is silently dropped and the
   * word reaches the C compiler, which reports a confusing C error. */
  if (expr && expr->type == AST_EXPR_VARIABLE && !p->has_error) {
    EnlngTokenType nt = peek(p, 0)->type;
    if (nt == ENLNG_TOKEN_STRING_LITERAL || nt == ENLNG_TOKEN_INT_LITERAL ||
        nt == ENLNG_TOKEN_FLOAT_LITERAL || nt == ENLNG_TOKEN_IDENTIFIER ||
        nt == ENLNG_TOKEN_BOOL_LITERAL) {
      char err[256];
      snprintf(err, sizeof(err), "Unknown word '%s'", expr->as.variable.name);
      set_error(p, err, t->line);
    }
  }
  ASTNode *n = ast_new(AST_EXPR_STMT, t->line);
  n->as.expr_stmt.expr = expr;
  return n;
}

static ASTNode *parse_statement(Parser *p) {
  if (p->has_error)
    return NULL;
  if (p->stmt_depth >= ENLNG_MAX_STMT_DEPTH) {
    set_error(p, "Statements are nested too deeply", peek(p, 0)->line);
    return NULL;
  }
  p->stmt_depth++;
  ASTNode *res = parse_statement_inner(p);
  p->stmt_depth--;
  return res;
}

/* ---------------------------------------------------------------------
 * Frozen names: `freeze NAME as value` may not be assigned to afterwards.
 * Checked once on the finished tree so the interpreter and the C backend
 * behave the same. A function body starts with no frozen names, because a
 * function cannot see names made outside it.
 * ------------------------------------------------------------------- */
typedef struct {
  const char **names;
  int count;
  int cap;
  bool pair_frozen; /* inside `for each pair in <frozen list>` */
} FrozenSet;

static bool frozen_has(FrozenSet *f, const char *name) {
  for (int i = 0; i < f->count; i++)
    if (strcmp(f->names[i], name) == 0)
      return true;
  return false;
}

static void frozen_add(FrozenSet *f, const char *name) {
  if (f->count >= f->cap) {
    f->cap = f->cap ? f->cap * 2 : 8;
    f->names = (const char **)realloc(f->names, sizeof(char *) * f->cap);
  }
  f->names[f->count++] = name;
}

static void frozen_refuse(Parser *p, const char *name, int line) {
  char err[256];
  snprintf(err, sizeof(err),
           "'%s' was declared with freeze, so it cannot be changed. "
           "Use remember instead if the value needs to change.",
           name);
  set_error(p, err, line);
}

/* A frozen list or map also keeps its contents: element assignment, sort,
 * reverse, arrange, swap and the in-place builtins append and pop are refused.
 * Only calls written directly on the name are seen; a function that is handed
 * the list can still change it. */
static void frozen_refuse_contents(Parser *p, const char *name, int line) {
  char err[256];
  snprintf(err, sizeof(err),
           "'%s' was declared with freeze, so its contents cannot be changed "
           "either. Use remember instead if the list or map needs to change.",
           name);
  set_error(p, err, line);
}

static void frozen_check_contents(Parser *p, FrozenSet *f, const char *name,
                                  int line) {
  if (name && !p->has_error && frozen_has(f, name))
    frozen_refuse_contents(p, name, line);
}

static void frozen_check_expr(Parser *p, FrozenSet *f, ASTNode *e) {
  if (!e || p->has_error)
    return;
  switch (e->type) {
  case AST_EXPR_BINARY:
    frozen_check_expr(p, f, e->as.binary_expr.left);
    frozen_check_expr(p, f, e->as.binary_expr.right);
    break;
  case AST_EXPR_UNARY:
    frozen_check_expr(p, f, e->as.unary_expr.operand);
    break;
  case AST_EXPR_INDEX:
    frozen_check_expr(p, f, e->as.index_expr.target);
    frozen_check_expr(p, f, e->as.index_expr.index_expr);
    break;
  case AST_EXPR_CALL:
    if (e->as.call_expr.arg_count > 0 && e->as.call_expr.args[0] &&
        e->as.call_expr.args[0]->type == AST_EXPR_VARIABLE &&
        e->as.call_expr.func_name &&
        (strcmp(e->as.call_expr.func_name, "append") == 0 ||
         strcmp(e->as.call_expr.func_name, "pop") == 0))
      frozen_check_contents(p, f, e->as.call_expr.args[0]->as.variable.name,
                            e->line);
    for (int i = 0; i < e->as.call_expr.arg_count; i++)
      frozen_check_expr(p, f, e->as.call_expr.args[i]);
    break;
  case AST_EXPR_LIST_LITERAL:
    for (int i = 0; i < e->as.list_literal.count; i++)
      frozen_check_expr(p, f, e->as.list_literal.elements[i]);
    break;
  case AST_EXPR_MAP_LITERAL:
    for (int i = 0; i < e->as.map_literal.count; i++)
      frozen_check_expr(p, f, e->as.map_literal.values[i]);
    break;
  default:
    break;
  }
}

static void frozen_check_block(Parser *p, ASTNode **stmts, int count,
                               FrozenSet *f) {
  int keep = f->count; /* names frozen inside this block end with it */
  for (int i = 0; i < count && !p->has_error; i++) {
    ASTNode *n = stmts[i];
    if (!n)
      continue;
    switch (n->type) {
    case AST_DECLARATION:
      frozen_check_expr(p, f, n->as.decl.init_expr);
      if (p->has_error)
        break;
      if (frozen_has(f, n->as.decl.name))
        frozen_refuse(p, n->as.decl.name, n->line);
      else if (n->as.decl.is_frozen)
        frozen_add(f, n->as.decl.name);
      break;
    case AST_MUTATION:
      frozen_check_expr(p, f, n->as.mutation.val_expr);
      if (p->has_error)
        break;
      if (frozen_has(f, n->as.mutation.name))
        frozen_refuse(p, n->as.mutation.name, n->line);
      break;
    case AST_INDEX_MUTATION:
      frozen_check_expr(p, f, n->as.index_mutation.index_expr);
      frozen_check_expr(p, f, n->as.index_mutation.val_expr);
      frozen_check_contents(p, f, n->as.index_mutation.arr_name, n->line);
      break;
    case AST_SORT:
      frozen_check_contents(p, f, n->as.sort_stmt.target_name, n->line);
      break;
    case AST_REVERSE_STMT:
      frozen_check_contents(p, f, n->as.reverse_stmt.target_name, n->line);
      break;
    case AST_ARRANGE_STMT:
      frozen_check_contents(p, f, n->as.arrange_stmt.target_name, n->line);
      break;
    case AST_SWAP:
      if (n->as.swap_stmt.is_pair) {
        if (f->pair_frozen)
          frozen_refuse_contents(p, "the list being looped over", n->line);
      } else {
        ASTNode *l = n->as.swap_stmt.left;
        ASTNode *r = n->as.swap_stmt.right;
        if (l && l->type == AST_EXPR_INDEX)
          frozen_check_contents(p, f, l->as.index_expr.arr_name, n->line);
        if (r && r->type == AST_EXPR_INDEX)
          frozen_check_contents(p, f, r->as.index_expr.arr_name, n->line);
      }
      break;
    case AST_EXPR_STMT:
      frozen_check_expr(p, f, n->as.expr_stmt.expr);
      break;
    case AST_GIVE:
      frozen_check_expr(p, f, n->as.give_stmt.expr);
      break;
    case AST_SHOW:
      for (int k = 0; k < n->as.show_stmt.count; k++)
        frozen_check_expr(p, f, n->as.show_stmt.items[k]);
      break;
    case AST_WHEN:
      frozen_check_expr(p, f, n->as.when_stmt.condition);
      frozen_check_block(p, n->as.when_stmt.then_body,
                         n->as.when_stmt.then_count, f);
      frozen_check_block(p, n->as.when_stmt.else_body,
                         n->as.when_stmt.else_count, f);
      break;
    case AST_TRY:
      frozen_check_block(p, n->as.try_stmt.body, n->as.try_stmt.body_count, f);
      frozen_check_block(p, n->as.try_stmt.handler,
                         n->as.try_stmt.handler_count, f);
      break;
    case AST_DEFER:
      frozen_check_block(p, n->as.defer_stmt.body, n->as.defer_stmt.body_count, f);
      break;
    case AST_FAIL:
      frozen_check_expr(p, f, n->as.fail_stmt.message);
      break;
    case AST_FOR_RANGE:
      frozen_check_expr(p, f, n->as.for_range.start_expr);
      frozen_check_expr(p, f, n->as.for_range.end_expr);
      frozen_check_expr(p, f, n->as.for_range.step_expr);
      frozen_check_block(p, n->as.for_range.body, n->as.for_range.body_count,
                         f);
      break;
    case AST_FOR_PAIR: {
      bool saved = f->pair_frozen;
      f->pair_frozen = n->as.for_pair.list_name &&
                       frozen_has(f, n->as.for_pair.list_name);
      frozen_check_block(p, n->as.for_pair.body, n->as.for_pair.body_count, f);
      f->pair_frozen = saved;
      break;
    }
    case AST_FOR_EACH:
      frozen_check_expr(p, f, n->as.for_each.list_expr);
      frozen_check_block(p, n->as.for_each.body, n->as.for_each.body_count, f);
      break;
    case AST_REPEAT_WHILE:
    case AST_REPEAT_UNTIL:
      frozen_check_expr(p, f, n->as.repeat_loop.condition);
      frozen_check_block(p, n->as.repeat_loop.body,
                         n->as.repeat_loop.body_count, f);
      break;
    case AST_REPEAT_TIMES:
      frozen_check_expr(p, f, n->as.repeat_times.count_expr);
      frozen_check_block(p, n->as.repeat_times.body,
                         n->as.repeat_times.body_count, f);
      break;
    case AST_FUNCTION: {
      FrozenSet inner = {0, 0, 0, false};
      frozen_check_block(p, n->as.func_def.body, n->as.func_def.body_count,
                         &inner);
      free(inner.names);
      break;
    }
    default:
      break;
    }
  }
  f->count = keep;
}

/* ---------------------------------------------------------------------
 * Using other files: use "tools.enlng" and use "tools.enlng" as tools
 *
 * A file is looked for next to the file that uses it, then in the folder
 * the program runs in, then in the standard library. Used without a name,
 * its functions join the program (once, however often it is used). Used
 * with a name, its functions and top-level names get that name in front:
 * tools.clean(x) calls the clean of tools.enlng, and it cannot clash with
 * a clean of the program or of another file.
 * ------------------------------------------------------------------ */
static char g_src_dir[1024] = "";
static NameSet g_loaded = {0};

typedef struct {
  char *alias;
  NameSet names;
} ModAlias;
static ModAlias g_mods[64];
static int g_nmods = 0;

static void use_set_dir(const char *file) {
  snprintf(g_src_dir, sizeof(g_src_dir), "%s", file);
  char *cut = NULL;
  for (char *q = g_src_dir; *q; q++)
    if (*q == '/' || *q == '\\')
      cut = q;
  if (cut)
    cut[1] = '\0';
  else
    g_src_dir[0] = '\0';
}

void parser_set_source_file(const char *path) { use_set_dir(path ? path : ""); }

static bool use_exists(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f)
    return false;
  fclose(f);
  return true;
}

/* `use "mathx"`: a package installed with `enlng add`. It is looked for in
 * the folder enlng_packages next to the program, then in each folder above
 * it, then in the folder named by ENLNG_PACKAGES. A package is a file
 * name.enlng or a folder name with main.enlng (or name.enlng) inside. */
static bool pkg_find(const char *name, char *found, size_t sz) {
  if (!name[0] || strstr(name, "..") || name[0] == '/' || name[0] == '\\' || strchr(name, ':'))
    return false;
  char up[256] = "";
  const char *dir = g_src_dir[0] ? g_src_dir : "./";
  for (int level = 0; level < 8; level++) {
    const char *forms[3] = {"%s%senlng_packages/%s.enlng", "%s%senlng_packages/%s/main.enlng",
                            "%s%senlng_packages/%s/%s.enlng"};
    for (int k = 0; k < 3; k++) {
      if (k == 2)
        snprintf(found, sz, forms[k], dir, up, name, name);
      else
        snprintf(found, sz, forms[k], dir, up, name);
      if (use_exists(found))
        return true;
    }
    if (strlen(up) + 4 < sizeof(up))
      strcat(up, "../");
  }
  const char *env = getenv("ENLNG_PACKAGES");
  if (env && *env) {
    const char *forms[3] = {"%s/%s.enlng", "%s/%s/main.enlng", "%s/%s/%s.enlng"};
    for (int k = 0; k < 3; k++) {
      if (k == 2)
        snprintf(found, sz, forms[k], env, name, name);
      else
        snprintf(found, sz, forms[k], env, name);
      if (use_exists(found))
        return true;
    }
  }
  return false;
}

static char *use_read(const char *name, char *found, size_t sz) {
  bool absolute = name[0] == '/' || name[0] == '\\' || (name[0] && name[1] == ':');
  if (!absolute && g_src_dir[0]) {
    snprintf(found, sz, "%s%s", g_src_dir, name);
    if (use_exists(found))
      return enlng_read_file_string(found);
  }
  snprintf(found, sz, "%s", name);
  /* a file here, or one of the standard library files (lib_math.enlng, ...) */
  char *src = enlng_read_file_string(name);
  if (src)
    return src;
  /* not a file: a name such as "mathx" may be an installed package */
  if (!absolute && pkg_find(name, found, sz))
    return enlng_read_file_string(found);
  snprintf(found, sz, "%s", name);
  return NULL;
}

/* Names made by the language itself (class methods and helpers) have a
 * double underscore and are never given a file's name. */
static bool mod_generated(const char *name) { return strstr(name, "__") != NULL; }

typedef struct {
  NameSet *top;
  NameSet *locals;
  const char *alias;
} RenameCtx;

static void rename_name(char **name, void *ctx) {
  RenameCtx *c = (RenameCtx *)ctx;
  if (!*name || !ns_has(c->top, *name) || ns_has(c->locals, *name))
    return;
  char buf[300];
  snprintf(buf, sizeof(buf), "%s__%s", c->alias, *name);
  *name = enlng_strdup(buf);
}

/* The names a function uses as its own: inputs and names it sets, except
 * those it declares global. */
static void fn_locals(ASTNode *fn, NameSet *out) {
  NameSet all = {0}, glob = {0};
  for (int k = 0; k < fn->as.func_def.param_count; k++)
    ns_add(&all, fn->as.func_def.params[k]);
  ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, assigned_slot, &all);
  ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, global_slot, &glob);
  for (int k = 0; k < all.n; k++)
    if (!ns_has(&glob, all.v[k]))
      ns_add(out, all.v[k]);
  free(all.v);
  free(glob.v);
}

static void rename_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  RenameCtx *c = (RenameCtx *)ctx;
  if (!n)
    return;
  if (n->type == AST_FUNCTION) { /* an inner function has names of its own */
    NameSet inner = {0};
    for (int k = 0; k < c->locals->n; k++)
      ns_add(&inner, c->locals->v[k]);
    fn_locals(n, &inner);
    RenameCtx ic = {c->top, &inner, c->alias};
    ast_body_slots(n->as.func_def.body, n->as.func_def.body_count, rename_slot, &ic);
    free(inner.v);
    return;
  }
  ast_each_name(n, rename_name, ctx);
  ast_each_child(n, rename_slot, ctx);
}

static void mod_rename(ASTNode *prog, const char *alias) {
  NameSet top = {0};
  for (int i = 0; i < prog->as.program.count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (!s)
      continue;
    if (s->type == AST_FUNCTION && !mod_generated(s->as.func_def.name))
      ns_add(&top, s->as.func_def.name);
    else if (s->type == AST_DECLARATION)
      ns_add(&top, s->as.decl.name);
    else if (s->type == AST_MUTATION)
      ns_add(&top, s->as.mutation.name);
  }
  NameSet none = {0};
  for (int i = 0; i < prog->as.program.count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (!s)
      continue;
    if (s->type == AST_FUNCTION) {
      RenameCtx tc = {&top, &none, alias};
      rename_name(&s->as.func_def.name, &tc);
      NameSet locals = {0};
      fn_locals(s, &locals);
      RenameCtx fc = {&top, &locals, alias};
      ast_body_slots(s->as.func_def.body, s->as.func_def.body_count, rename_slot, &fc);
      free(locals.v);
    } else {
      RenameCtx tc = {&top, &none, alias};
      rename_slot(&prog->as.program.statements[i], &tc);
    }
  }
  if (g_nmods < 64) {
    g_mods[g_nmods].alias = enlng_strdup(alias);
    g_mods[g_nmods].names = top;
    g_nmods++;
  }
}

/* alias.member: 1 when alias names a used file (out is the member's full
 * name, or an error is set), 0 when it does not. */
static int mod_resolve(Parser *p, const char *alias, const char *member,
                       char *out, size_t outsz, int line) {
  for (int i = g_nmods - 1; i >= 0; i--) {
    if (strcmp(g_mods[i].alias, alias) != 0)
      continue;
    if (!ns_has(&g_mods[i].names, member)) {
      char err[400];
      snprintf(err, sizeof(err),
               "The file used as '%s' has no function or name called '%s'.",
               alias, member);
      set_error(p, err, line);
    }
    snprintf(out, outsz, "%s__%s", alias, member);
    return 1;
  }
  return 0;
}

/* Two functions with one name: the program would call only one of them. */
static void check_duplicate_functions(Parser *p, ASTNode *prog) {
  for (int i = 0; i < prog->as.program.count; i++) {
    ASTNode *a = prog->as.program.statements[i];
    if (!a || a->type != AST_FUNCTION)
      continue;
    for (int j = i + 1; j < prog->as.program.count; j++) {
      ASTNode *b = prog->as.program.statements[j];
      if (!b || b->type != AST_FUNCTION ||
          strcmp(a->as.func_def.name, b->as.func_def.name) != 0)
        continue;
      char err[600];
      snprintf(err, sizeof(err),
               "There are two functions called '%s'. Rename one of them. If "
               "one comes from a file you used, give that file a name "
               "instead: use \"file.enlng\" as tools, then call tools.%s(...).",
               a->as.func_def.name, a->as.func_def.name);
      set_error(p, err, b->line);
      return;
    }
  }
}

static ASTNode *parser_parse_program_inner(Parser *p) {
  for (int i = 0; i < p->token_count; i++) {
    if (p->tokens[i].type == ENLNG_TOKEN_BAD_CHAR) {
      char buf[300];
      char ch = p->tokens[i].text ? p->tokens[i].text[0] : '?';
      const char *hint = "";
      if (ch == '&')
        hint = " Write and, or use bit_and(a, b) for bits.";
      else if (ch == '|')
        hint = " Write or, or use bit_or(a, b) for bits.";
      else if (ch == '^')
        hint = " For bits use bit_xor(a, b); for a power use pow(a, b).";
      else if (ch == '~')
        hint = " For bits use bit_not(a).";
      snprintf(buf, sizeof(buf), "The character '%c' is not part of Enlng.%s",
               ch, hint);
      set_error(p, buf, p->tokens[i].line);
      return NULL;
    }
    if (p->tokens[i].type == ENLNG_TOKEN_LONE_AT) {
      set_error(p, "'@' must be followed directly by a name, as in @times",
                p->tokens[i].line);
      return NULL;
    }
  }
  skip_newlines(p);

  /* --- DOMAIN GUARD: First statement must be 'type enlng' --- */
  if (match(p, ENLNG_TOKEN_KW_TYPE)) {
    if (!match(p, ENLNG_TOKEN_DOMAIN_ENLNG)) {
      Token *bad_tok = peek(p, 0);
      char err[256];
      snprintf(err, sizeof(err),
               "[DOMAIN ERROR] Received domain '%s'. Expected 'type enlng'.",
               bad_tok->text ? bad_tok->text : "unknown");
      set_error(p, err, bad_tok->line);
      return NULL;
    }
  } else {
    set_error(p, "[DOMAIN ERROR] Source must begin with 'type enlng'.",
              peek(p, 0)->line);
    return NULL;
  }

  skip_newlines(p);

  ASTNode *prog = ast_new(AST_PROGRAM, 1);
  prog->as.program.capacity = 16;
  prog->as.program.count = 0;
  prog->as.program.statements =
      (ASTNode **)malloc(sizeof(ASTNode *) * prog->as.program.capacity);

  while (!check(p, ENLNG_TOKEN_EOF) && !p->has_error) {
    skip_newlines(p);
    if (check(p, ENLNG_TOKEN_EOF))
      break;

    ASTNode *stmt = parse_statement(p);
    if (stmt) {
      if (stmt->type == AST_USE) {
        char found[1024];
        const char *alias = stmt->as.use_stmt.alias;
        char *sub_src = use_read(stmt->as.use_stmt.filename, found, sizeof(found));
        if (sub_src && !alias && ns_has(&g_loaded, found)) {
          free(sub_src); /* used already: its functions are here */
          continue;
        }
        if (sub_src) {
          if (!alias)
            ns_add(&g_loaded, enlng_strdup(found));
          Lexer sub_lexer;
          lexer_init(&sub_lexer, sub_src);
          lexer_tokenize(&sub_lexer);
          Parser sub_parser;
          parser_init(&sub_parser, sub_lexer.tokens, sub_lexer.token_count);
          char saved_dir[1024];
          snprintf(saved_dir, sizeof(saved_dir), "%s", g_src_dir);
          use_set_dir(found);
          ASTNode *sub_prog = parser_parse_program(&sub_parser);
          snprintf(g_src_dir, sizeof(g_src_dir), "%s", saved_dir);
          if (sub_parser.has_error) {
            char err[1200];
            snprintf(err, sizeof(err), "In the file \"%s\", line %d: %s",
                     stmt->as.use_stmt.filename, sub_parser.error_line,
                     sub_parser.error_msg);
            set_error(p, err, stmt->line);
            sub_prog = NULL;
          }
          if (sub_prog && sub_prog->type == AST_PROGRAM && alias)
            mod_rename(sub_prog, alias);
          if (sub_prog && sub_prog->type == AST_PROGRAM) {
            for (int s = 0; s < sub_prog->as.program.count; s++) {
              if (prog->as.program.count >= prog->as.program.capacity) {
                prog->as.program.capacity *= 2;
                prog->as.program.statements = (ASTNode **)realloc(
                    prog->as.program.statements,
                    sizeof(ASTNode *) * prog->as.program.capacity);
              }
              prog->as.program.statements[prog->as.program.count++] =
                  sub_prog->as.program.statements[s];
            }
            if (alias && g_nmods > 0 && strcmp(g_mods[g_nmods - 1].alias, alias) == 0) {
              NameSet *mnames = &g_mods[g_nmods - 1].names;
              ASTNode *mnode = ast_new(AST_EXPR_MAP_LITERAL, stmt->line);
              mnode->as.map_literal.count = mnames->n;
              mnode->as.map_literal.keys = (char **)malloc(
                  sizeof(char *) * (size_t)(mnames->n > 0 ? mnames->n : 1));
              mnode->as.map_literal.values = (ASTNode **)malloc(
                  sizeof(ASTNode *) * (size_t)(mnames->n > 0 ? mnames->n : 1));
              for (int mi = 0; mi < mnames->n; mi++) {
                mnode->as.map_literal.keys[mi] = enlng_strdup(mnames->v[mi]);
                char mangled[320];
                snprintf(mangled, sizeof(mangled), "%s__%s", alias, mnames->v[mi]);
                mnode->as.map_literal.values[mi] = var_node(mangled, stmt->line);
              }
              ASTNode *mdecl = decl_node(enlng_strdup(alias), mnode, false, stmt->line);
              if (prog->as.program.count >= prog->as.program.capacity) {
                prog->as.program.capacity *= 2;
                prog->as.program.statements = (ASTNode **)realloc(
                    prog->as.program.statements,
                    sizeof(ASTNode *) * prog->as.program.capacity);
              }
              prog->as.program.statements[prog->as.program.count++] = mdecl;
            }
          }
          lexer_free(&sub_lexer);
          free(sub_src);
        } else {
          char err[400];
          const char *fname = stmt->as.use_stmt.filename;
          if (strpbrk(fname, "./\\"))
            snprintf(err, sizeof(err), "Could not load imported file: %s", fname);
          else /* a bare name such as "charts" is a package */
            snprintf(err, sizeof(err),
                     "There is no package called '%s'. Install it first with: "
                     "enlng add <folder, file or git address>", fname);
          set_error(p, err, stmt->line);
        }
        continue;
      }

      if (prog->as.program.count >= prog->as.program.capacity) {
        prog->as.program.capacity *= 2;
        prog->as.program.statements =
            (ASTNode **)realloc(prog->as.program.statements,
                                sizeof(ASTNode *) * prog->as.program.capacity);
      }
      prog->as.program.statements[prog->as.program.count++] = stmt;
    }
    for (int e = 0; e < g_nextra; e++) {
      if (prog->as.program.count >= prog->as.program.capacity) {
        prog->as.program.capacity *= 2;
        prog->as.program.statements = (ASTNode **)realloc(
            prog->as.program.statements, sizeof(ASTNode *) * prog->as.program.capacity);
      }
      prog->as.program.statements[prog->as.program.count++] = g_extra[e];
    }
    g_nextra = 0;
    skip_newlines(p);
  }

  if (!p->has_error) {
    FrozenSet top = {0, 0, 0, false};
    frozen_check_block(p, prog->as.program.statements, prog->as.program.count,
                       &top);
    free(top.names);
  }

  return prog;
}


/* The prelude is ordinary Enlng source (src/prelude.enlng) for everyday list
 * helpers such as map, filter and range. Only the functions a program
 * mentions, and does not define itself, are added to it. */
static void add_prelude(ASTNode *prog) {
  Lexer lx;
  lexer_init(&lx, (char *)ENLNG_PRELUDE_SRC);
  lexer_tokenize(&lx);
  Parser pp;
  parser_init(&pp, lx.tokens, lx.token_count);
  g_parse_depth++;
  ASTNode *pre = parser_parse_program(&pp);
  g_parse_depth--;
  if (!pre || pre->type != AST_PROGRAM || pp.has_error) {
    return;
  }
  int pc = pre->as.program.count;
  bool *used = (bool *)calloc((size_t)(pc > 0 ? pc : 1), sizeof(bool));
  NameSet user = {0}, seen = {0};
  for (int i = 0; i < prog->as.program.count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (s->type == AST_FUNCTION)
      ns_add(&user, s->as.func_def.name);
    ASTNode *slot = s;
    mention_slot(&slot, &seen);
  }
  bool grew = true;
  while (grew) {
    grew = false;
    for (int i = 0; i < pc; i++) {
      ASTNode *f = pre->as.program.statements[i];
      if (used[i] || f->type != AST_FUNCTION)
        continue;
      const char *name = f->as.func_def.name;
      if (ns_has(&user, name) || !ns_has(&seen, name))
        continue;
      used[i] = true;
      grew = true;
      ASTNode *slot = f;
      mention_slot(&slot, &seen);
    }
  }
  int add = 0;
  for (int i = 0; i < pc; i++)
    add += used[i] ? 1 : 0;
  if (add > 0) {
    int old = prog->as.program.count;
    if (old + add > prog->as.program.capacity)
      prog->as.program.capacity = old + add;
    prog->as.program.statements = (ASTNode **)realloc(
        prog->as.program.statements,
        sizeof(ASTNode *) * (size_t)prog->as.program.capacity);
    for (int i = 0; i < pc; i++)
      if (used[i])
        prog->as.program.statements[prog->as.program.count++] =
            pre->as.program.statements[i];
  }
  free(used);
  /* the tree may point into the tokens, so they stay */
}

typedef struct {
  Parser *p;
  ASTNode *prog;
} NamedCtx;

static ASTNode *find_top_function(ASTNode *prog, const char *name) {
  for (int i = 0; i < prog->as.program.count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (s && s->type == AST_FUNCTION && s->as.func_def.name &&
        strcmp(s->as.func_def.name, name) == 0)
      return s;
  }
  return NULL;
}

/* area(width as 3, height as 4): puts each input in the place of its name,
 * and gives null (so the default) for an input with a default left out. */
static void named_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  NamedCtx *c = (NamedCtx *)ctx;
  if (!n || c->p->has_error)
    return;
  ast_each_child(n, named_slot, ctx);
  if (n->type != AST_EXPR_CALL || n->as.call_expr.builtin_only)
    return;
  char msg[400];
  const char *fname = n->as.call_expr.func_name;
  ASTNode *fn = fname ? find_top_function(c->prog, fname) : NULL;
  bool is_varfn = fn && (fn->as.func_def.vararg_idx >= 0 || fn->as.func_def.kwarg_idx >= 0);
  if (!n->as.call_expr.arg_names && !is_varfn)
    return;
  if (!fn) {
    snprintf(msg, sizeof(msg),
             "Inputs by name work with functions written in the program, and '%s' is not one. "
             "Give its inputs in order instead.", fname ? fname : "");
    set_error(c->p, msg, n->line);
    return;
  }
  int own = fn->as.func_def.param_count;
  int va = fn->as.func_def.vararg_idx;
  int kwa = fn->as.func_def.kwarg_idx;
  int fixed = (va >= 0 && va < own) ? va : ((kwa >= 0 && kwa < own) ? kwa : own);
  int lo = fn->as.func_def.has_defaults ? fn->as.func_def.min_count : fixed;
  if (lo > fixed)
    lo = fixed;
  ASTNode **args = (ASTNode **)calloc((size_t)(own > 0 ? own : 1), sizeof(ASTNode *));
  ASTNode **va_elems = NULL;
  int nva = 0, cap_va = 0;
  char **kw_keys = NULL;
  ASTNode **kw_vals = NULL;
  int nkw = 0, cap_kw = 0;
  bool seen_name = false;
  for (int i = 0; i < n->as.call_expr.arg_count; i++) {
    const char *an = n->as.call_expr.arg_names ? n->as.call_expr.arg_names[i] : NULL;
    if (an) {
      seen_name = true;
      int at = -1;
      for (int k = 0; k < fixed; k++)
        if (strcmp(fn->as.func_def.params[k], an) == 0)
          at = k;
      if (at < 0) {
        if (kwa >= 0) {
          if (nkw >= cap_kw) {
            cap_kw = cap_kw ? cap_kw * 2 : 4;
            kw_keys = (char **)realloc(kw_keys, sizeof(char *) * (size_t)cap_kw);
            kw_vals = (ASTNode **)realloc(kw_vals, sizeof(ASTNode *) * (size_t)cap_kw);
          }
          kw_keys[nkw] = enlng_strdup(an);
          kw_vals[nkw] = n->as.call_expr.args[i];
          nkw++;
          continue;
        }
        snprintf(msg, sizeof(msg), "'%s' has no input called '%s'.", fname, an);
        set_error(c->p, msg, n->line);
        return;
      }
      if (args[at]) {
        snprintf(msg, sizeof(msg), "The input '%s' of '%s' is given twice.",
                 fn->as.func_def.params[at], fname);
        set_error(c->p, msg, n->line);
        return;
      }
      args[at] = n->as.call_expr.args[i];
    } else {
      if (seen_name) {
        set_error(c->p, "Inputs given by name come after the ones given in order.", n->line);
        return;
      }
      if (i < fixed) {
        if (args[i]) {
          snprintf(msg, sizeof(msg), "The input '%s' of '%s' is given twice.",
                   fn->as.func_def.params[i], fname);
          set_error(c->p, msg, n->line);
          return;
        }
        args[i] = n->as.call_expr.args[i];
      } else if (va >= 0) {
        if (nva >= cap_va) {
          cap_va = cap_va ? cap_va * 2 : 4;
          va_elems = (ASTNode **)realloc(va_elems, sizeof(ASTNode *) * (size_t)cap_va);
        }
        va_elems[nva++] = n->as.call_expr.args[i];
      } else {
        snprintf(msg, sizeof(msg), "'%s' takes %d input%s but was given more.", fname, fixed,
                 fixed == 1 ? "" : "s");
        set_error(c->p, msg, n->line);
        return;
      }
    }
  }
  for (int k = 0; k < fixed; k++) {
    if (!args[k]) {
      if (k < lo) {
        snprintf(msg, sizeof(msg), "'%s' needs its input '%s'.", fname, fn->as.func_def.params[k]);
        set_error(c->p, msg, n->line);
        return;
      }
      args[k] = ast_new(AST_EXPR_LITERAL_NULL, n->line);
    }
  }
  if (va >= 0) {
    ASTNode *vl = ast_new(AST_EXPR_LIST_LITERAL, n->line);
    vl->as.list_literal.elements = va_elems;
    vl->as.list_literal.count = nva;
    args[va] = vl;
  }
  if (kwa >= 0) {
    ASTNode *km = ast_new(AST_EXPR_MAP_LITERAL, n->line);
    km->as.map_literal.keys = kw_keys;
    km->as.map_literal.values = kw_vals;
    km->as.map_literal.count = nkw;
    args[kwa] = km;
  }
  int count = is_varfn ? own : fixed;
  if (!is_varfn) {
    while (count > lo && args[count - 1]->type == AST_EXPR_LITERAL_NULL)
      count--;
  }
  n->as.call_expr.args = args;
  n->as.call_expr.arg_count = count;
  n->as.call_expr.arg_names = NULL;
}

static void resolve_named_inputs(Parser *p, ASTNode *prog) {
  NamedCtx c = {p, prog};
  for (int i = 0; i < prog->as.program.count && !p->has_error; i++)
    named_slot(&prog->as.program.statements[i], &c);
}

/* ---------------------------------------------------------------------
 * Kinds known before the program runs
 *
 * `check that value is a number` at the start of a function says what kind
 * of value each call must give. When a call gives a value whose kind is
 * clear from the file alone (written out, or a top-level name remembered
 * once from such a value), a wrong kind is reported before anything runs.
 * Every other value is still checked while the program runs.
 * ------------------------------------------------------------------ */
typedef struct {
  NameSet seen, twice;    /* names given a value anywhere, and more than once */
  NameSet names;          /* top-level names remembered once, with a known kind */
  const char **kinds;     /* the kind of each of those */
  int nkinds, capkinds;
} KindCtx;

/* Notes every name that gets a value anywhere in the program. */
static void kind_note(KindCtx *k, const char *name) {
  if (!name)
    return;
  if (ns_has(&k->seen, name))
    ns_add(&k->twice, name);
  else
    ns_add(&k->seen, name);
}

static void kind_assign_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  KindCtx *k = (KindCtx *)ctx;
  if (!n)
    return;
  switch (n->type) {
  case AST_DECLARATION: kind_note(k, n->as.decl.name); break;
  case AST_MUTATION: kind_note(k, n->as.mutation.name); break;
  case AST_FOR_RANGE: kind_note(k, n->as.for_range.var_name); break;
  case AST_FOR_PAIR: kind_note(k, n->as.for_pair.pair_name); break;
  case AST_FOR_EACH: kind_note(k, n->as.for_each.item_name); break;
  case AST_TRY: kind_note(k, n->as.try_stmt.err_name); break;
  case AST_ASK: kind_note(k, n->as.ask_stmt.var_name); break;
  case AST_SWAP:
    kind_note(k, n->as.swap_stmt.pair_name);
    if (n->as.swap_stmt.left && n->as.swap_stmt.left->type == AST_EXPR_VARIABLE)
      kind_note(k, n->as.swap_stmt.left->as.variable.name);
    if (n->as.swap_stmt.right && n->as.swap_stmt.right->type == AST_EXPR_VARIABLE)
      kind_note(k, n->as.swap_stmt.right->as.variable.name);
    break;
  case AST_FUNCTION:
    kind_note(k, n->as.func_def.name);
    for (int i = 0; i < n->as.func_def.param_count; i++)
      kind_note(k, n->as.func_def.params[i]);
    break;
  default: break;
  }
  ast_each_child(n, kind_assign_slot, ctx);
}

static bool kind_fits(const char *have, const char *want);

/* The kind a value surely has, or NULL when only running it can tell. */
static const char *known_kind(ASTNode *e, KindCtx *k) {
  if (!e)
    return NULL;
  switch (e->type) {
  case AST_EXPR_LITERAL_INT: return "whole number";
  case AST_EXPR_LITERAL_FLOAT: return "decimal";
  case AST_EXPR_LITERAL_STRING: return "text";
  case AST_EXPR_LITERAL_BOOL: return "true/false";
  case AST_EXPR_LIST_LITERAL: return "list";
  case AST_EXPR_MAP_LITERAL: return "map";
  case AST_EXPR_LAMBDA: return "function";
  case AST_EXPR_CALL:
    return e->as.call_expr.func_name && strcmp(e->as.call_expr.func_name, "to_text") == 0 &&
                   !ns_has(&k->seen, "to_text")
               ? "text"
               : NULL;
  case AST_EXPR_BINARY: {
    /* text joined to text or a number, as f"..." makes */
    const char *l = known_kind(e->as.binary_expr.left, k);
    const char *r = known_kind(e->as.binary_expr.right, k);
    if (e->as.binary_expr.op != ENLNG_TOKEN_ADD || !l || !r)
      return NULL;
    bool lt = strcmp(l, "text") == 0, rt = strcmp(r, "text") == 0;
    return (lt && (rt || kind_fits(r, "number"))) || (rt && kind_fits(l, "number")) ? "text" : NULL;
  }
  case AST_EXPR_VARIABLE:
    for (int i = 0; i < k->nkinds; i++)
      if (strcmp(k->names.v[i], e->as.variable.name) == 0)
        return k->kinds[i];
    return NULL;
  default: return NULL;
  }
}

/* Does a value of kind `have` pass `check that it is a <want>`? */
static bool kind_fits(const char *have, const char *want) {
  if (strcmp(want, "number") == 0)
    return strcmp(have, "whole number") == 0 ||
           strcmp(have, "small number") == 0 ||
           strcmp(have, "unsigned whole number") == 0 ||
           strcmp(have, "decimal") == 0 ||
           strcmp(have, "small float") == 0;
  if (strcmp(want, "whole number") == 0)
    return strcmp(have, "whole number") == 0 ||
           strcmp(have, "small number") == 0 ||
           strcmp(have, "unsigned whole number") == 0;
  if (strcmp(want, "small number") == 0)
    return strcmp(have, "small number") == 0 ||
           strcmp(have, "whole number") == 0;
  if (strcmp(want, "unsigned whole number") == 0)
    return strcmp(have, "unsigned whole number") == 0 ||
           strcmp(have, "whole number") == 0 ||
           strcmp(have, "small number") == 0;
  if (strcmp(want, "small float") == 0)
    return strcmp(have, "small float") == 0 ||
           strcmp(have, "decimal") == 0 ||
           strcmp(have, "whole number") == 0 ||
           strcmp(have, "small number") == 0;
  if (strcmp(want, "boolean") == 0)
    return strcmp(have, "boolean") == 0 ||
           strcmp(have, "true/false") == 0;
  if (strcmp(want, "pointer") == 0)
    return strcmp(have, "pointer") == 0 ||
           strcmp(have, "whole number") == 0 ||
           strcmp(have, "small number") == 0 ||
           strcmp(have, "unsigned whole number") == 0 ||
           strcmp(have, "bytes") == 0;
  return strcmp(have, want) == 0;
}

static const char *kind_words(const char *kind) {
  if (strcmp(kind, "text") == 0 || strcmp(kind, "true/false") == 0 ||
      strcmp(kind, "bytes") == 0)
    return kind;
  if (strcmp(kind, "whole number") == 0)
    return "a whole number";
  if (strcmp(kind, "small number") == 0)
    return "a small number";
  if (strcmp(kind, "unsigned whole number") == 0)
    return "an unsigned whole number";
  if (strcmp(kind, "number") == 0)
    return "a number";
  if (strcmp(kind, "decimal") == 0)
    return "a decimal";
  if (strcmp(kind, "small float") == 0)
    return "a small float";
  if (strcmp(kind, "boolean") == 0)
    return "a boolean";
  if (strcmp(kind, "list") == 0)
    return "a list";
  if (strcmp(kind, "map") == 0)
    return "a map";
  if (strcmp(kind, "pointer") == 0)
    return "a pointer";
  return "a function";
}

/* The kind `check that <input> is a <kind>` asks of one input, when the
 * statement is such a check. */
static const char *kind_check_of(ASTNode *st, ASTNode *fn, int *param) {
  if (!st || st->type != AST_WHEN || st->as.when_stmt.else_count != 0 ||
      st->as.when_stmt.then_count != 1 || st->as.when_stmt.then_body[0]->type != AST_FAIL)
    return NULL;
  ASTNode *c = st->as.when_stmt.condition;
  if (!c || c->type != AST_EXPR_UNARY || c->as.unary_expr.op != ENLNG_TOKEN_NOT)
    return NULL;
  c = c->as.unary_expr.operand;
  if (!c || c->type != AST_EXPR_CALL || strcmp(c->as.call_expr.func_name, "is_kind") != 0 ||
      c->as.call_expr.arg_count != 2 || c->as.call_expr.args[0]->type != AST_EXPR_VARIABLE ||
      c->as.call_expr.args[1]->type != AST_EXPR_LITERAL_STRING)
    return NULL;
  for (int i = 0; i < fn->as.func_def.param_count; i++)
    if (strcmp(fn->as.func_def.params[i], c->as.call_expr.args[0]->as.variable.name) == 0) {
      *param = i;
      return c->as.call_expr.args[1]->as.literal.string_val;
    }
  return NULL;
}

typedef struct {
  Parser *p;
  ASTNode *prog;
  KindCtx *k;
} KindCallCtx;

static void kind_call_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  KindCallCtx *c = (KindCallCtx *)ctx;
  if (!n || c->p->has_error)
    return;
  ast_each_child(n, kind_call_slot, ctx);
  if (n->type != AST_EXPR_CALL || !n->as.call_expr.func_name ||
      ns_has(&c->k->twice, n->as.call_expr.func_name))
    return;
  ASTNode *fn = find_top_function(c->prog, n->as.call_expr.func_name);
  if (!fn)
    return;
  /* the checks at the start of the function run before anything else in it,
     after any leading default-fill checks */
  int first = 0;
  if (fn->as.func_def.has_defaults) {
    int max_nd = fn->as.func_def.param_count - fn->as.func_def.hidden_count - fn->as.func_def.min_count;
    if (max_nd < 0) max_nd = 0;
    while (first < fn->as.func_def.body_count && first < max_nd) {
      ASTNode *st = fn->as.func_def.body[first];
      if (!st || st->type != AST_WHEN || st->as.when_stmt.else_count != 0 ||
          st->as.when_stmt.then_count != 1 || !st->as.when_stmt.condition ||
          st->as.when_stmt.condition->type != AST_EXPR_BINARY ||
          st->as.when_stmt.condition->as.binary_expr.op != ENLNG_TOKEN_EQ)
        break;
      first++;
    }
  }
  for (int s = first; s < fn->as.func_def.body_count && !c->p->has_error; s++) {
    int at = -1;
    const char *want = kind_check_of(fn->as.func_def.body[s], fn, &at);
    if (!want)
      break;
    if (at >= n->as.call_expr.arg_count)
      continue;
    const char *have = known_kind(n->as.call_expr.args[at], c->k);
    if (!have || kind_fits(have, want))
      continue;
    char msg[500];
    snprintf(msg, sizeof(msg),
             "'%s' checks that its input '%s' is %s, but this gives it %s.",
             fn->as.func_def.name, fn->as.func_def.params[at], kind_words(want),
             kind_words(have));
    set_error(c->p, msg, n->line);
  }
}

static void check_kinds(Parser *p, ASTNode *prog) {
  KindCtx k = {0};
  for (int i = 0; i < prog->as.program.count; i++)
    kind_assign_slot(&prog->as.program.statements[i], &k);
  for (int i = 0; i < prog->as.program.count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (s->type != AST_DECLARATION || ns_has(&k.twice, s->as.decl.name))
      continue;
    const char *kind = known_kind(s->as.decl.init_expr, &k);
    if (!kind)
      continue;
    ns_add(&k.names, s->as.decl.name);
    if (k.nkinds >= k.capkinds) {
      k.capkinds = k.capkinds ? k.capkinds * 2 : 16;
      k.kinds = (const char **)realloc((void *)k.kinds, sizeof(char *) * (size_t)k.capkinds);
    }
    k.kinds[k.nkinds++] = kind;
  }
  KindCallCtx c = {p, prog, &k};
  for (int i = 0; i < prog->as.program.count && !p->has_error; i++)
    kind_call_slot(&prog->as.program.statements[i], &c);
  free(k.seen.v);
  free(k.twice.v);
  free(k.names.v);
  free((void *)k.kinds);
}

/* ---------------------------------------------------------------------
 * Generator State-Machine Lowering (`yield` / `produce`)
 * ------------------------------------------------------------------ */
static void gen_has_yield_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  bool *found = (bool *)ctx;
  if (!n || *found)
    return;
  if (n->type == AST_FUNCTION || n->type == AST_EXPR_LAMBDA)
    return;
  if (n->type == AST_YIELD) {
    *found = true;
    return;
  }
  ast_each_child(n, gen_has_yield_slot, ctx);
}

static bool gen_fn_has_yield(ASTNode *fn) {
  if (!fn || fn->type != AST_FUNCTION || fn->as.func_def.is_ffi)
    return false;
  bool found = false;
  ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, gen_has_yield_slot, &found);
  return found;
}

typedef struct {
  bool in_loop;
  bool split;
} GenNeedCtx;

static void gen_need_split_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  GenNeedCtx *c = (GenNeedCtx *)ctx;
  if (!n || c->split)
    return;
  if (n->type == AST_FUNCTION || n->type == AST_EXPR_LAMBDA)
    return;
  if (n->type == AST_YIELD || n->type == AST_GIVE ||
      (c->in_loop && (n->type == AST_STOP || n->type == AST_SKIP))) {
    c->split = true;
    return;
  }
  ast_each_child(n, gen_need_split_slot, ctx);
}

static bool gen_stmt_needs_split(ASTNode *st, bool in_loop) {
  GenNeedCtx c = {in_loop, false};
  gen_need_split_slot(&st, &c);
  return c.split;
}

typedef struct {
  ASTNode **stmts;
  int count;
  int cap;
  bool terminated;
} GenBlock;

typedef struct {
  char **slots; /* slot 0 = "__gpc" */
  int nslots;
  int cap_slots;
  NameSet globals;
  GenBlock *blocks;
  int nblocks;
  int cap_blocks;
  int hidden_k;
} GenCtx;

static int gen_slot_of(GenCtx *ctx, const char *name) {
  if (!name || ns_has(&ctx->globals, name))
    return -1;
  for (int i = 1; i < ctx->nslots; i++)
    if (strcmp(ctx->slots[i], name) == 0)
      return i;
  return -1;
}

static int gen_alloc_slot(GenCtx *ctx, const char *name) {
  int ex = gen_slot_of(ctx, name);
  if (ex >= 0)
    return ex;
  if (ctx->nslots >= ctx->cap_slots) {
    ctx->cap_slots = ctx->cap_slots ? ctx->cap_slots * 2 : 16;
    ctx->slots = (char **)realloc(ctx->slots, sizeof(char *) * (size_t)ctx->cap_slots);
  }
  ctx->slots[ctx->nslots] = enlng_strdup(name);
  return ctx->nslots++;
}

static int gen_alloc_hidden_slot(GenCtx *ctx, const char *prefix) {
  char buf[64];
  snprintf(buf, sizeof(buf), "%s_%d", prefix, ++ctx->hidden_k);
  return gen_alloc_slot(ctx, buf);
}

static int gen_new_block(GenCtx *ctx) {
  if (ctx->nblocks >= ctx->cap_blocks) {
    ctx->cap_blocks = ctx->cap_blocks ? ctx->cap_blocks * 2 : 16;
    ctx->blocks = (GenBlock *)realloc(ctx->blocks, sizeof(GenBlock) * (size_t)ctx->cap_blocks);
  }
  int id = ctx->nblocks++;
  memset(&ctx->blocks[id], 0, sizeof(GenBlock));
  return id;
}

static void gen_blk_add(GenCtx *ctx, int bid, ASTNode *st) {
  if (!st || bid < 0)
    return;
  GenBlock *b = &ctx->blocks[bid];
  if (b->terminated)
    return;
  if (b->count >= b->cap) {
    b->cap = b->cap ? b->cap * 2 : 8;
    b->stmts = (ASTNode **)realloc(b->stmts, sizeof(ASTNode *) * (size_t)b->cap);
  }
  b->stmts[b->count++] = st;
}

static ASTNode *gen_slot_get(int slot, int line) {
  ASTNode *idx = ast_new(AST_EXPR_INDEX, line);
  idx->as.index_expr.arr_name = enlng_strdup("__gstate");
  idx->as.index_expr.index_expr = int_node(slot, line);
  return idx;
}

static ASTNode *gen_slot_set(int slot, ASTNode *val, EnlngTokenType op, int line) {
  ASTNode *im = ast_new(AST_INDEX_MUTATION, line);
  im->as.index_mutation.arr_name = enlng_strdup("__gstate");
  im->as.index_mutation.index_expr = int_node(slot, line);
  im->as.index_mutation.op = op;
  im->as.index_mutation.val_expr = val;
  return im;
}

typedef struct {
  GenCtx *g;
  const NameSet *shadow;
} GenRwCtx;

static void gen_rewrite_slot(ASTNode **slot, void *ctx);

static void gen_rewrite_with_shadow(GenCtx *g, ASTNode *fn, const NameSet *parent_shadow) {
  if (!fn || fn->type != AST_FUNCTION)
    return;
  NameSet sh = {0};
  for (int i = 0; i < parent_shadow->n; i++)
    ns_add(&sh, parent_shadow->v[i]);
  for (int i = 0; i < fn->as.func_def.param_count; i++)
    ns_add(&sh, fn->as.func_def.params[i]);
  ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, global_slot, &sh);
  for (int i = 0; i < fn->as.func_def.body_count; i++) {
    ASTNode *st = fn->as.func_def.body[i];
    if (st && st->type == AST_FUNCTION && st->as.func_def.name)
      ns_add(&sh, st->as.func_def.name);
  }
  GenRwCtx rc = {g, &sh};
  ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count, gen_rewrite_slot, &rc);
  free(sh.v);
}

static int gen_rw_slot_of(GenRwCtx *c, const char *name) {
  if (!name || ns_has(c->shadow, name))
    return -1;
  return gen_slot_of(c->g, name);
}

static void gen_rewrite_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  GenRwCtx *c = (GenRwCtx *)ctx;
  if (!n)
    return;
  if (n->type == AST_FUNCTION) {
    gen_rewrite_with_shadow(c->g, n, c->shadow);
    return;
  }
  if (n->type == AST_EXPR_LAMBDA) {
    gen_rewrite_with_shadow(c->g, n->as.lambda_expr.fn, c->shadow);
    return;
  }
  ast_each_child(n, gen_rewrite_slot, ctx);
  switch (n->type) {
  case AST_DECLARATION: {
    int s = gen_rw_slot_of(c, n->as.decl.name);
    if (s >= 0) {
      ASTNode *init = n->as.decl.init_expr ? n->as.decl.init_expr
                                           : ast_new(AST_EXPR_LITERAL_NULL, n->line);
      if (n->as.decl.is_frozen)
        init = call1("deep_copy", init, n->line);
      *slot = gen_slot_set(s, init, ENLNG_TOKEN_ASSIGN, n->line);
    }
    break;
  }
  case AST_MUTATION: {
    int s = gen_rw_slot_of(c, n->as.mutation.name);
    if (s >= 0) {
      *slot = gen_slot_set(s, n->as.mutation.val_expr, n->as.mutation.op, n->line);
    }
    break;
  }
  case AST_EXPR_VARIABLE: {
    int s = gen_rw_slot_of(c, n->as.variable.name);
    if (s >= 0)
      *slot = gen_slot_get(s, n->line);
    break;
  }
  case AST_EXPR_INDEX: {
    int s = (!n->as.index_expr.target && n->as.index_expr.arr_name)
                ? gen_rw_slot_of(c, n->as.index_expr.arr_name)
                : -1;
    if (s >= 0) {
      n->as.index_expr.target = gen_slot_get(s, n->line);
      n->as.index_expr.arr_name = NULL;
    }
    break;
  }
  case AST_EXPR_FIELD: {
    int s = (!n->as.field_expr.target && n->as.field_expr.obj_name)
                ? gen_rw_slot_of(c, n->as.field_expr.obj_name)
                : -1;
    if (s >= 0) {
      n->as.field_expr.target = gen_slot_get(s, n->line);
      n->as.field_expr.obj_name = NULL;
    }
    break;
  }
  case AST_INDEX_MUTATION: {
    int s = (!n->as.index_mutation.target_expr && n->as.index_mutation.arr_name)
                ? gen_rw_slot_of(c, n->as.index_mutation.arr_name)
                : -1;
    if (s >= 0) {
      n->as.index_mutation.target_expr = gen_slot_get(s, n->line);
      n->as.index_mutation.arr_name = NULL;
    }
    break;
  }
  case AST_FOR_EACH: {
    int s = (!n->as.for_each.list_expr && n->as.for_each.list_name)
                ? gen_rw_slot_of(c, n->as.for_each.list_name)
                : -1;
    if (s >= 0) {
      n->as.for_each.list_expr = gen_slot_get(s, n->line);
      n->as.for_each.list_name = enlng_strdup("_each_coll");
    }
    break;
  }
  case AST_EXPR_CALL: {
    int s = (!n->as.call_expr.builtin_only && n->as.call_expr.func_name)
                ? gen_rw_slot_of(c, n->as.call_expr.func_name)
                : -1;
    if (s >= 0) {
      ASTNode *arglist = ast_new(AST_EXPR_LIST_LITERAL, n->line);
      arglist->as.list_literal.elements = n->as.call_expr.args;
      arglist->as.list_literal.count = n->as.call_expr.arg_count;
      *slot = call2_bi("__call_val", gen_slot_get(s, n->line), arglist, n->line);
    }
    break;
  }
  default:
    break;
  }
}

static ASTNode *gen_rewrite_node(GenCtx *ctx, ASTNode *n) {
  if (!n)
    return NULL;
  NameSet none = {0};
  GenRwCtx rc = {ctx, &none};
  gen_rewrite_slot(&n, &rc);
  return n;
}

static void gen_finish_goto(GenCtx *ctx, int blk, int target_blk) {
  if (blk < 0 || ctx->blocks[blk].terminated)
    return;
  gen_blk_add(ctx, blk, gen_slot_set(0, int_node(target_blk, 1), ENLNG_TOKEN_ASSIGN, 1));
  ctx->blocks[blk].terminated = true;
}

static void gen_finish_branch(GenCtx *ctx, int blk, ASTNode *cond, int t_blk, int f_blk, int line) {
  if (blk < 0 || ctx->blocks[blk].terminated)
    return;
  ASTNode *w = ast_new(AST_WHEN, line);
  w->as.when_stmt.condition = cond;
  w->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *));
  w->as.when_stmt.then_body[0] = gen_slot_set(0, int_node(t_blk, line), ENLNG_TOKEN_ASSIGN, line);
  w->as.when_stmt.then_count = 1;
  w->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *));
  w->as.when_stmt.else_body[0] = gen_slot_set(0, int_node(f_blk, line), ENLNG_TOKEN_ASSIGN, line);
  w->as.when_stmt.else_count = 1;
  gen_blk_add(ctx, blk, w);
  ctx->blocks[blk].terminated = true;
}

static void gen_finish_ret(GenCtx *ctx, int blk, int line) {
  if (blk < 0 || ctx->blocks[blk].terminated)
    return;
  gen_blk_add(ctx, blk, gen_slot_set(0, int_node(-1, line), ENLNG_TOKEN_ASSIGN, line));
  ASTNode *pair = ast_new(AST_EXPR_LIST_LITERAL, line);
  pair->as.list_literal.count = 2;
  pair->as.list_literal.elements = (ASTNode **)malloc(sizeof(ASTNode *) * 2);
  pair->as.list_literal.elements[0] = bool_node(false, line);
  pair->as.list_literal.elements[1] = ast_new(AST_EXPR_LITERAL_NULL, line);
  ASTNode *g = ast_new(AST_GIVE, line);
  g->as.give_stmt.expr = pair;
  gen_blk_add(ctx, blk, g);
  ctx->blocks[blk].terminated = true;
}

static void gen_finish_yield(GenCtx *ctx, int blk, ASTNode *expr, int next_blk, int line) {
  if (blk < 0 || ctx->blocks[blk].terminated)
    return;
  gen_blk_add(ctx, blk, gen_slot_set(0, int_node(next_blk, line), ENLNG_TOKEN_ASSIGN, line));
  ASTNode *pair = ast_new(AST_EXPR_LIST_LITERAL, line);
  pair->as.list_literal.count = 2;
  pair->as.list_literal.elements = (ASTNode **)malloc(sizeof(ASTNode *) * 2);
  pair->as.list_literal.elements[0] = bool_node(true, line);
  pair->as.list_literal.elements[1] = expr ? expr : ast_new(AST_EXPR_LITERAL_NULL, line);
  ASTNode *g = ast_new(AST_GIVE, line);
  g->as.give_stmt.expr = pair;
  gen_blk_add(ctx, blk, g);
  ctx->blocks[blk].terminated = true;
}

static void gen_lower_stmts(GenCtx *ctx, ASTNode **stmts, int count,
                            int cur_blk, int next_blk, int brk_blk, int cont_blk) {
  bool in_loop = (brk_blk >= 0 || cont_blk >= 0);
  for (int i = 0; i < count; i++) {
    ASTNode *s = stmts[i];
    if (!s || ctx->blocks[cur_blk].terminated)
      continue;
    if (!gen_stmt_needs_split(s, in_loop)) {
      gen_blk_add(ctx, cur_blk, gen_rewrite_node(ctx, s));
      continue;
    }
    int fall_blk = (i == count - 1) ? next_blk : gen_new_block(ctx);
    switch (s->type) {
    case AST_YIELD: {
      ASTNode *e = s->as.yield_stmt.expr ? gen_rewrite_node(ctx, s->as.yield_stmt.expr) : NULL;
      gen_finish_yield(ctx, cur_blk, e, fall_blk, s->line);
      break;
    }
    case AST_STOP:
      if (brk_blk >= 0)
        gen_finish_goto(ctx, cur_blk, brk_blk);
      else
        gen_finish_ret(ctx, cur_blk, s->line);
      return;
    case AST_SKIP:
      if (cont_blk >= 0)
        gen_finish_goto(ctx, cur_blk, cont_blk);
      else
        gen_finish_ret(ctx, cur_blk, s->line);
      return;
    case AST_GIVE:
      gen_finish_ret(ctx, cur_blk, s->line);
      return;
    case AST_WHEN: {
      ASTNode *cond = gen_rewrite_node(ctx, s->as.when_stmt.condition);
      int t_blk = gen_new_block(ctx);
      int e_blk = (s->as.when_stmt.else_count > 0) ? gen_new_block(ctx) : fall_blk;
      gen_finish_branch(ctx, cur_blk, cond, t_blk, e_blk, s->line);
      gen_lower_stmts(ctx, s->as.when_stmt.then_body, s->as.when_stmt.then_count,
                      t_blk, fall_blk, brk_blk, cont_blk);
      if (s->as.when_stmt.else_count > 0) {
        gen_lower_stmts(ctx, s->as.when_stmt.else_body, s->as.when_stmt.else_count,
                        e_blk, fall_blk, brk_blk, cont_blk);
      }
      break;
    }
    case AST_REPEAT_WHILE:
    case AST_REPEAT_UNTIL: {
      int cond_blk = gen_new_block(ctx);
      int body_blk = gen_new_block(ctx);
      ASTNode *cond = gen_rewrite_node(ctx, s->as.repeat_loop.condition);
      if (s->type == AST_REPEAT_UNTIL)
        cond = not_node(cond, s->line);
      gen_finish_goto(ctx, cur_blk, cond_blk);
      gen_finish_branch(ctx, cond_blk, cond, body_blk, fall_blk, s->line);
      gen_lower_stmts(ctx, s->as.repeat_loop.body, s->as.repeat_loop.body_count,
                      body_blk, cond_blk, fall_blk, cond_blk);
      break;
    }
    case AST_FOR_RANGE: {
      int var_slot = gen_alloc_slot(ctx, s->as.for_range.var_name);
      int end_slot = gen_alloc_hidden_slot(ctx, "__gend");
      int step_slot = gen_alloc_hidden_slot(ctx, "__gstepv");
      ASTNode *st = gen_rewrite_node(ctx, s->as.for_range.start_expr);
      ASTNode *en = gen_rewrite_node(ctx, s->as.for_range.end_expr);
      ASTNode *sp = s->as.for_range.step_expr
                        ? gen_rewrite_node(ctx, s->as.for_range.step_expr)
                        : int_node(1, s->line);
      gen_blk_add(ctx, cur_blk, gen_slot_set(var_slot, st, ENLNG_TOKEN_ASSIGN, s->line));
      gen_blk_add(ctx, cur_blk, gen_slot_set(end_slot, en, ENLNG_TOKEN_ASSIGN, s->line));
      gen_blk_add(ctx, cur_blk, gen_slot_set(step_slot, sp, ENLNG_TOKEN_ASSIGN, s->line));
      int cond_blk = gen_new_block(ctx);
      int body_blk = gen_new_block(ctx);
      int step_blk = gen_new_block(ctx);
      gen_finish_goto(ctx, cur_blk, cond_blk);
      ASTNode *pos_c = binary_node(
          ENLNG_TOKEN_AND,
          binary_node(ENLNG_TOKEN_GT, gen_slot_get(step_slot, s->line), int_node(0, s->line), s->line),
          binary_node(ENLNG_TOKEN_LTE, gen_slot_get(var_slot, s->line), gen_slot_get(end_slot, s->line), s->line),
          s->line);
      ASTNode *neg_c = binary_node(
          ENLNG_TOKEN_AND,
          binary_node(ENLNG_TOKEN_LT, gen_slot_get(step_slot, s->line), int_node(0, s->line), s->line),
          binary_node(ENLNG_TOKEN_GTE, gen_slot_get(var_slot, s->line), gen_slot_get(end_slot, s->line), s->line),
          s->line);
      gen_finish_branch(ctx, cond_blk, binary_node(ENLNG_TOKEN_OR, pos_c, neg_c, s->line),
                        body_blk, fall_blk, s->line);
      gen_blk_add(ctx, step_blk,
                  gen_slot_set(var_slot, gen_slot_get(step_slot, s->line), ENLNG_TOKEN_INC_BY, s->line));
      gen_finish_goto(ctx, step_blk, cond_blk);
      gen_lower_stmts(ctx, s->as.for_range.body, s->as.for_range.body_count,
                      body_blk, step_blk, fall_blk, step_blk);
      break;
    }
    case AST_FOR_EACH: {
      int item_slot = gen_alloc_slot(ctx, s->as.for_each.item_name);
      int coll_slot = gen_alloc_hidden_slot(ctx, "__gcoll");
      int idx_slot = gen_alloc_hidden_slot(ctx, "__gidx");
      ASTNode *src = s->as.for_each.list_expr
                         ? gen_rewrite_node(ctx, s->as.for_each.list_expr)
                         : gen_slot_get(gen_alloc_slot(ctx, s->as.for_each.list_name), s->line);
      /* Convert map/text eagerly via pairs/split? Keep generators intact, convert maps via keys() / strings via split() */
      gen_blk_add(ctx, cur_blk, gen_slot_set(coll_slot, src, ENLNG_TOKEN_ASSIGN, s->line));
      /* If map -> keys(coll), if text -> split(coll, "") */
      ASTNode *is_m = call2("is_kind", gen_slot_get(coll_slot, s->line), str_node("map", s->line), s->line);
      ASTNode *wm = ast_new(AST_WHEN, s->line);
      wm->as.when_stmt.condition = is_m;
      wm->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *));
      wm->as.when_stmt.then_body[0] = gen_slot_set(coll_slot, call1("keys", gen_slot_get(coll_slot, s->line), s->line), ENLNG_TOKEN_ASSIGN, s->line);
      wm->as.when_stmt.then_count = 1;
      ASTNode *wt = ast_new(AST_WHEN, s->line);
      wt->as.when_stmt.condition = call2("is_kind", gen_slot_get(coll_slot, s->line), str_node("text", s->line), s->line);
      wt->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *));
      wt->as.when_stmt.then_body[0] = gen_slot_set(coll_slot, call2("split", gen_slot_get(coll_slot, s->line), str_node("", s->line), s->line), ENLNG_TOKEN_ASSIGN, s->line);
      wt->as.when_stmt.then_count = 1;
      wm->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *));
      wm->as.when_stmt.else_body[0] = wt;
      wm->as.when_stmt.else_count = 1;
      gen_blk_add(ctx, cur_blk, wm);
      gen_blk_add(ctx, cur_blk, gen_slot_set(idx_slot, int_node(0, s->line), ENLNG_TOKEN_ASSIGN, s->line));

      int cond_blk = gen_new_block(ctx);
      int body_blk = gen_new_block(ctx);
      gen_finish_goto(ctx, cur_blk, cond_blk);

      /* In cond_blk: handle nested generator OR list iteration */
      ASTNode *is_gen = call2("is_kind", gen_slot_get(coll_slot, s->line), str_node("generator", s->line), s->line);
      ASTNode *wdisp = ast_new(AST_WHEN, s->line);
      wdisp->as.when_stmt.condition = is_gen;

      /* Generator branch */
      char *gv = hidden_name("gnxt");
      ASTNode *wg_done = ast_new(AST_WHEN, s->line);
      wg_done->as.when_stmt.condition = call1("gen_done", gen_slot_get(coll_slot, s->line), s->line);
      wg_done->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *));
      wg_done->as.when_stmt.then_body[0] = gen_slot_set(0, int_node(fall_blk, s->line), ENLNG_TOKEN_ASSIGN, s->line);
      wg_done->as.when_stmt.then_count = 1;
      wg_done->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *) * 2);
      wg_done->as.when_stmt.else_body[0] = gen_slot_set(item_slot, var_node(gv, s->line), ENLNG_TOKEN_ASSIGN, s->line);
      wg_done->as.when_stmt.else_body[1] = gen_slot_set(0, int_node(body_blk, s->line), ENLNG_TOKEN_ASSIGN, s->line);
      wg_done->as.when_stmt.else_count = 2;
      wdisp->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *) * 2);
      wdisp->as.when_stmt.then_body[0] = decl_node(gv, call1("next", gen_slot_get(coll_slot, s->line), s->line), false, s->line);
      wdisp->as.when_stmt.then_body[1] = wg_done;
      wdisp->as.when_stmt.then_count = 2;

      /* List branch */
      ASTNode *wl = ast_new(AST_WHEN, s->line);
      wl->as.when_stmt.condition = binary_node(ENLNG_TOKEN_LT, gen_slot_get(idx_slot, s->line),
                                               call1("len", gen_slot_get(coll_slot, s->line), s->line), s->line);
      ASTNode *elem_get = ast_new(AST_EXPR_INDEX, s->line);
      elem_get->as.index_expr.target = gen_slot_get(coll_slot, s->line);
      elem_get->as.index_expr.index_expr = gen_slot_get(idx_slot, s->line);
      wl->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *) * 3);
      wl->as.when_stmt.then_body[0] = gen_slot_set(item_slot, elem_get, ENLNG_TOKEN_ASSIGN, s->line);
      wl->as.when_stmt.then_body[1] = gen_slot_set(idx_slot, int_node(1, s->line), ENLNG_TOKEN_INC_BY, s->line);
      wl->as.when_stmt.then_body[2] = gen_slot_set(0, int_node(body_blk, s->line), ENLNG_TOKEN_ASSIGN, s->line);
      wl->as.when_stmt.then_count = 3;
      wl->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *));
      wl->as.when_stmt.else_body[0] = gen_slot_set(0, int_node(fall_blk, s->line), ENLNG_TOKEN_ASSIGN, s->line);
      wl->as.when_stmt.else_count = 1;
      wdisp->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *));
      wdisp->as.when_stmt.else_body[0] = wl;
      wdisp->as.when_stmt.else_count = 1;

      gen_blk_add(ctx, cond_blk, wdisp);
      ctx->blocks[cond_blk].terminated = true;
      gen_lower_stmts(ctx, s->as.for_each.body, s->as.for_each.body_count,
                      body_blk, cond_blk, fall_blk, cond_blk);
      break;
    }
    case AST_REPEAT_TIMES: {
      int rem_slot = gen_alloc_hidden_slot(ctx, "__grem");
      ASTNode *cnt_e = gen_rewrite_node(ctx, s->as.repeat_times.count_expr);
      gen_blk_add(ctx, cur_blk, gen_slot_set(rem_slot, cnt_e, ENLNG_TOKEN_ASSIGN, s->line));
      int cond_blk = gen_new_block(ctx);
      int body_blk = gen_new_block(ctx);
      gen_finish_goto(ctx, cur_blk, cond_blk);
      ASTNode *w = ast_new(AST_WHEN, s->line);
      w->as.when_stmt.condition = binary_node(ENLNG_TOKEN_GT, gen_slot_get(rem_slot, s->line), int_node(0, s->line), s->line);
      w->as.when_stmt.then_body = (ASTNode **)malloc(sizeof(ASTNode *) * 2);
      w->as.when_stmt.then_body[0] = gen_slot_set(rem_slot, int_node(1, s->line), ENLNG_TOKEN_DEC_BY, s->line);
      w->as.when_stmt.then_body[1] = gen_slot_set(0, int_node(body_blk, s->line), ENLNG_TOKEN_ASSIGN, s->line);
      w->as.when_stmt.then_count = 2;
      w->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *));
      w->as.when_stmt.else_body[0] = gen_slot_set(0, int_node(fall_blk, s->line), ENLNG_TOKEN_ASSIGN, s->line);
      w->as.when_stmt.else_count = 1;
      gen_blk_add(ctx, cond_blk, w);
      ctx->blocks[cond_blk].terminated = true;
      gen_lower_stmts(ctx, s->as.repeat_times.body, s->as.repeat_times.body_count,
                      body_blk, cond_blk, fall_blk, cond_blk);
      break;
    }
    default:
      gen_blk_add(ctx, cur_blk, gen_rewrite_node(ctx, s));
      break;
    }
    cur_blk = fall_blk;
  }
  if (cur_blk != next_blk && !ctx->blocks[cur_blk].terminated)
    gen_finish_goto(ctx, cur_blk, next_blk);
}

static void collect_gen_declared_names(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  NameSet *s = (NameSet *)ctx;
  if (!n)
    return;
  switch (n->type) {
  case AST_DECLARATION: ns_add(s, n->as.decl.name); break;
  case AST_FOR_RANGE: ns_add(s, n->as.for_range.var_name); break;
  case AST_FOR_PAIR: ns_add(s, n->as.for_pair.pair_name); break;
  case AST_FOR_EACH: ns_add(s, n->as.for_each.item_name); break;
  case AST_TRY: ns_add(s, n->as.try_stmt.err_name); break;
  case AST_FUNCTION: ns_add(s, n->as.func_def.name); return;
  case AST_EXPR_LAMBDA: return;
  default: break;
  }
  ast_each_child(n, collect_gen_declared_names, ctx);
}

static void lower_generator_fn(ASTNode *fn, const NameSet *outer_scope) {
  if (!gen_fn_has_yield(fn))
    return;
  int split = 0;
  if (fn->as.func_def.has_defaults) {
    int max_nd = fn->as.func_def.param_count - fn->as.func_def.hidden_count - fn->as.func_def.min_count;
    if (max_nd < 0) max_nd = 0;
    while (split < fn->as.func_def.body_count && split < max_nd) {
      ASTNode *st = fn->as.func_def.body[split];
      if (!st || st->type != AST_WHEN || st->as.when_stmt.else_count != 0 ||
          st->as.when_stmt.then_count != 1 || !st->as.when_stmt.condition ||
          st->as.when_stmt.condition->type != AST_EXPR_BINARY ||
          st->as.when_stmt.condition->as.binary_expr.op != ENLNG_TOKEN_EQ)
        break;
      split++;
    }
  }
  while (split < fn->as.func_def.body_count) {
    int dummy_at = -1;
    if (!kind_check_of(fn->as.func_def.body[split], fn, &dummy_at))
      break;
    split++;
  }

  GenCtx ctx = {0};
  ctx.slots = (char **)malloc(sizeof(char *) * 16);
  ctx.cap_slots = 16;
  ctx.slots[0] = enlng_strdup("__gpc");
  ctx.nslots = 1;

  int own = fn->as.func_def.param_count - fn->as.func_def.hidden_count;
  ast_body_slots(fn->as.func_def.body + split, fn->as.func_def.body_count - split,
                 global_slot, &ctx.globals);
  NameSet fn_decls = {0}, assigned = {0};
  for (int p = 0; p < own; p++) {
    gen_alloc_slot(&ctx, fn->as.func_def.params[p]);
    ns_add(&fn_decls, fn->as.func_def.params[p]);
  }
  ast_body_slots(fn->as.func_def.body + split, fn->as.func_def.body_count - split,
                 collect_gen_declared_names, &fn_decls);
  ast_body_slots(fn->as.func_def.body + split, fn->as.func_def.body_count - split,
                 assigned_slot, &assigned);
  for (int i = 0; i < fn_decls.n; i++)
    if (!ns_has(&ctx.globals, fn_decls.v[i]))
      gen_alloc_slot(&ctx, fn_decls.v[i]);
  for (int i = 0; i < assigned.n; i++) {
    if (!ns_has(&ctx.globals, assigned.v[i]) &&
        (!outer_scope || !ns_has(outer_scope, assigned.v[i])))
      gen_alloc_slot(&ctx, assigned.v[i]);
  }
  free(fn_decls.v);
  free(assigned.v);

  int entry_blk = gen_new_block(&ctx);
  int done_blk = gen_new_block(&ctx);
  gen_lower_stmts(&ctx, fn->as.func_def.body + split, fn->as.func_def.body_count - split,
                  entry_blk, done_blk, -1, -1);
  gen_finish_ret(&ctx, done_blk, fn->line);

  /* Build step lambda: while true: remember __gpc as __gstate[0]; dispatch chain */
  ASTNode *tail = NULL;
  {
    ASTNode *pair = ast_new(AST_EXPR_LIST_LITERAL, fn->line);
    pair->as.list_literal.count = 2;
    pair->as.list_literal.elements = (ASTNode **)malloc(sizeof(ASTNode *) * 2);
    pair->as.list_literal.elements[0] = bool_node(false, fn->line);
    pair->as.list_literal.elements[1] = ast_new(AST_EXPR_LITERAL_NULL, fn->line);
    ASTNode *g = ast_new(AST_GIVE, fn->line);
    g->as.give_stmt.expr = pair;
    tail = g;
  }
  for (int bi = ctx.nblocks - 1; bi >= 0; bi--) {
    ASTNode *w = ast_new(AST_WHEN, fn->line);
    w->as.when_stmt.condition = binary_node(ENLNG_TOKEN_EQ, var_node("__gpc", fn->line),
                                            int_node(bi, fn->line), fn->line);
    w->as.when_stmt.then_body = ctx.blocks[bi].stmts;
    w->as.when_stmt.then_count = ctx.blocks[bi].count;
    w->as.when_stmt.else_body = (ASTNode **)malloc(sizeof(ASTNode *));
    w->as.when_stmt.else_body[0] = tail;
    w->as.when_stmt.else_count = 1;
    tail = w;
  }

  ASTNode *wloop = ast_new(AST_REPEAT_WHILE, fn->line);
  wloop->as.repeat_loop.condition = bool_node(true, fn->line);
  wloop->as.repeat_loop.body = (ASTNode **)malloc(sizeof(ASTNode *) * 2);
  wloop->as.repeat_loop.body[0] = decl_node("__gpc", gen_slot_get(0, fn->line), false, fn->line);
  wloop->as.repeat_loop.body[1] = tail;
  wloop->as.repeat_loop.body_count = 2;

  ASTNode *step_fn = ast_new(AST_FUNCTION, fn->line);
  step_fn->as.func_def.params = (char **)malloc(sizeof(char *));
  step_fn->as.func_def.params[0] = enlng_strdup("__gstate");
  step_fn->as.func_def.param_count = 1;
  step_fn->as.func_def.body = (ASTNode **)malloc(sizeof(ASTNode *));
  step_fn->as.func_def.body[0] = wloop;
  step_fn->as.func_def.body_count = 1;

  ASTNode *step_lam = ast_new(AST_EXPR_LAMBDA, fn->line);
  step_lam->as.lambda_expr.fn = step_fn;

  ASTNode *init_list = ast_new(AST_EXPR_LIST_LITERAL, fn->line);
  init_list->as.list_literal.count = ctx.nslots;
  init_list->as.list_literal.elements = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)ctx.nslots);
  init_list->as.list_literal.elements[0] = int_node(0, fn->line);
  for (int i = 1; i < ctx.nslots; i++) {
    bool is_p = false;
    for (int p = 0; p < own; p++) {
      if (strcmp(ctx.slots[i], fn->as.func_def.params[p]) == 0) {
        is_p = true;
        break;
      }
    }
    init_list->as.list_literal.elements[i] =
        is_p ? var_node(ctx.slots[i], fn->line) : ast_new(AST_EXPR_LITERAL_NULL, fn->line);
  }

  char *init_name = hidden_name("ginit");
  ASTNode *g_ret = ast_new(AST_GIVE, fn->line);
  g_ret->as.give_stmt.expr = call2_bi("__gen_new", step_lam, var_node(init_name, fn->line), fn->line);

  ASTNode **nb = (ASTNode **)malloc(sizeof(ASTNode *) * (size_t)(split + 2));
  for (int i = 0; i < split; i++)
    nb[i] = fn->as.func_def.body[i];
  nb[split] = decl_node(init_name, init_list, false, fn->line);
  nb[split + 1] = g_ret;
  free(fn->as.func_def.body);
  fn->as.func_def.body = nb;
  fn->as.func_def.body_count = split + 2;

  for (int i = 0; i < ctx.nslots; i++)
    free(ctx.slots[i]);
  free(ctx.slots);
  free(ctx.globals.v);
  free(ctx.blocks);
}

static void lower_generators_slot(ASTNode **slot, void *ctx) {
  ASTNode *n = *slot;
  const NameSet *outer = (const NameSet *)ctx;
  if (!n)
    return;
  if (n->type == AST_FUNCTION || n->type == AST_EXPR_LAMBDA) {
    ASTNode *fn = (n->type == AST_FUNCTION) ? n : n->as.lambda_expr.fn;
    if (!fn)
      return;
    NameSet sub = {0};
    if (outer)
      for (int i = 0; i < outer->n; i++)
        ns_add(&sub, outer->v[i]);
    int own = fn->as.func_def.param_count - fn->as.func_def.hidden_count;
    for (int i = 0; i < own; i++)
      ns_add(&sub, fn->as.func_def.params[i]);
    ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count,
                   collect_gen_declared_names, &sub);
    ast_body_slots(fn->as.func_def.body, fn->as.func_def.body_count,
                   lower_generators_slot, &sub);
    free(sub.v);
    lower_generator_fn(fn, outer);
    return;
  }
  if (n->type == AST_TRY) {
    NameSet sub = {0};
    if (outer)
      for (int i = 0; i < outer->n; i++)
        ns_add(&sub, outer->v[i]);
    ast_body_slots(n->as.try_stmt.body, n->as.try_stmt.body_count,
                   collect_gen_declared_names, &sub);
    ast_body_slots(n->as.try_stmt.body, n->as.try_stmt.body_count,
                   lower_generators_slot, &sub);
    ast_body_slots(n->as.try_stmt.handler, n->as.try_stmt.handler_count,
                   lower_generators_slot, &sub);
    free(sub.v);
    return;
  }
  ast_each_child(n, lower_generators_slot, ctx);
}

static void lower_generators(ASTNode *prog) {
  NameSet top_outer = {0};
  for (int i = 0; i < prog->as.program.count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (s && s->type == AST_DECLARATION)
      ns_add(&top_outer, s->as.decl.name);
  }
  ast_body_slots(prog->as.program.statements, prog->as.program.count,
                 lower_generators_slot, &top_outer);
  free(top_outer.v);
}

ASTNode *parser_parse_program(Parser *p) {
  if (g_parse_depth >= ENLNG_MAX_IMPORT_DEPTH) {
    set_error(p, "Too many nested 'use' imports (possible circular import)", 1);
    return NULL;
  }
  bool outer = (g_parse_depth == 0);
  if (outer) {
    oop_reset();
    g_block_depth = 0;
  }
  g_parse_depth++;
  ASTNode *prog = parser_parse_program_inner(p);
  g_parse_depth--;
  if (outer && prog && prog->type == AST_PROGRAM && !p->has_error) {
    g_parse_depth++; /* the helpers are parsed by this same function */
    oop_generate_helpers(prog);
    g_parse_depth--;
  }
  if (outer && prog && prog->type == AST_PROGRAM && !p->has_error)
    add_prelude(prog);
  if (outer && prog && prog->type == AST_PROGRAM && !p->has_error)
    resolve_named_inputs(p, prog);
  if (outer && prog && prog->type == AST_PROGRAM && !p->has_error)
    check_duplicate_functions(p, prog);
  if (outer && prog && prog->type == AST_PROGRAM && !p->has_error)
    check_kinds(p, prog);
  if (outer && prog && prog->type == AST_PROGRAM && !p->has_error)
    lower_generators(prog);
  if (outer && prog && prog->type == AST_PROGRAM && !p->has_error)
    lift_program(prog);
  if (outer) {
    g_nmods = 0;
    g_loaded.n = 0;
  }
  return prog;
}

void ast_free(ASTNode *node) {
  if (!node)
    return;
  if (node->type == AST_FUNCTION) {
    free(node->as.func_def.ffi_lib);
    free(node->as.func_def.ffi_sym);
    free(node->as.func_def.ffi_arg_types);
  }
  /* Clean up recursive AST if needed */
  free(node);
}

#undef peek
#undef advance
