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

/* --- M3 Immortal String Literal Pool & Fused String Concat Helpers --- */
typedef struct {
  char *text;
  size_t len;
  uint32_t hash;
  bool ascii;
} CgStrLit;

static CgStrLit *cg_str_lits = NULL;
static int cg_n_str_lits = 0;
static int cg_cap_str_lits = 0;

static ASTNode **cg_str_visited = NULL;
static int cg_n_str_visited = 0;
static int cg_cap_str_visited = 0;

static void cg_str_lits_clear(void) {
  for (int i = 0; i < cg_n_str_lits; i++)
    free(cg_str_lits[i].text);
  free(cg_str_lits);
  cg_str_lits = NULL;
  cg_n_str_lits = 0;
  cg_cap_str_lits = 0;
  free(cg_str_visited);
  cg_str_visited = NULL;
  cg_n_str_visited = 0;
  cg_cap_str_visited = 0;
}

static int cg_str_lit_find(const char *s) {
  if (!s)
    s = "";
  for (int i = 0; i < cg_n_str_lits; i++) {
    if (strcmp(cg_str_lits[i].text, s) == 0)
      return i;
  }
  return -1;
}

static int cg_str_lit_add(const char *s) {
  if (!s)
    s = "";
  int idx = cg_str_lit_find(s);
  if (idx >= 0)
    return idx;
  if (cg_n_str_lits >= cg_cap_str_lits) {
    cg_cap_str_lits = cg_cap_str_lits ? cg_cap_str_lits * 2 : 64;
    cg_str_lits = (CgStrLit *)realloc(cg_str_lits, sizeof(CgStrLit) * (size_t)cg_cap_str_lits);
  }
  size_t len = strlen(s);
  uint32_t h = 2166136261u;
  bool ascii = true;
  for (size_t i = 0; i < len; i++) {
    uint8_t c = (uint8_t)s[i];
    if (c & 0x80u)
      ascii = false;
    h ^= c;
    h *= 16777619u;
  }
  idx = cg_n_str_lits++;
  cg_str_lits[idx].text = enlng_strdup(s);
  cg_str_lits[idx].len = len;
  cg_str_lits[idx].hash = h;
  cg_str_lits[idx].ascii = ascii;
  return idx;
}

static void cg_collect_str_lits_node(ASTNode *n);
static void cg_collect_str_lits_block(ASTNode **stmts, int count) {
  for (int i = 0; i < count; i++)
    cg_collect_str_lits_node(stmts[i]);
}
static void cg_collect_str_lits_node(ASTNode *n) {
  if (!n)
    return;
  switch (n->type) {
  case AST_PROGRAM:
    cg_collect_str_lits_block(n->as.program.statements, n->as.program.count);
    break;
  case AST_EXPR_LITERAL_STRING:
    cg_str_lit_add(n->as.literal.string_val ? n->as.literal.string_val : "");
    break;
  case AST_DECLARATION:
    cg_collect_str_lits_node(n->as.decl.init_expr);
    break;
  case AST_MUTATION:
    cg_collect_str_lits_node(n->as.mutation.val_expr);
    break;
  case AST_WHEN:
    cg_collect_str_lits_node(n->as.when_stmt.condition);
    cg_collect_str_lits_block(n->as.when_stmt.then_body, n->as.when_stmt.then_count);
    cg_collect_str_lits_block(n->as.when_stmt.else_body, n->as.when_stmt.else_count);
    break;
  case AST_FOR_RANGE:
    cg_collect_str_lits_node(n->as.for_range.start_expr);
    cg_collect_str_lits_node(n->as.for_range.end_expr);
    cg_collect_str_lits_node(n->as.for_range.step_expr);
    cg_collect_str_lits_block(n->as.for_range.body, n->as.for_range.body_count);
    break;
  case AST_FOR_PAIR:
    cg_collect_str_lits_block(n->as.for_pair.body, n->as.for_pair.body_count);
    break;
  case AST_FOR_EACH:
    cg_collect_str_lits_node(n->as.for_each.list_expr);
    cg_collect_str_lits_block(n->as.for_each.body, n->as.for_each.body_count);
    break;
  case AST_REPEAT_WHILE:
  case AST_REPEAT_UNTIL:
    cg_collect_str_lits_node(n->as.repeat_loop.condition);
    cg_collect_str_lits_block(n->as.repeat_loop.body, n->as.repeat_loop.body_count);
    break;
  case AST_REPEAT_TIMES:
    cg_collect_str_lits_node(n->as.repeat_times.count_expr);
    cg_collect_str_lits_block(n->as.repeat_times.body, n->as.repeat_times.body_count);
    break;
  case AST_FUNCTION:
    for (int i = 0; i < cg_n_str_visited; i++) {
      if (cg_str_visited[i] == n)
        return;
    }
    if (cg_n_str_visited >= cg_cap_str_visited) {
      cg_cap_str_visited = cg_cap_str_visited ? cg_cap_str_visited * 2 : 64;
      cg_str_visited = (ASTNode **)realloc(
          cg_str_visited, sizeof(ASTNode *) * (size_t)cg_cap_str_visited);
    }
    cg_str_visited[cg_n_str_visited++] = n;
    cg_collect_str_lits_block(n->as.func_def.body, n->as.func_def.body_count);
    break;
  case AST_GIVE:
    cg_collect_str_lits_node(n->as.give_stmt.expr);
    break;
  case AST_SWAP:
    cg_collect_str_lits_node(n->as.swap_stmt.left);
    cg_collect_str_lits_node(n->as.swap_stmt.right);
    break;
  case AST_ARRANGE_STMT:
    cg_collect_str_lits_node(n->as.arrange_stmt.indices_expr);
    break;
  case AST_INDEX_MUTATION:
    cg_collect_str_lits_node(n->as.index_mutation.target_expr);
    cg_collect_str_lits_node(n->as.index_mutation.index_expr);
    cg_collect_str_lits_node(n->as.index_mutation.val_expr);
    break;
  case AST_SHOW:
    cg_collect_str_lits_block(n->as.show_stmt.items, n->as.show_stmt.count);
    break;
  case AST_EXPR_STMT:
    cg_collect_str_lits_node(n->as.expr_stmt.expr);
    break;
  case AST_TRY:
    cg_collect_str_lits_block(n->as.try_stmt.body, n->as.try_stmt.body_count);
    cg_collect_str_lits_block(n->as.try_stmt.handler, n->as.try_stmt.handler_count);
    break;
  case AST_FAIL:
    cg_collect_str_lits_node(n->as.fail_stmt.message);
    break;
  case AST_DEFER:
    cg_collect_str_lits_block(n->as.defer_stmt.body, n->as.defer_stmt.body_count);
    break;
  case AST_YIELD:
    cg_collect_str_lits_node(n->as.yield_stmt.expr);
    break;
  case AST_EXPR_BINARY:
    cg_collect_str_lits_node(n->as.binary_expr.left);
    cg_collect_str_lits_node(n->as.binary_expr.right);
    break;
  case AST_EXPR_UNARY:
    cg_collect_str_lits_node(n->as.unary_expr.operand);
    break;
  case AST_EXPR_INDEX:
    cg_collect_str_lits_node(n->as.index_expr.target);
    cg_collect_str_lits_node(n->as.index_expr.index_expr);
    break;
  case AST_EXPR_FIELD:
    cg_collect_str_lits_node(n->as.field_expr.target);
    break;
  case AST_EXPR_CALL:
    cg_collect_str_lits_block(n->as.call_expr.args, n->as.call_expr.arg_count);
    break;
  case AST_EXPR_COUNT_OF:
  case AST_EXPR_TRIM:
  case AST_EXPR_TO_UPPER:
  case AST_EXPR_TO_LOWER:
  case AST_EXPR_SUM:
  case AST_EXPR_AVG:
  case AST_EXPR_MAX:
  case AST_EXPR_MIN:
  case AST_EXPR_REVERSE:
    cg_collect_str_lits_node(n->as.single_target_expr.target);
    break;
  case AST_EXPR_COUNT_IN:
  case AST_EXPR_SPLIT:
  case AST_EXPR_JOIN:
  case AST_EXPR_FIND:
    cg_collect_str_lits_node(n->as.count_in_expr.target);
    cg_collect_str_lits_node(n->as.count_in_expr.container);
    break;
  case AST_EXPR_REPLACE:
    cg_collect_str_lits_node(n->as.replace_expr.target);
    cg_collect_str_lits_node(n->as.replace_expr.replacement);
    cg_collect_str_lits_node(n->as.replace_expr.container);
    break;
  case AST_EXPR_LIST_LITERAL:
    cg_collect_str_lits_block(n->as.list_literal.elements, n->as.list_literal.count);
    break;
  case AST_EXPR_MAP_LITERAL:
    cg_collect_str_lits_block(n->as.map_literal.values, n->as.map_literal.count);
    break;
  case AST_EXPR_LAMBDA:
    if (n->as.lambda_expr.fn && n->as.lambda_expr.fn->type == AST_FUNCTION)
      cg_collect_str_lits_node(n->as.lambda_expr.fn);
    break;
  case AST_EXPR_TERNARY:
    cg_collect_str_lits_node(n->as.ternary.cond);
    cg_collect_str_lits_node(n->as.ternary.yes);
    cg_collect_str_lits_node(n->as.ternary.no);
    break;
  default:
    break;
  }
}

static bool cg_is_known_str_expr(ASTNode *n) {
  if (!n)
    return false;
  switch (n->type) {
  case AST_EXPR_LITERAL_STRING:
  case AST_EXPR_JOIN:
  case AST_EXPR_REPLACE:
  case AST_EXPR_TRIM:
  case AST_EXPR_TO_UPPER:
  case AST_EXPR_TO_LOWER:
    return true;
  case AST_EXPR_CALL:
    if (n->as.call_expr.func_name &&
        (strcmp(n->as.call_expr.func_name, "to_text") == 0 ||
         strcmp(n->as.call_expr.func_name, "chr") == 0 ||
         strcmp(n->as.call_expr.func_name, "substr") == 0))
      return true;
    return false;
  case AST_EXPR_BINARY:
    return n->as.binary_expr.op == ENLNG_TOKEN_ADD &&
           (cg_is_known_str_expr(n->as.binary_expr.left) ||
            cg_is_known_str_expr(n->as.binary_expr.right));
  default:
    return false;
  }
}

static int cg_flatten_str_parts(ASTNode *n, ASTNode **out, int cap) {
  if (!n || n->type != AST_EXPR_BINARY || n->as.binary_expr.op != ENLNG_TOKEN_ADD ||
      !cg_is_known_str_expr(n)) {
    if (cap > 0) {
      out[0] = n;
      return 1;
    }
    return 0;
  }
  int lc = cg_is_known_str_expr(n->as.binary_expr.left)
               ? cg_flatten_str_parts(n->as.binary_expr.left, out, cap)
               : (cap > 0 ? (out[0] = n->as.binary_expr.left, 1) : 0);
  if (lc < cap) {
    if (cg_is_known_str_expr(n->as.binary_expr.right))
      lc += cg_flatten_str_parts(n->as.binary_expr.right, out + lc, cap - lc);
    else
      out[lc++] = n->as.binary_expr.right;
  }
  return lc;
}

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

/* --- Per-function / main() defer tracking --- */
static bool cg_fn_has_defer = false;
static bool cg_in_defer_body = false;
static ASTNode *cg_defers[256];
static int cg_ndefer = 0;

static void cg_collect_defers_block(ASTNode **stmts, int count);

static void cg_collect_defers_stmt(ASTNode *n) {
  if (!n)
    return;
  switch (n->type) {
  case AST_DEFER:
    if (cg_ndefer < 256)
      cg_defers[cg_ndefer++] = n;
    cg_collect_defers_block(n->as.defer_stmt.body, n->as.defer_stmt.body_count);
    break;
  case AST_WHEN:
    cg_collect_defers_block(n->as.when_stmt.then_body, n->as.when_stmt.then_count);
    cg_collect_defers_block(n->as.when_stmt.else_body, n->as.when_stmt.else_count);
    break;
  case AST_TRY:
    cg_collect_defers_block(n->as.try_stmt.body, n->as.try_stmt.body_count);
    cg_collect_defers_block(n->as.try_stmt.handler, n->as.try_stmt.handler_count);
    break;
  case AST_FOR_RANGE:
    cg_collect_defers_block(n->as.for_range.body, n->as.for_range.body_count);
    break;
  case AST_FOR_PAIR:
    cg_collect_defers_block(n->as.for_pair.body, n->as.for_pair.body_count);
    break;
  case AST_FOR_EACH:
    cg_collect_defers_block(n->as.for_each.body, n->as.for_each.body_count);
    break;
  case AST_REPEAT_WHILE:
  case AST_REPEAT_UNTIL:
    cg_collect_defers_block(n->as.repeat_loop.body, n->as.repeat_loop.body_count);
    break;
  case AST_REPEAT_TIMES:
    cg_collect_defers_block(n->as.repeat_times.body, n->as.repeat_times.body_count);
    break;
  default:
    break;
  }
}

static void cg_collect_defers_block(ASTNode **stmts, int count) {
  for (int i = 0; i < count; i++) {
    if (stmts[i] && stmts[i]->type != AST_FUNCTION)
      cg_collect_defers_stmt(stmts[i]);
  }
}

static int cg_find_defer_id(ASTNode *n) {
  for (int i = 0; i < cg_ndefer; i++) {
    if (cg_defers[i] == n)
      return i;
  }
  return -1;
}

static void cg_collect_ids_block(ASTNode **stmts, int count, int *ids, int *nids);

static void cg_collect_ids_stmt(ASTNode *n, int *ids, int *nids) {
  if (!n)
    return;
  switch (n->type) {
  case AST_DEFER: {
    int id = cg_find_defer_id(n);
    if (id >= 0 && *nids < 256)
      ids[(*nids)++] = id;
    cg_collect_ids_block(n->as.defer_stmt.body, n->as.defer_stmt.body_count, ids, nids);
    break;
  }
  case AST_WHEN:
    cg_collect_ids_block(n->as.when_stmt.then_body, n->as.when_stmt.then_count, ids, nids);
    cg_collect_ids_block(n->as.when_stmt.else_body, n->as.when_stmt.else_count, ids, nids);
    break;
  case AST_TRY:
    cg_collect_ids_block(n->as.try_stmt.body, n->as.try_stmt.body_count, ids, nids);
    cg_collect_ids_block(n->as.try_stmt.handler, n->as.try_stmt.handler_count, ids, nids);
    break;
  case AST_FOR_RANGE:
    cg_collect_ids_block(n->as.for_range.body, n->as.for_range.body_count, ids, nids);
    break;
  case AST_FOR_PAIR:
    cg_collect_ids_block(n->as.for_pair.body, n->as.for_pair.body_count, ids, nids);
    break;
  case AST_FOR_EACH:
    cg_collect_ids_block(n->as.for_each.body, n->as.for_each.body_count, ids, nids);
    break;
  case AST_REPEAT_WHILE:
  case AST_REPEAT_UNTIL:
    cg_collect_ids_block(n->as.repeat_loop.body, n->as.repeat_loop.body_count, ids, nids);
    break;
  case AST_REPEAT_TIMES:
    cg_collect_ids_block(n->as.repeat_times.body, n->as.repeat_times.body_count, ids, nids);
    break;
  default:
    break;
  }
}

static void cg_collect_ids_block(ASTNode **stmts, int count, int *ids, int *nids) {
  for (int i = 0; i < count; i++) {
    if (stmts[i] && stmts[i]->type != AST_FUNCTION)
      cg_collect_ids_stmt(stmts[i], ids, nids);
  }
}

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
typedef struct UnboxFnTable UnboxFnTable;
static UnboxFnTable *g_unbox_tbl = NULL;
static bool cg_try_emit_fast_for_range(CodeGen *cg, ASTNode *n, int ogc, int igc);
static bool cg_try_emit_fast_while(CodeGen *cg, ASTNode *n, int ogc, int igc);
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
      hi = n->as.call_expr.direct_full_args
               ? fn->as.func_def.param_count
               : (fn->as.func_def.param_count - fn->as.func_def.hidden_count);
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
    if (n->as.literal.int_val == INT64_MIN)
      emit(cg, "enlng_make_int(INT64_MIN)");
    else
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

  case AST_EXPR_LITERAL_STRING: {
    const char *sv = n->as.literal.string_val ? n->as.literal.string_val : "";
    int idx = cg_str_lit_find(sv);
    if (idx >= 0) {
      emit(cg, "enlng_immortal_str(_enlng_lit_%d.buf)", idx);
    } else {
      emit(cg, "enlng_make_string(");
      emit_escaped_string(cg, sv);
      emit(cg, ")");
    }
    break;
  }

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
      if (cg_is_known_str_expr(n)) {
        ASTNode *parts[32];
        int np = cg_flatten_str_parts(n, parts, 32);
        if (np >= 2 && np < 32) {
          int cid = cg->temp_var_id++;
          unsigned int to_text_mask = 0u;
          emit(cg, "({ int _gcsc%d = _gc_frame.count; ", cid);
          for (int i = 0; i < np; i++) {
            ASTNode *pe = parts[i];
            if (pe && pe->type == AST_EXPR_CALL && pe->as.call_expr.arg_count == 1 &&
                pe->as.call_expr.func_name &&
                strcmp(pe->as.call_expr.func_name, "to_text") == 0 &&
                !is_known_var(cg, "to_text") &&
                !is_user_function(cg->program, "to_text")) {
              pe = pe->as.call_expr.args[0];
              to_text_mask |= (1u << (unsigned)i);
            }
            emit(cg, "EnlngVal _sp%d_%d = ", cid, i);
            generate_expression(cg, pe);
            emit(cg, "; _gc_slots[_gc_frame.count++] = &_sp%d_%d; ", cid, i);
          }
          emit(cg, "EnlngVal _scres%d = enlng_str_concat_parts(%d, (EnlngVal[]){", cid, np);
          for (int i = 0; i < np; i++)
            emit(cg, "_sp%d_%d%s", cid, i, i < np - 1 ? ", " : "");
          emit(cg, "}, %uu); _gc_frame.count = _gcsc%d; _scres%d; })", to_text_mask, cid, cid);
          break;
        }
      }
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
      emit(cg, "enlng_val_neg(");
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

static void emit_defer_drain_loop(CodeGen *cg, const char *target_sp,
                                  const int *ids, int nids) {
  if (nids <= 0)
    return;
  int saved_indent = cg->indent_level;
  bool saved_in_defer = cg_in_defer_body;
  emit_indent(cg);
  emit(cg, "while (_defer_sp > (%s)) {\n", target_sp);
  emit_indent(cg);
  emit(cg, "    int _did = _defer_stack[--_defer_sp];\n");
  emit_indent(cg);
  emit(cg, "    int _dgc = _gc_frame.count;\n");
  emit_indent(cg);
  emit(cg, "    switch (_did) {\n");
  cg->indent_level = saved_indent + 2;
  cg_in_defer_body = true;
  for (int k = 0; k < nids; k++) {
    int id = ids[k];
    if (id < 0 || id >= cg_ndefer)
      continue;
    ASTNode *d = cg_defers[id];
    int saved_scope = cg->scope_var_count;
    cg->indent_level = saved_indent + 1;
    emit_indent(cg);
    emit(cg, "case %d: {\n", id);
    cg->indent_level = saved_indent + 2;
    for (int s = 0; s < d->as.defer_stmt.body_count; s++)
      generate_statement(cg, d->as.defer_stmt.body[s]);
    emit_indent(cg);
    emit(cg, "break;\n");
    cg->indent_level = saved_indent + 1;
    emit_indent(cg);
    emit(cg, "}\n");
    for (int j = saved_scope; j < cg->scope_var_count; j++)
      free(cg->scope_vars[j]);
    cg->scope_var_count = saved_scope;
  }
  cg_in_defer_body = saved_in_defer;
  cg->indent_level = saved_indent;
  emit_indent(cg);
  emit(cg, "    default: break;\n");
  emit_indent(cg);
  emit(cg, "    }\n");
  emit_indent(cg);
  emit(cg, "    _gc_frame.count = _dgc;\n");
  emit_indent(cg);
  emit(cg, "}\n");
}

/* Loops remember how many `try` bodies were open when they began. */
static void generate_statement(CodeGen *cg, ASTNode *n) {
  bool loop = n && (n->type == AST_FOR_RANGE || n->type == AST_FOR_PAIR ||
                    n->type == AST_FOR_EACH || n->type == AST_REPEAT_WHILE ||
                    n->type == AST_REPEAT_UNTIL || n->type == AST_REPEAT_TIMES);
  if (n && n->line > 0 && n->type != AST_GLOBAL && n->type != AST_USE &&
      n->type != AST_FUNCTION) {
    emit_indent(cg);
    emit(cg, "enlng_trace_set_line(%d);\n", n->line);
  }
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
  case AST_DECLARATION: {
    bool already = scope_has(cg, n->as.decl.name) && cg_fn_has_defer && !cg_in_defer_body;
    scope_add(cg, n->as.decl.name);
    emit_indent(cg);
    emit(cg, already ? "%s = " : "EnlngVal %s = ", cn(n->as.decl.name));
    if (n->as.decl.is_frozen)
      emit(cg, "enlng_freeze_val(");
    generate_expression(cg, n->as.decl.init_expr);
    if (n->as.decl.is_frozen)
      emit(cg, ")");
    emit(cg, ";\n");
    if (!already) {
      emit_indent(cg);
      emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.decl.name));
    }
    break;
  }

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
    if (cg_try_emit_fast_for_range(cg, n, ogc, igc))
      break;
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
    emit(cg, "uint32_t _gctick%d = 0;\n", igc);
    emit_indent(cg);
    emit(cg, "for (int64_t _it = _start; _step > 0 ? _it <= _end : _it >= _end; "
             "_it += _step) {\n");
    cg->indent_level++;

    emit_indent(cg);
    emit(cg, "int _gcs_iter%d = _gc_frame.count;\n", igc);
    emit_indent(cg);
    if (scope_has(cg, n->as.for_range.var_name) && cg_fn_has_defer && !cg_in_defer_body) {
      emit(cg, "%s = enlng_make_int(_it);\n", cn(n->as.for_range.var_name));
    } else {
      emit(cg, "EnlngVal %s = enlng_make_int(_it);\n", cn(n->as.for_range.var_name));
      emit_indent(cg);
      emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.for_range.var_name));
    }

    loop_name_push(n->as.for_range.var_name);
    for (int i = 0; i < n->as.for_range.body_count; i++) {
      generate_statement(cg, n->as.for_range.body[i]);
    }
    loop_name_pop();
    emit_indent(cg);
    emit(cg, "_gc_frame.count = _gcs_iter%d;\n", igc);
    emit_indent(cg);
    emit(cg, "enlng_gc_tick(&_gctick%d);\n", igc);
    emit_indent(cg);
    emit(cg, "if (enlng_sig_pending_mask != 0) enlng_sig_dispatch_pending();\n");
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
    emit_indent(cg);
    emit(cg, "if (enlng_sig_pending_mask != 0) enlng_sig_dispatch_pending();\n");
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
    emit(cg, "int64_t _each_i%d = 0;\n", lid);
    emit_indent(cg);
    emit(cg, "EnlngVal _each_v%d = enlng_make_null();\n", lid);
    emit_indent(cg);
    emit(cg, "_gc_slots[_gc_frame.count++] = &_each_v%d;\n", lid);

    emit_indent(cg);
    emit(cg, "while (enlng_iter_next(_coll%d, &_each_i%d, &_each_v%d)) {\n",
         lid, lid, lid);
    cg->indent_level++;

    emit_indent(cg);
    emit(cg, "int _gcs_iter%d = _gc_frame.count;\n", igc);
    emit_indent(cg);
    if (scope_has(cg, n->as.for_each.item_name) && cg_fn_has_defer && !cg_in_defer_body) {
      emit(cg, "%s = _each_v%d;\n",
           cn(n->as.for_each.item_name), lid);
    } else {
      emit(cg, "EnlngVal %s = _each_v%d;\n",
           cn(n->as.for_each.item_name), lid);
      emit_indent(cg);
      emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.for_each.item_name));
    }

    loop_name_push(n->as.for_each.item_name);
    for (int i = 0; i < n->as.for_each.body_count; i++) {
      generate_statement(cg, n->as.for_each.body[i]);
    }
    loop_name_pop();

    emit_indent(cg);
    emit(cg, "_gc_frame.count = _gcs_iter%d;\n", igc);
    emit_indent(cg);
    emit(cg, "enlng_gc_collect_native();\n");
    emit_indent(cg);
    emit(cg, "if (enlng_sig_pending_mask != 0) enlng_sig_dispatch_pending();\n");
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
    if (cg_try_emit_fast_while(cg, n, ogc, igc))
      break;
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
    emit_indent(cg);
    emit(cg, "if (enlng_sig_pending_mask != 0) enlng_sig_dispatch_pending();\n");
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
    emit_indent(cg);
    emit(cg, "if (enlng_sig_pending_mask != 0) enlng_sig_dispatch_pending();\n");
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
    emit_indent(cg);
    emit(cg, "if (enlng_sig_pending_mask != 0) enlng_sig_dispatch_pending();\n");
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
    if (cg_fn_has_defer) {
      emit(cg, "_defer_ret = _ret; enlng_try_stack.eg_depth = _fn_try_base; "
               "goto _fn_defer_drain; }\n");
    } else {
      if (!cg_in_main)
        emit(cg, "enlng_trace_restore(_fn_trace_base); enlng_native_roots = _gc_frame.prev; ");
      else
        emit(cg, "enlng_trace_restore(_fn_trace_base); enlng_native_roots = _gc_frame.prev; enlng_native_thread_leave(); ");
      emit(cg, "return %s; }\n", cg_in_main ? "0" : "_ret");
    }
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
        emit(cg, "_gc_frame.count = _gcs_iter%d; enlng_gc_collect_native(); if (enlng_sig_pending_mask != 0) enlng_sig_dispatch_pending(); ",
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
    emit(cg, "{ EnlngVal _fm = ");
    generate_expression(cg, n->as.fail_stmt.message);
    emit(cg, "; enlng_throw_val(_fm); }\n");
    break;

  case AST_TRY: {
    int tid = cg->temp_var_id++;
    int try_defer_ids[256];
    int n_try_defers = 0;
    if (cg_fn_has_defer)
      cg_collect_ids_block(n->as.try_stmt.body, n->as.try_stmt.body_count,
                           try_defer_ids, &n_try_defers);
    emit_indent(cg);
    emit(cg, "{\n");
    cg->indent_level++;
    emit_indent(cg);
    emit(cg, "volatile int _try_base%d = enlng_try_stack.eg_depth;\n", tid);
    emit_indent(cg);
    emit(cg, "EnlngRootFrame * volatile _try_roots%d = enlng_native_roots;\n", tid);
    emit_indent(cg);
    emit(cg, "volatile int _try_gc%d = _gc_frame.count;\n", tid);
    emit_indent(cg);
    emit(cg, "volatile int _try_trace%d = enlng_trace_depth();\n", tid);
    if (cg_fn_has_defer && n_try_defers > 0) {
      emit_indent(cg);
      emit(cg, "volatile int _try_defer%d = _defer_sp;\n", tid);
    }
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
    if (cg_fn_has_defer && n_try_defers > 0) {
      char sp_expr[64];
      snprintf(sp_expr, sizeof(sp_expr), "_try_defer%d", tid);
      emit_defer_drain_loop(cg, sp_expr, try_defer_ids, n_try_defers);
    }
    emit_indent(cg);
    emit(cg, "enlng_trace_restore(_try_trace%d);\n", tid);
    bool err_hoisted = scope_has(cg, n->as.try_stmt.err_name) && cg_fn_has_defer && !cg_in_defer_body;
    emit_indent(cg);
    emit(cg, err_hoisted ? "%s = enlng_make_string(enlng_try_stack.eg_msg);\n"
                         : "EnlngVal %s = enlng_make_string(enlng_try_stack.eg_msg);\n",
         cn(n->as.try_stmt.err_name));
    scope_add(cg, n->as.try_stmt.err_name);
    if (!err_hoisted) {
      emit_indent(cg);
      emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.try_stmt.err_name));
    }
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

  case AST_ASK: {
    bool already = scope_has(cg, n->as.ask_stmt.var_name) && cg_fn_has_defer && !cg_in_defer_body;
    scope_add(cg, n->as.ask_stmt.var_name);
    emit_indent(cg);
    emit(cg, already ? "%s = enlng_ask(\"%s\");\n" : "EnlngVal %s = enlng_ask(\"%s\");\n",
         cn(n->as.ask_stmt.var_name),
         n->as.ask_stmt.prompt ? n->as.ask_stmt.prompt : "");
    if (!already) {
      emit_indent(cg);
      emit(cg, "_gc_slots[_gc_frame.count++] = &%s;\n", cn(n->as.ask_stmt.var_name));
    }
    break;
  }

  case AST_EXPR_STMT:
    emit_indent(cg);
    generate_expression(cg, n->as.expr_stmt.expr);
    emit(cg, ";\n");
    break;

  case AST_USE:
    break;

  case AST_DEFER: {
    int did = cg_find_defer_id(n);
    if (did >= 0) {
      emit_indent(cg);
      emit(cg, "if (_defer_sp < 256) _defer_stack[_defer_sp++] = %d;\n", did);
    }
    break;
  }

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
    if (n->as.binary_expr.op == ENLNG_TOKEN_ADD && cg_is_known_str_expr(n)) {
      ASTNode *parts[32];
      int np = cg_flatten_str_parts(n, parts, 32);
      int m = np;
      for (int i = 0; i < np; i++)
        m = gc_max_i(m, i + gcc_count_expr(parts[i]));
      return m;
    }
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
                                            s->as.for_each.body_count, cur + 3, false));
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
    case AST_DEFER:
      peak = gc_max_i(peak, gcc_count_block(ctx, s->as.defer_stmt.body,
                                            s->as.defer_stmt.body_count, cur, false));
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
  int nvars_extra = ctx.nvars;
  gcc_free(&ctx);
  cg_ndefer = 0;
  cg_collect_defers_block(fn->as.func_def.body, fn->as.func_def.body_count);
  return peak + (cg_ndefer > 0 ? nvars_extra + 2 : 0);
}

static int count_main_gc_slots(ASTNode *program) {
  GcCountCtx ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.program = program;
  int peak = gcc_count_block(&ctx, program->as.program.statements,
                             program->as.program.count, 0, true);
  int nvars_extra = ctx.nvars;
  gcc_free(&ctx);
  cg_ndefer = 0;
  cg_collect_defers_block(program->as.program.statements, program->as.program.count);
  return peak + (cg_ndefer > 0 ? nvars_extra + 2 : 0);
}

static void cg_collect_globals_block(ASTNode **stmts, int count) {
  for (int i = 0; i < count; i++) {
    ASTNode *s = stmts[i];
    if (!s || s->type == AST_FUNCTION)
      continue;
    if (s->type == AST_GLOBAL) {
      for (int g = 0; g < s->as.global_stmt.count; g++) {
        if (fn_global_count < 64)
          fn_globals[fn_global_count] = s->as.global_stmt.names[g];
        fn_global_count++;
      }
    } else if (s->type == AST_WHEN) {
      cg_collect_globals_block(s->as.when_stmt.then_body, s->as.when_stmt.then_count);
      cg_collect_globals_block(s->as.when_stmt.else_body, s->as.when_stmt.else_count);
    } else if (s->type == AST_TRY) {
      cg_collect_globals_block(s->as.try_stmt.body, s->as.try_stmt.body_count);
      cg_collect_globals_block(s->as.try_stmt.handler, s->as.try_stmt.handler_count);
    } else if (s->type == AST_FOR_RANGE) {
      cg_collect_globals_block(s->as.for_range.body, s->as.for_range.body_count);
    } else if (s->type == AST_FOR_PAIR) {
      cg_collect_globals_block(s->as.for_pair.body, s->as.for_pair.body_count);
    } else if (s->type == AST_FOR_EACH) {
      cg_collect_globals_block(s->as.for_each.body, s->as.for_each.body_count);
    } else if (s->type == AST_REPEAT_WHILE || s->type == AST_REPEAT_UNTIL) {
      cg_collect_globals_block(s->as.repeat_loop.body, s->as.repeat_loop.body_count);
    } else if (s->type == AST_REPEAT_TIMES) {
      cg_collect_globals_block(s->as.repeat_times.body, s->as.repeat_times.body_count);
    }
  }
}

static void cg_hoist_emit_var(CodeGen *cg, const char *name) {
  if (!name || scope_has(cg, name) || fn_global_has(name))
    return;
  scope_add(cg, name);
  emit(cg, "    EnlngVal %s = enlng_make_null();\n", cn(name));
  emit(cg, "    _gc_slots[_gc_frame.count++] = &%s;\n", cn(name));
}

static void cg_hoist_locals(CodeGen *cg, ASTNode **stmts, int count, bool is_main_top) {
  for (int i = 0; i < count; i++) {
    ASTNode *s = stmts[i];
    if (!s || s->type == AST_FUNCTION || s->type == AST_DEFER)
      continue;
    switch (s->type) {
    case AST_DECLARATION:
      if (!is_main_top)
        cg_hoist_emit_var(cg, s->as.decl.name);
      break;
    case AST_MUTATION:
      if (s->as.mutation.op == ENLNG_TOKEN_ASSIGN)
        cg_hoist_emit_var(cg, s->as.mutation.name);
      break;
    case AST_ASK:
      cg_hoist_emit_var(cg, s->as.ask_stmt.var_name);
      break;
    case AST_WHEN:
      cg_hoist_locals(cg, s->as.when_stmt.then_body, s->as.when_stmt.then_count, false);
      cg_hoist_locals(cg, s->as.when_stmt.else_body, s->as.when_stmt.else_count, false);
      break;
    case AST_TRY:
      cg_hoist_locals(cg, s->as.try_stmt.body, s->as.try_stmt.body_count, false);
      cg_hoist_emit_var(cg, s->as.try_stmt.err_name);
      cg_hoist_locals(cg, s->as.try_stmt.handler, s->as.try_stmt.handler_count, false);
      break;
    case AST_FOR_RANGE:
      cg_hoist_emit_var(cg, s->as.for_range.var_name);
      cg_hoist_locals(cg, s->as.for_range.body, s->as.for_range.body_count, false);
      break;
    case AST_FOR_PAIR:
      cg_hoist_locals(cg, s->as.for_pair.body, s->as.for_pair.body_count, false);
      break;
    case AST_FOR_EACH:
      cg_hoist_emit_var(cg, s->as.for_each.item_name);
      cg_hoist_locals(cg, s->as.for_each.body, s->as.for_each.body_count, false);
      break;
    case AST_REPEAT_WHILE:
    case AST_REPEAT_UNTIL:
      cg_hoist_locals(cg, s->as.repeat_loop.body, s->as.repeat_loop.body_count, false);
      break;
    case AST_REPEAT_TIMES:
      cg_hoist_locals(cg, s->as.repeat_times.body, s->as.repeat_times.body_count, false);
      break;
    default:
      break;
    }
  }
}

static void emit_defer_prologue(CodeGen *cg) {
  emit(cg, "    volatile int _defer_stack[256];\n");
  emit(cg, "    volatile int _defer_sp = 0;\n");
  emit(cg, "    volatile int _defer_throwing = 0;\n");
  emit(cg, "    EnlngVal _defer_ret = enlng_make_null();\n");
  emit(cg, "    _gc_slots[_gc_frame.count++] = &_defer_ret;\n");
  emit(cg, "    volatile int _defer_gc_base = _gc_frame.count;\n");
  emit(cg, "    volatile int _fn_try_base = enlng_try_stack.eg_depth;\n");
  emit(cg, "    EnlngRootFrame * volatile _fn_try_roots = enlng_native_roots;\n");
  emit(cg, "    if (_fn_try_base >= ENLNG_MAX_TRY) enlng_throw(\"Too many 'try' blocks inside each other.\");\n");
  emit(cg, "    enlng_try_stack.eg_depth = _fn_try_base + 1;\n");
  emit(cg, "    if (setjmp(enlng_try_stack.eg_jb[_fn_try_base]) != 0) {\n");
  emit(cg, "        enlng_try_stack.eg_depth = _fn_try_base;\n");
  emit(cg, "        enlng_native_roots = _fn_try_roots;\n");
  emit(cg, "        _gc_frame.count = _defer_gc_base;\n");
  emit(cg, "        _defer_throwing = 1;\n");
  emit(cg, "        goto _fn_defer_drain;\n");
  emit(cg, "    }\n");
}

static void emit_defer_epilogue(CodeGen *cg, bool is_main) {
  emit(cg, "    enlng_try_stack.eg_depth = _fn_try_base;\n");
  if (!is_main)
    emit(cg, "    _defer_ret = enlng_make_null();\n");
  emit(cg, "_fn_defer_drain:\n");
  int all_ids[256];
  int n_all = cg_ndefer < 256 ? cg_ndefer : 256;
  for (int i = 0; i < n_all; i++)
    all_ids[i] = i;
  cg->indent_level = 1;
  emit_defer_drain_loop(cg, "0", all_ids, n_all);
  emit(cg, "    if (_defer_throwing) {\n");
  emit(cg, "        enlng_trace_restore(_fn_trace_base);\n");
  emit(cg, "        enlng_native_roots = _gc_frame.prev;\n");
  if (is_main)
    emit(cg, "        enlng_native_thread_leave();\n");
  emit(cg, "        enlng_throw(enlng_try_stack.eg_msg);\n");
  emit(cg, "    }\n");
  emit(cg, "    enlng_trace_restore(_fn_trace_base);\n");
  emit(cg, "    enlng_native_roots = _gc_frame.prev;\n");
  if (is_main)
    emit(cg, "    enlng_native_thread_leave();\n");
  emit(cg, "    return %s;\n", is_main ? "0" : "_defer_ret");
}

static const char *ffi_c_type(uint8_t t) {
  switch (t) {
  case ENLNG_FFI_VOID: return "void";
  case ENLNG_FFI_I64:  return "int64_t";
  case ENLNG_FFI_I32:  return "int32_t";
  case ENLNG_FFI_F64:  return "double";
  case ENLNG_FFI_F32:  return "float";
  case ENLNG_FFI_U64:  return "uint64_t";
  case ENLNG_FFI_BOOL: return "bool";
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
  if (pc > 12) {
    for (int p = 0; p < pc; p++)
      emit(cg, "    (void)%s;\n", cn(stmt->as.func_def.params[p]));
    emit(cg, "    char _fmsg[320];\n");
    emit(cg, "    snprintf(_fmsg, sizeof(_fmsg), \"C library function '%%.120s' cannot take %d inputs (maximum is 12).\", ", pc);
    emit_escaped_string(cg, stmt->as.func_def.ffi_sym ? stmt->as.func_def.ffi_sym : "");
    emit(cg, ");\n");
    emit(cg, "    enlng_throw(_fmsg);\n");
    emit(cg, "    return enlng_make_null();\n");
    emit(cg, "}\n\n");
    return;
  }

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
    case ENLNG_FFI_U64:
      emit(cg, "    uint64_t _fa%d = 0;\n", p);
      emit(cg, "    if (!enlng_val_to_u64(%s, &_fa%d)) {\n", pname, p);
      emit(cg, "        char _fmsg[320];\n");
      emit(cg, "        snprintf(_fmsg, sizeof(_fmsg), \"Input %d of C function '%%.120s' needs an unsigned whole number, but got %%s.\", ", p + 1);
      emit_escaped_string(cg, stmt->as.func_def.ffi_sym ? stmt->as.func_def.ffi_sym : "");
      emit(cg, ", enlng_kind(%s));\n", pname);
      emit(cg, "        enlng_throw(_fmsg);\n");
      emit(cg, "    }\n");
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
    case ENLNG_FFI_F32:
      emit(cg, "    float _fa%d = 0.0f;\n", p);
      emit(cg, "    if (%s.type == ENLNG_VAL_FLOAT) _fa%d = (float)%s.as.f;\n", pname, p, pname);
      emit(cg, "    else if (%s.type == ENLNG_VAL_INT) _fa%d = (float)%s.as.i;\n", pname, p, pname);
      emit(cg, "    else {\n");
      emit(cg, "        char _fmsg[320];\n");
      emit(cg, "        snprintf(_fmsg, sizeof(_fmsg), \"Input %d of C function '%%.120s' needs a small float, but got %%s.\", ", p + 1);
      emit_escaped_string(cg, stmt->as.func_def.ffi_sym ? stmt->as.func_def.ffi_sym : "");
      emit(cg, ", enlng_kind(%s));\n", pname);
      emit(cg, "        enlng_throw(_fmsg);\n");
      emit(cg, "    }\n");
      break;
    case ENLNG_FFI_BOOL:
      emit(cg, "    if (%s.type != ENLNG_VAL_BOOL) {\n", pname);
      emit(cg, "        char _fmsg[320];\n");
      emit(cg, "        snprintf(_fmsg, sizeof(_fmsg), \"Input %d of C function '%%.120s' needs a boolean, but got %%s.\", ", p + 1);
      emit_escaped_string(cg, stmt->as.func_def.ffi_sym ? stmt->as.func_def.ffi_sym : "");
      emit(cg, ", enlng_kind(%s));\n", pname);
      emit(cg, "        enlng_throw(_fmsg);\n");
      emit(cg, "    }\n");
      emit(cg, "    bool _fa%d = %s.as.b;\n", p, pname);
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
      emit(cg, "    else if (%s.type == ENLNG_VAL_BYTES && %s.as.bytes) {\n", pname, pname);
      emit(cg, "        if (%s.as.bytes->frozen) enlng_throw(\"Cannot pass a frozen bytes buffer as a writable C pointer.\");\n", pname);
      emit(cg, "        _fa%d = (void *)%s.as.bytes->data;\n", p, pname);
      emit(cg, "    }\n");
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
    emit(cg, "    enlng_ffi_gil_held++;\n");
    emit(cg, "    _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    enlng_ffi_gil_held--;\n");
    emit(cg, "    if (enlng_cb_failed) { enlng_cb_failed = 0; enlng_throw(enlng_cb_err); }\n");
    emit(cg, "    return enlng_make_null();\n");
    break;
  case ENLNG_FFI_I64:
    emit(cg, "    enlng_ffi_gil_held++;\n");
    emit(cg, "    int64_t _fr = _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    enlng_ffi_gil_held--;\n");
    emit(cg, "    if (enlng_cb_failed) { enlng_cb_failed = 0; enlng_throw(enlng_cb_err); }\n");
    emit(cg, "    return enlng_make_int(_fr);\n");
    break;
  case ENLNG_FFI_I32:
    emit(cg, "    enlng_ffi_gil_held++;\n");
    emit(cg, "    int32_t _fr = _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    enlng_ffi_gil_held--;\n");
    emit(cg, "    if (enlng_cb_failed) { enlng_cb_failed = 0; enlng_throw(enlng_cb_err); }\n");
    emit(cg, "    return enlng_make_int((int64_t)_fr);\n");
    break;
  case ENLNG_FFI_U64:
    emit(cg, "    enlng_ffi_gil_held++;\n");
    emit(cg, "    uint64_t _fr = _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    enlng_ffi_gil_held--;\n");
    emit(cg, "    if (enlng_cb_failed) { enlng_cb_failed = 0; enlng_throw(enlng_cb_err); }\n");
    emit(cg, "    return enlng_make_u64(_fr);\n");
    break;
  case ENLNG_FFI_F64:
    emit(cg, "    enlng_ffi_gil_held++;\n");
    emit(cg, "    double _fr = _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    enlng_ffi_gil_held--;\n");
    emit(cg, "    if (enlng_cb_failed) { enlng_cb_failed = 0; enlng_throw(enlng_cb_err); }\n");
    emit(cg, "    return enlng_make_float(_fr);\n");
    break;
  case ENLNG_FFI_F32:
    emit(cg, "    enlng_ffi_gil_held++;\n");
    emit(cg, "    float _fr = _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    enlng_ffi_gil_held--;\n");
    emit(cg, "    if (enlng_cb_failed) { enlng_cb_failed = 0; enlng_throw(enlng_cb_err); }\n");
    emit(cg, "    return enlng_make_float((double)_fr);\n");
    break;
  case ENLNG_FFI_BOOL:
    emit(cg, "    enlng_ffi_gil_held++;\n");
    emit(cg, "    bool _fr = _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    enlng_ffi_gil_held--;\n");
    emit(cg, "    if (enlng_cb_failed) { enlng_cb_failed = 0; enlng_throw(enlng_cb_err); }\n");
    emit(cg, "    return enlng_make_bool(_fr);\n");
    break;
  case ENLNG_FFI_CSTR:
    emit(cg, "    enlng_ffi_gil_held++;\n");
    emit(cg, "    const char *_fr = _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    enlng_ffi_gil_held--;\n");
    emit(cg, "    if (enlng_cb_failed) { enlng_cb_failed = 0; enlng_throw(enlng_cb_err); }\n");
    emit(cg, "    return _fr ? enlng_make_string(_fr) : enlng_make_null();\n");
    break;
  case ENLNG_FFI_PTR:
    emit(cg, "    enlng_ffi_gil_held++;\n");
    emit(cg, "    void *_fr = _cfn(");
    for (int p = 0; p < pc; p++)
      emit(cg, "_fa%d%s", p, p < pc - 1 ? ", " : "");
    emit(cg, ");\n");
    emit(cg, "    enlng_ffi_gil_held--;\n");
    emit(cg, "    if (enlng_cb_failed) { enlng_cb_failed = 0; enlng_throw(enlng_cb_err); }\n");
    emit(cg, "    return _fr ? enlng_make_int((int64_t)(intptr_t)_fr) : enlng_make_null();\n");
    break;
  default:
    emit(cg, "    enlng_throw(\"Unknown C library return kind.\");\n");
    emit(cg, "    return enlng_make_null();\n");
    break;
  }
  emit(cg, "}\n\n");
}

/* ========================================================================= */
/*  MILESTONE 6: SOUND FIXED-POINT UNBOXED INT64 FAST-PATH                   */
/* ========================================================================= */

typedef struct {
  const char *names[256];
  int count;
} UnboxScope;

struct UnboxFnTable {
  ASTNode **fns;
  bool *eligible;
  int count;
};

typedef struct {
  bool can_bail;
  bool has_skip;
  const char *ext_vars[64];
  bool ext_written[64];
  int n_ext;
} LoopBodyInfo;

static bool unbox_scope_has(const UnboxScope *s, const char *name) {
  if (!s || !name)
    return false;
  for (int i = 0; i < s->count && i < 256; i++) {
    if (s->names[i] && strcmp(s->names[i], name) == 0)
      return true;
  }
  return false;
}

static bool unbox_scope_add(UnboxScope *s, const char *name) {
  if (!s || !name)
    return false;
  if (unbox_scope_has(s, name))
    return true;
  if (s->count >= 256)
    return false;
  s->names[s->count++] = name;
  return true;
}

static int unbox_find_fn(const UnboxFnTable *tbl, const char *name) {
  if (!tbl || !name)
    return -1;
  for (int i = 0; i < tbl->count; i++) {
    if (tbl->fns[i] && tbl->fns[i]->as.func_def.name &&
        strcmp(tbl->fns[i]->as.func_def.name, name) == 0)
      return i;
  }
  return -1;
}

static bool cg_is_pure_int_expr(const ASTNode *n, const UnboxScope *scope,
                                const UnboxFnTable *tbl);

static bool cg_is_pure_bool_expr(const ASTNode *n, const UnboxScope *scope,
                                 const UnboxFnTable *tbl) {
  if (!n)
    return false;
  switch (n->type) {
  case AST_EXPR_LITERAL_BOOL:
    return true;
  case AST_EXPR_UNARY:
    return n->as.unary_expr.op == ENLNG_TOKEN_NOT &&
           cg_is_pure_bool_expr(n->as.unary_expr.operand, scope, tbl);
  case AST_EXPR_BINARY:
    switch (n->as.binary_expr.op) {
    case ENLNG_TOKEN_EQ:
    case ENLNG_TOKEN_NEQ:
    case ENLNG_TOKEN_GT:
    case ENLNG_TOKEN_LT:
    case ENLNG_TOKEN_GTE:
    case ENLNG_TOKEN_LTE:
      return cg_is_pure_int_expr(n->as.binary_expr.left, scope, tbl) &&
             cg_is_pure_int_expr(n->as.binary_expr.right, scope, tbl);
    case ENLNG_TOKEN_AND:
    case ENLNG_TOKEN_OR:
      return cg_is_pure_bool_expr(n->as.binary_expr.left, scope, tbl) &&
             cg_is_pure_bool_expr(n->as.binary_expr.right, scope, tbl);
    default:
      return false;
    }
  default:
    return false;
  }
}

static bool cg_is_pure_int_expr(const ASTNode *n, const UnboxScope *scope,
                                const UnboxFnTable *tbl) {
  if (!n)
    return false;
  switch (n->type) {
  case AST_EXPR_LITERAL_INT:
    return true;
  case AST_EXPR_VARIABLE:
    return unbox_scope_has(scope, n->as.variable.name);
  case AST_EXPR_UNARY:
    return n->as.unary_expr.op == ENLNG_TOKEN_SUB &&
           cg_is_pure_int_expr(n->as.unary_expr.operand, scope, tbl);
  case AST_EXPR_BINARY:
    switch (n->as.binary_expr.op) {
    case ENLNG_TOKEN_ADD:
    case ENLNG_TOKEN_SUB:
    case ENLNG_TOKEN_MUL:
    case ENLNG_TOKEN_MOD:
      return cg_is_pure_int_expr(n->as.binary_expr.left, scope, tbl) &&
             cg_is_pure_int_expr(n->as.binary_expr.right, scope, tbl);
    default:
      return false;
    }
  case AST_EXPR_TERNARY:
    return cg_is_pure_bool_expr(n->as.ternary.cond, scope, tbl) &&
           cg_is_pure_int_expr(n->as.ternary.yes, scope, tbl) &&
           cg_is_pure_int_expr(n->as.ternary.no, scope, tbl);
  case AST_EXPR_CALL: {
    if (n->as.call_expr.builtin_only)
      return false;
    const char *fname = n->as.call_expr.func_name;
    if (!fname || unbox_scope_has(scope, fname))
      return false;
    int idx = unbox_find_fn(tbl, fname);
    if (idx < 0 || !tbl->eligible[idx])
      return false;
    ASTNode *fn = tbl->fns[idx];
    if (n->as.call_expr.arg_count != fn->as.func_def.param_count ||
        n->as.call_expr.arg_count > 16)
      return false;
    for (int i = 0; i < n->as.call_expr.arg_count; i++) {
      if (!cg_is_pure_int_expr(n->as.call_expr.args[i], scope, tbl))
        return false;
    }
    return true;
  }
  default:
    return false;
  }
}

static bool cg_has_defer_block(ASTNode **stmts, int count) {
  for (int i = 0; i < count; i++) {
    ASTNode *s = stmts[i];
    if (!s)
      continue;
    switch (s->type) {
    case AST_DEFER:
      return true;
    case AST_WHEN:
      if (cg_has_defer_block(s->as.when_stmt.then_body, s->as.when_stmt.then_count) ||
          cg_has_defer_block(s->as.when_stmt.else_body, s->as.when_stmt.else_count))
        return true;
      break;
    case AST_FOR_RANGE:
      if (cg_has_defer_block(s->as.for_range.body, s->as.for_range.body_count))
        return true;
      break;
    case AST_FOR_PAIR:
      if (cg_has_defer_block(s->as.for_pair.body, s->as.for_pair.body_count))
        return true;
      break;
    case AST_FOR_EACH:
      if (cg_has_defer_block(s->as.for_each.body, s->as.for_each.body_count))
        return true;
      break;
    case AST_REPEAT_WHILE:
    case AST_REPEAT_UNTIL:
      if (cg_has_defer_block(s->as.repeat_loop.body, s->as.repeat_loop.body_count))
        return true;
      break;
    case AST_REPEAT_TIMES:
      if (cg_has_defer_block(s->as.repeat_times.body, s->as.repeat_times.body_count))
        return true;
      break;
    case AST_TRY:
      if (cg_has_defer_block(s->as.try_stmt.body, s->as.try_stmt.body_count) ||
          cg_has_defer_block(s->as.try_stmt.handler, s->as.try_stmt.handler_count))
        return true;
      break;
    default:
      break;
    }
  }
  return false;
}

static bool cg_block_always_returns(ASTNode **stmts, int count) {
  for (int i = 0; i < count; i++) {
    ASTNode *s = stmts[i];
    if (!s)
      continue;
    if (s->type == AST_GIVE && s->as.give_stmt.expr != NULL)
      return true;
    if (s->type == AST_WHEN && s->as.when_stmt.else_count > 0) {
      if (cg_block_always_returns(s->as.when_stmt.then_body, s->as.when_stmt.then_count) &&
          cg_block_always_returns(s->as.when_stmt.else_body, s->as.when_stmt.else_count))
        return true;
    }
  }
  return false;
}

static bool cg_check_unbox_block(ASTNode **stmts, int count, UnboxScope *scope,
                                 const UnboxFnTable *tbl, int loop_depth) {
  for (int i = 0; i < count; i++) {
    ASTNode *s = stmts[i];
    if (!s)
      continue;
    switch (s->type) {
    case AST_DECLARATION:
      if (!s->as.decl.name || unbox_scope_has(scope, s->as.decl.name))
        return false;
      if (!cg_is_pure_int_expr(s->as.decl.init_expr, scope, tbl))
        return false;
      if (!unbox_scope_add(scope, s->as.decl.name))
        return false;
      break;
    case AST_MUTATION:
      if (!s->as.mutation.name)
        return false;
      if (s->as.mutation.op == ENLNG_TOKEN_ASSIGN) {
        if (!cg_is_pure_int_expr(s->as.mutation.val_expr, scope, tbl))
          return false;
        if (!unbox_scope_add(scope, s->as.mutation.name))
          return false;
      } else if (s->as.mutation.op == ENLNG_TOKEN_INC_BY ||
                 s->as.mutation.op == ENLNG_TOKEN_DEC_BY) {
        if (!unbox_scope_has(scope, s->as.mutation.name))
          return false;
        if (!cg_is_pure_int_expr(s->as.mutation.val_expr, scope, tbl))
          return false;
      } else {
        return false;
      }
      break;
    case AST_WHEN: {
      if (!cg_is_pure_bool_expr(s->as.when_stmt.condition, scope, tbl))
        return false;
      int saved = scope->count;
      if (!cg_check_unbox_block(s->as.when_stmt.then_body, s->as.when_stmt.then_count,
                                scope, tbl, loop_depth))
        return false;
      scope->count = saved;
      if (!cg_check_unbox_block(s->as.when_stmt.else_body, s->as.when_stmt.else_count,
                                scope, tbl, loop_depth))
        return false;
      scope->count = saved;
      break;
    }
    case AST_FOR_RANGE: {
      if (!s->as.for_range.var_name)
        return false;
      if (!cg_is_pure_int_expr(s->as.for_range.start_expr, scope, tbl) ||
          !cg_is_pure_int_expr(s->as.for_range.end_expr, scope, tbl))
        return false;
      if (s->as.for_range.step_expr &&
          !cg_is_pure_int_expr(s->as.for_range.step_expr, scope, tbl))
        return false;
      int saved = scope->count;
      if (!unbox_scope_add(scope, s->as.for_range.var_name))
        return false;
      if (!cg_check_unbox_block(s->as.for_range.body, s->as.for_range.body_count,
                                scope, tbl, loop_depth + 1))
        return false;
      scope->count = saved;
      break;
    }
    case AST_STOP:
    case AST_SKIP:
      if (loop_depth <= 0)
        return false;
      break;
    case AST_GIVE:
      if (!s->as.give_stmt.expr ||
          !cg_is_pure_int_expr(s->as.give_stmt.expr, scope, tbl))
        return false;
      break;
    case AST_EXPR_STMT:
      if (!cg_is_pure_int_expr(s->as.expr_stmt.expr, scope, tbl))
        return false;
      break;
    default:
      return false;
    }
  }
  return true;
}

static UnboxFnTable *cg_analyze_unbox(ASTNode *program) {
  UnboxFnTable *tbl = (UnboxFnTable *)calloc(1, sizeof(UnboxFnTable));
  if (!tbl || !program || program->type != AST_PROGRAM)
    return tbl;
  int cap = program->as.program.count;
  if (cap <= 0)
    return tbl;
  tbl->fns = (ASTNode **)calloc((size_t)cap, sizeof(ASTNode *));
  tbl->eligible = (bool *)calloc((size_t)cap, sizeof(bool));
  if (!tbl->fns || !tbl->eligible)
    return tbl;

  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *s = program->as.program.statements[i];
    if (!s || s->type != AST_FUNCTION || !s->as.func_def.name)
      continue;
    if (unbox_find_fn(tbl, s->as.func_def.name) >= 0)
      continue;
    int idx = tbl->count++;
    tbl->fns[idx] = s;
    bool has_implicit = s->as.func_def.body_count > 0 &&
                        s->as.func_def.body[s->as.func_def.body_count - 1] &&
                        s->as.func_def.body[s->as.func_def.body_count - 1]->type == AST_EXPR_STMT;
    bool cand = !s->as.func_def.is_ffi &&
                !s->as.func_def.has_defaults &&
                s->as.func_def.vararg_idx < 0 &&
                s->as.func_def.kwarg_idx < 0 &&
                s->as.func_def.hidden_count == 0 &&
                s->as.func_def.param_count <= 16 &&
                s->as.func_def.body_count > 0 &&
                !cg_has_defer_block(s->as.func_def.body, s->as.func_def.body_count) &&
                (cg_block_always_returns(s->as.func_def.body, s->as.func_def.body_count) ||
                 has_implicit);
    tbl->eligible[idx] = cand;
  }

  bool changed = true;
  while (changed) {
    changed = false;
    for (int i = 0; i < tbl->count; i++) {
      if (!tbl->eligible[i])
        continue;
      ASTNode *fn = tbl->fns[i];
      UnboxScope sc;
      sc.count = 0;
      bool ok = true;
      for (int p = 0; p < fn->as.func_def.param_count; p++) {
        if (!unbox_scope_add(&sc, fn->as.func_def.params[p])) {
          ok = false;
          break;
        }
      }
      if (ok) {
        ok = cg_check_unbox_block(fn->as.func_def.body, fn->as.func_def.body_count,
                                  &sc, tbl, 0);
      }
      if (!ok) {
        tbl->eligible[i] = false;
        changed = true;
      }
    }
  }
  return tbl;
}

static void unbox_table_free(UnboxFnTable *tbl) {
  if (!tbl)
    return;
  free(tbl->fns);
  free(tbl->eligible);
  free(tbl);
}

static bool cg_block_has_skip_nonnested(ASTNode **stmts, int count) {
  for (int i = 0; i < count; i++) {
    ASTNode *s = stmts[i];
    if (!s)
      continue;
    if (s->type == AST_SKIP)
      return true;
    if (s->type == AST_WHEN) {
      if (cg_block_has_skip_nonnested(s->as.when_stmt.then_body, s->as.when_stmt.then_count) ||
          cg_block_has_skip_nonnested(s->as.when_stmt.else_body, s->as.when_stmt.else_count))
        return true;
    }
  }
  return false;
}

static void emit_unboxed_expr(CodeGen *cg, ASTNode *n, UnboxFnTable *tbl,
                              const char *on_fail);

static void emit_unboxed_bool(CodeGen *cg, ASTNode *n, UnboxFnTable *tbl,
                              const char *on_fail) {
  if (!n) {
    emit(cg, "false");
    return;
  }
  switch (n->type) {
  case AST_EXPR_LITERAL_BOOL:
    emit(cg, "%s", n->as.literal.bool_val ? "true" : "false");
    break;
  case AST_EXPR_UNARY:
    emit(cg, "(!(");
    emit_unboxed_bool(cg, n->as.unary_expr.operand, tbl, on_fail);
    emit(cg, "))");
    break;
  case AST_EXPR_BINARY:
    if (n->as.binary_expr.op == ENLNG_TOKEN_AND ||
        n->as.binary_expr.op == ENLNG_TOKEN_OR) {
      emit(cg, "((");
      emit_unboxed_bool(cg, n->as.binary_expr.left, tbl, on_fail);
      emit(cg, ") %s (", n->as.binary_expr.op == ENLNG_TOKEN_AND ? "&&" : "||");
      emit_unboxed_bool(cg, n->as.binary_expr.right, tbl, on_fail);
      emit(cg, "))");
    } else {
      int uid = cg->temp_var_id++;
      const char *cmp = "==";
      switch (n->as.binary_expr.op) {
      case ENLNG_TOKEN_EQ:  cmp = "=="; break;
      case ENLNG_TOKEN_NEQ: cmp = "!="; break;
      case ENLNG_TOKEN_GT:  cmp = ">";  break;
      case ENLNG_TOKEN_LT:  cmp = "<";  break;
      case ENLNG_TOKEN_GTE: cmp = ">="; break;
      case ENLNG_TOKEN_LTE: cmp = "<="; break;
      default: break;
      }
      emit(cg, "({ int64_t _bl%d = ", uid);
      emit_unboxed_expr(cg, n->as.binary_expr.left, tbl, on_fail);
      emit(cg, "; int64_t _br%d = ", uid);
      emit_unboxed_expr(cg, n->as.binary_expr.right, tbl, on_fail);
      emit(cg, "; _bl%d %s _br%d; })", uid, cmp, uid);
    }
    break;
  default:
    emit(cg, "false");
    break;
  }
}

static void emit_unboxed_expr(CodeGen *cg, ASTNode *n, UnboxFnTable *tbl,
                              const char *on_fail) {
  if (!n) {
    emit(cg, "0LL");
    return;
  }
  switch (n->type) {
  case AST_EXPR_LITERAL_INT:
    if (n->as.literal.int_val == INT64_MIN)
      emit(cg, "INT64_MIN");
    else
      emit(cg, "%lldLL", (long long)n->as.literal.int_val);
    break;
  case AST_EXPR_VARIABLE:
    emit(cg, "_u_%s", n->as.variable.name);
    break;
  case AST_EXPR_UNARY: {
    int uid = cg->temp_var_id++;
    emit(cg, "({ int64_t _uo%d = ", uid);
    emit_unboxed_expr(cg, n->as.unary_expr.operand, tbl, on_fail);
    emit(cg, "; int64_t _ur%d; if (!enlng_u_neg(_uo%d, &_ur%d)) %s; _ur%d; })",
         uid, uid, uid, on_fail, uid);
    break;
  }
  case AST_EXPR_BINARY: {
    int uid = cg->temp_var_id++;
    const char *helper = "enlng_u_add";
    switch (n->as.binary_expr.op) {
    case ENLNG_TOKEN_ADD: helper = "enlng_u_add"; break;
    case ENLNG_TOKEN_SUB: helper = "enlng_u_sub"; break;
    case ENLNG_TOKEN_MUL: helper = "enlng_u_mul"; break;
    case ENLNG_TOKEN_MOD: helper = "enlng_u_mod"; break;
    default: break;
    }
    emit(cg, "({ int64_t _ul%d = ", uid);
    emit_unboxed_expr(cg, n->as.binary_expr.left, tbl, on_fail);
    emit(cg, "; int64_t _ur%d = ", uid);
    emit_unboxed_expr(cg, n->as.binary_expr.right, tbl, on_fail);
    emit(cg, "; int64_t _ures%d; if (!%s(_ul%d, _ur%d, &_ures%d)) %s; _ures%d; })",
         uid, helper, uid, uid, uid, on_fail, uid);
    break;
  }
  case AST_EXPR_TERNARY:
    emit(cg, "((");
    emit_unboxed_bool(cg, n->as.ternary.cond, tbl, on_fail);
    emit(cg, ") ? (");
    emit_unboxed_expr(cg, n->as.ternary.yes, tbl, on_fail);
    emit(cg, ") : (");
    emit_unboxed_expr(cg, n->as.ternary.no, tbl, on_fail);
    emit(cg, "))");
    break;
  case AST_EXPR_CALL: {
    int uid = cg->temp_var_id++;
    int argc = n->as.call_expr.arg_count;
    emit(cg, "({ ");
    for (int i = 0; i < argc; i++) {
      emit(cg, "int64_t _ca%d_%d = ", uid, i);
      emit_unboxed_expr(cg, n->as.call_expr.args[i], tbl, on_fail);
      emit(cg, "; ");
    }
    emit(cg, "int64_t _cr%d = 0; if (!__unboxed_%s(", uid,
         n->as.call_expr.func_name);
    for (int i = 0; i < argc; i++) {
      emit(cg, "_ca%d_%d, ", uid, i);
    }
    emit(cg, "&_cr%d)) %s; _cr%d; })", uid, on_fail, uid);
    break;
  }
  default:
    emit(cg, "0LL");
    break;
  }
}

static void emit_unboxed_block(CodeGen *cg, ASTNode **stmts, int count,
                               UnboxScope *scope, UnboxFnTable *tbl,
                               const char *on_fail, int cont_id,
                               bool cont_in_loop) {
  for (int i = 0; i < count; i++) {
    ASTNode *s = stmts[i];
    if (!s)
      continue;
    switch (s->type) {
    case AST_DECLARATION:
      unbox_scope_add(scope, s->as.decl.name);
      emit_indent(cg);
      emit(cg, "int64_t _u_%s = ", s->as.decl.name);
      emit_unboxed_expr(cg, s->as.decl.init_expr, tbl, on_fail);
      emit(cg, ";\n");
      break;
    case AST_MUTATION:
      if (s->as.mutation.op == ENLNG_TOKEN_ASSIGN) {
        bool already = unbox_scope_has(scope, s->as.mutation.name);
        if (!already)
          unbox_scope_add(scope, s->as.mutation.name);
        emit_indent(cg);
        emit(cg, already ? "_u_%s = " : "int64_t _u_%s = ", s->as.mutation.name);
        emit_unboxed_expr(cg, s->as.mutation.val_expr, tbl, on_fail);
        emit(cg, ";\n");
      } else {
        int uid = cg->temp_var_id++;
        emit_indent(cg);
        emit(cg, "{ int64_t _mv%d = ", uid);
        emit_unboxed_expr(cg, s->as.mutation.val_expr, tbl, on_fail);
        emit(cg, "; if (!%s(_u_%s, _mv%d, &_u_%s)) %s; }\n",
             s->as.mutation.op == ENLNG_TOKEN_INC_BY ? "enlng_u_add" : "enlng_u_sub",
             s->as.mutation.name, uid, s->as.mutation.name, on_fail);
      }
      break;
    case AST_WHEN: {
      emit_indent(cg);
      emit(cg, "if (");
      emit_unboxed_bool(cg, s->as.when_stmt.condition, tbl, on_fail);
      emit(cg, ") {\n");
      cg->indent_level++;
      int saved = scope->count;
      emit_unboxed_block(cg, s->as.when_stmt.then_body, s->as.when_stmt.then_count,
                         scope, tbl, on_fail, cont_id, cont_in_loop);
      scope->count = saved;
      cg->indent_level--;
      if (s->as.when_stmt.else_count > 0) {
        emit_indent(cg);
        emit(cg, "} else {\n");
        cg->indent_level++;
        emit_unboxed_block(cg, s->as.when_stmt.else_body, s->as.when_stmt.else_count,
                           scope, tbl, on_fail, cont_id, cont_in_loop);
        scope->count = saved;
        cg->indent_level--;
      }
      emit_indent(cg);
      emit(cg, "}\n");
      break;
    }
    case AST_FOR_RANGE: {
      int uid = cg->temp_var_id++;
      emit_indent(cg);
      emit(cg, "{\n");
      cg->indent_level++;
      emit_indent(cg);
      emit(cg, "int64_t _fs%d = ", uid);
      emit_unboxed_expr(cg, s->as.for_range.start_expr, tbl, on_fail);
      emit(cg, ";\n");
      emit_indent(cg);
      emit(cg, "int64_t _fe%d = ", uid);
      emit_unboxed_expr(cg, s->as.for_range.end_expr, tbl, on_fail);
      emit(cg, ";\n");
      emit_indent(cg);
      if (s->as.for_range.step_expr) {
        emit(cg, "int64_t _fst%d = ", uid);
        emit_unboxed_expr(cg, s->as.for_range.step_expr, tbl, on_fail);
        emit(cg, ";\n");
      } else {
        emit(cg, "int64_t _fst%d = 1;\n", uid);
      }
      emit_indent(cg);
      emit(cg, "if (_fst%d == 0) %s;\n", uid, on_fail);
      emit_indent(cg);
      emit(cg, "for (int64_t _fit%d = _fs%d; _fst%d > 0 ? _fit%d <= _fe%d : _fit%d >= _fe%d; ) {\n",
           uid, uid, uid, uid, uid, uid, uid);
      cg->indent_level++;
      emit_indent(cg);
      emit(cg, "int64_t _u_%s = _fit%d; (void)_u_%s;\n",
           s->as.for_range.var_name, uid, s->as.for_range.var_name);
      int saved = scope->count;
      unbox_scope_add(scope, s->as.for_range.var_name);
      emit_unboxed_block(cg, s->as.for_range.body, s->as.for_range.body_count,
                         scope, tbl, on_fail, uid, true);
      scope->count = saved;
      if (cg_block_has_skip_nonnested(s->as.for_range.body, s->as.for_range.body_count)) {
        emit_indent(cg);
        emit(cg, "_uc_%d: ;\n", uid);
      }
      emit_indent(cg);
      emit(cg, "int64_t _fnext%d; if (!enlng_u_add(_fit%d, _fst%d, &_fnext%d)) break; _fit%d = _fnext%d;\n",
           uid, uid, uid, uid, uid, uid);
      cg->indent_level--;
      emit_indent(cg);
      emit(cg, "}\n");
      cg->indent_level--;
      emit_indent(cg);
      emit(cg, "}\n");
      break;
    }
    case AST_STOP:
      emit_indent(cg);
      emit(cg, "break;\n");
      break;
    case AST_SKIP:
      emit_indent(cg);
      emit(cg, cont_in_loop ? "goto _uc_%d;\n" : "goto _fast_cont%d;\n", cont_id);
      break;
    case AST_GIVE:
      emit_indent(cg);
      emit(cg, "{ *_u_out = ");
      emit_unboxed_expr(cg, s->as.give_stmt.expr, tbl, on_fail);
      emit(cg, "; return true; }\n");
      break;
    case AST_EXPR_STMT:
      emit_indent(cg);
      emit(cg, "(void)(");
      emit_unboxed_expr(cg, s->as.expr_stmt.expr, tbl, on_fail);
      emit(cg, ");\n");
      break;
    default:
      break;
    }
  }
}

static void emit_unboxed_fn(CodeGen *cg, ASTNode *fn, UnboxFnTable *tbl) {
  emit(cg, "static bool __unboxed_%s(", fn->as.func_def.name);
  for (int p = 0; p < fn->as.func_def.param_count; p++) {
    emit(cg, "int64_t _u_%s, ", fn->as.func_def.params[p]);
  }
  emit(cg, "int64_t *_u_out) {\n");
  UnboxScope sc;
  sc.count = 0;
  for (int p = 0; p < fn->as.func_def.param_count; p++)
    unbox_scope_add(&sc, fn->as.func_def.params[p]);
  cg->indent_level = 1;
  int bc = fn->as.func_def.body_count;
  bool has_implicit = bc > 0 && fn->as.func_def.body[bc - 1] &&
                      fn->as.func_def.body[bc - 1]->type == AST_EXPR_STMT;
  emit_unboxed_block(cg, fn->as.func_def.body, has_implicit ? bc - 1 : bc,
                     &sc, tbl, "return false", -1, true);
  if (has_implicit) {
    emit_indent(cg);
    emit(cg, "*_u_out = ");
    emit_unboxed_expr(cg, fn->as.func_def.body[bc - 1]->as.expr_stmt.expr,
                      tbl, "return false");
    emit(cg, ";\n");
    emit_indent(cg);
    emit(cg, "return true;\n");
  } else {
    emit_indent(cg);
    emit(cg, "return false;\n");
  }
  cg->indent_level = 0;
  emit(cg, "}\n\n");
}

static bool loop_add_ext_var(LoopBodyInfo *info, const char *name, bool written) {
  for (int i = 0; i < info->n_ext; i++) {
    if (strcmp(info->ext_vars[i], name) == 0) {
      if (written)
        info->ext_written[i] = true;
      return true;
    }
  }
  if (info->n_ext >= 64)
    return false;
  info->ext_vars[info->n_ext] = name;
  info->ext_written[info->n_ext] = written;
  info->n_ext++;
  return true;
}

static bool cg_check_loop_expr(CodeGen *cg, const ASTNode *n, const char *for_var,
                               const UnboxScope *locals, const UnboxFnTable *tbl,
                               LoopBodyInfo *info);

static bool cg_check_loop_bool(CodeGen *cg, const ASTNode *n, const char *for_var,
                               const UnboxScope *locals, const UnboxFnTable *tbl,
                               LoopBodyInfo *info) {
  if (!n)
    return false;
  switch (n->type) {
  case AST_EXPR_LITERAL_BOOL:
    return true;
  case AST_EXPR_UNARY:
    return n->as.unary_expr.op == ENLNG_TOKEN_NOT &&
           cg_check_loop_bool(cg, n->as.unary_expr.operand, for_var, locals, tbl, info);
  case AST_EXPR_BINARY:
    switch (n->as.binary_expr.op) {
    case ENLNG_TOKEN_EQ:
    case ENLNG_TOKEN_NEQ:
    case ENLNG_TOKEN_GT:
    case ENLNG_TOKEN_LT:
    case ENLNG_TOKEN_GTE:
    case ENLNG_TOKEN_LTE:
      return cg_check_loop_expr(cg, n->as.binary_expr.left, for_var, locals, tbl, info) &&
             cg_check_loop_expr(cg, n->as.binary_expr.right, for_var, locals, tbl, info);
    case ENLNG_TOKEN_AND:
    case ENLNG_TOKEN_OR:
      return cg_check_loop_bool(cg, n->as.binary_expr.left, for_var, locals, tbl, info) &&
             cg_check_loop_bool(cg, n->as.binary_expr.right, for_var, locals, tbl, info);
    default:
      return false;
    }
  default:
    return false;
  }
}

static bool cg_check_loop_expr(CodeGen *cg, const ASTNode *n, const char *for_var,
                               const UnboxScope *locals, const UnboxFnTable *tbl,
                               LoopBodyInfo *info) {
  if (!n)
    return false;
  switch (n->type) {
  case AST_EXPR_LITERAL_INT:
    return true;
  case AST_EXPR_VARIABLE: {
    const char *v = n->as.variable.name;
    if (!v)
      return false;
    if (strcmp(v, for_var) == 0 || unbox_scope_has(locals, v))
      return true;
    if (fn_global_has(v))
      return false;
    if (scope_has(cg, v) || is_global_decl(cg, v))
      return loop_add_ext_var(info, v, false);
    return false;
  }
  case AST_EXPR_UNARY:
    if (n->as.unary_expr.op != ENLNG_TOKEN_SUB)
      return false;
    info->can_bail = true;
    return cg_check_loop_expr(cg, n->as.unary_expr.operand, for_var, locals, tbl, info);
  case AST_EXPR_BINARY:
    switch (n->as.binary_expr.op) {
    case ENLNG_TOKEN_ADD:
    case ENLNG_TOKEN_SUB:
    case ENLNG_TOKEN_MUL:
    case ENLNG_TOKEN_MOD:
      info->can_bail = true;
      return cg_check_loop_expr(cg, n->as.binary_expr.left, for_var, locals, tbl, info) &&
             cg_check_loop_expr(cg, n->as.binary_expr.right, for_var, locals, tbl, info);
    default:
      return false;
    }
  case AST_EXPR_TERNARY:
    return cg_check_loop_bool(cg, n->as.ternary.cond, for_var, locals, tbl, info) &&
           cg_check_loop_expr(cg, n->as.ternary.yes, for_var, locals, tbl, info) &&
           cg_check_loop_expr(cg, n->as.ternary.no, for_var, locals, tbl, info);
  case AST_EXPR_CALL: {
    if (n->as.call_expr.builtin_only)
      return false;
    const char *fname = n->as.call_expr.func_name;
    if (!fname || strcmp(fname, for_var) == 0 || unbox_scope_has(locals, fname) ||
        scope_has(cg, fname) || is_global_decl(cg, fname))
      return false;
    int idx = unbox_find_fn(tbl, fname);
    if (idx < 0 || !tbl->eligible[idx])
      return false;
    ASTNode *fn = tbl->fns[idx];
    if (n->as.call_expr.arg_count != fn->as.func_def.param_count ||
        n->as.call_expr.arg_count > 16)
      return false;
    info->can_bail = true;
    for (int i = 0; i < n->as.call_expr.arg_count; i++) {
      if (!cg_check_loop_expr(cg, n->as.call_expr.args[i], for_var, locals, tbl, info))
        return false;
    }
    return true;
  }
  default:
    return false;
  }
}

static bool cg_check_loop_stmts(CodeGen *cg, ASTNode **stmts, int count,
                                const char *for_var, UnboxScope *locals,
                                const UnboxFnTable *tbl, LoopBodyInfo *info) {
  for (int i = 0; i < count; i++) {
    ASTNode *s = stmts[i];
    if (!s)
      continue;
    switch (s->type) {
    case AST_DECLARATION: {
      const char *nm = s->as.decl.name;
      if (!nm || strcmp(nm, for_var) == 0 || unbox_scope_has(locals, nm) ||
          scope_has(cg, nm) || is_global_decl(cg, nm) || fn_global_has(nm))
        return false;
      if (!cg_check_loop_expr(cg, s->as.decl.init_expr, for_var, locals, tbl, info))
        return false;
      if (!unbox_scope_add(locals, nm))
        return false;
      break;
    }
    case AST_MUTATION: {
      const char *nm = s->as.mutation.name;
      if (!nm || strcmp(nm, for_var) == 0 || fn_global_has(nm))
        return false;
      if (!cg_check_loop_expr(cg, s->as.mutation.val_expr, for_var, locals, tbl, info))
        return false;
      if (s->as.mutation.op == ENLNG_TOKEN_ASSIGN) {
        if (unbox_scope_has(locals, nm)) {
          /* existing loop-local variable */
        } else if (scope_has(cg, nm) || is_global_decl(cg, nm)) {
          if (!loop_add_ext_var(info, nm, true))
            return false;
        } else {
          if (!unbox_scope_add(locals, nm))
            return false;
        }
      } else if (s->as.mutation.op == ENLNG_TOKEN_INC_BY ||
                 s->as.mutation.op == ENLNG_TOKEN_DEC_BY) {
        info->can_bail = true;
        if (unbox_scope_has(locals, nm)) {
          /* existing loop-local variable */
        } else if (scope_has(cg, nm) || is_global_decl(cg, nm)) {
          if (!loop_add_ext_var(info, nm, true))
            return false;
        } else {
          return false;
        }
      } else {
        return false;
      }
      break;
    }
    case AST_WHEN: {
      if (!cg_check_loop_bool(cg, s->as.when_stmt.condition, for_var, locals, tbl, info))
        return false;
      int saved = locals->count;
      if (!cg_check_loop_stmts(cg, s->as.when_stmt.then_body, s->as.when_stmt.then_count,
                               for_var, locals, tbl, info))
        return false;
      locals->count = saved;
      if (!cg_check_loop_stmts(cg, s->as.when_stmt.else_body, s->as.when_stmt.else_count,
                               for_var, locals, tbl, info))
        return false;
      locals->count = saved;
      break;
    }
    case AST_STOP:
      break;
    case AST_SKIP:
      info->has_skip = true;
      break;
    case AST_EXPR_STMT:
      if (!cg_check_loop_expr(cg, s->as.expr_stmt.expr, for_var, locals, tbl, info))
        return false;
      break;
    default:
      return false;
    }
  }
  return true;
}

static bool cg_try_emit_fast_for_range(CodeGen *cg, ASTNode *n, int ogc, int igc) {
  if (!cg || !n || cg_in_defer_body || cg_fn_has_defer || !g_unbox_tbl)
    return false;
  if (!n->as.for_range.var_name)
    return false;

  LoopBodyInfo info;
  memset(&info, 0, sizeof(info));
  UnboxScope locals;
  locals.count = 0;
  if (!cg_check_loop_stmts(cg, n->as.for_range.body, n->as.for_range.body_count,
                           n->as.for_range.var_name, &locals, g_unbox_tbl, &info))
    return false;

  int lid = cg->temp_var_id++;
  char bail_stmt[64];
  snprintf(bail_stmt, sizeof(bail_stmt), "goto _fast_bail%d", lid);

  emit_indent(cg);
  emit(cg, "{\n");
  cg->indent_level++;

  emit_indent(cg);
  emit(cg, "int _gcs_outer%d = _gc_frame.count; (void)_gcs_outer%d;\n", ogc, ogc);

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
  emit(cg, "bool _fast_ran%d = false;\n", lid);
  emit_indent(cg);
  emit(cg, "bool _fbailed%d = false;\n", lid);
  emit_indent(cg);
  emit(cg, "int64_t _fresume%d = _start;\n", lid);

  emit_indent(cg);
  emit(cg, "if (");
  if (info.n_ext == 0) {
    emit(cg, "1");
  } else {
    for (int k = 0; k < info.n_ext; k++) {
      emit(cg, "%s.type == ENLNG_VAL_INT%s", cn(info.ext_vars[k]),
           k < info.n_ext - 1 ? " && " : "");
    }
  }
  emit(cg, ") {\n");
  cg->indent_level++;

  emit_indent(cg);
  emit(cg, "_fast_ran%d = true;\n", lid);

  UnboxScope emit_sc;
  emit_sc.count = 0;
  unbox_scope_add(&emit_sc, n->as.for_range.var_name);
  for (int k = 0; k < info.n_ext; k++) {
    unbox_scope_add(&emit_sc, info.ext_vars[k]);
    emit_indent(cg);
    emit(cg, "int64_t _u_%s = %s.as.i;\n", info.ext_vars[k], cn(info.ext_vars[k]));
    if (info.can_bail && info.ext_written[k]) {
      emit_indent(cg);
      emit(cg, "int64_t _snap_%s_%d = _u_%s;\n", info.ext_vars[k], lid, info.ext_vars[k]);
    }
  }

  emit_indent(cg);
  emit(cg, "int64_t _fit%d = _start;\n", lid);
  emit_indent(cg);
  emit(cg, "for (; _step > 0 ? _fit%d <= _end : _fit%d >= _end; ) {\n", lid, lid);
  cg->indent_level++;

  emit_indent(cg);
  emit(cg, "int64_t _u_%s = _fit%d; (void)_u_%s;\n",
       n->as.for_range.var_name, lid, n->as.for_range.var_name);
  if (info.can_bail) {
    for (int k = 0; k < info.n_ext; k++) {
      if (info.ext_written[k]) {
        emit_indent(cg);
        emit(cg, "_snap_%s_%d = _u_%s;\n", info.ext_vars[k], lid, info.ext_vars[k]);
      }
    }
  }

  emit_unboxed_block(cg, n->as.for_range.body, n->as.for_range.body_count,
                     &emit_sc, g_unbox_tbl, bail_stmt, lid, false);

  if (info.has_skip) {
    emit_indent(cg);
    emit(cg, "_fast_cont%d: ;\n", lid);
  }
  emit_indent(cg);
  emit(cg, "enlng_gc_safepoint();\n");
  emit_indent(cg);
  emit(cg, "int64_t _fnext%d; if (!enlng_u_add(_fit%d, _step, &_fnext%d)) break; _fit%d = _fnext%d;\n",
       lid, lid, lid, lid, lid);

  cg->indent_level--;
  emit_indent(cg);
  emit(cg, "}\n");

  if (info.can_bail) {
    emit_indent(cg);
    emit(cg, "goto _fast_done%d;\n", lid);
    emit_indent(cg);
    emit(cg, "_fast_bail%d:\n", lid);
    for (int k = 0; k < info.n_ext; k++) {
      if (info.ext_written[k]) {
        emit_indent(cg);
        emit(cg, "_u_%s = _snap_%s_%d;\n", info.ext_vars[k], info.ext_vars[k], lid);
      }
    }
    emit_indent(cg);
    emit(cg, "_fbailed%d = true;\n", lid);
    emit_indent(cg);
    emit(cg, "_fresume%d = _fit%d;\n", lid, lid);
    emit_indent(cg);
    emit(cg, "_fast_done%d: ;\n", lid);
  }

  for (int k = 0; k < info.n_ext; k++) {
    if (info.ext_written[k]) {
      emit_indent(cg);
      emit(cg, "%s = enlng_make_int(_u_%s);\n", cn(info.ext_vars[k]), info.ext_vars[k]);
    }
  }

  cg->indent_level--;
  emit_indent(cg);
  emit(cg, "}\n");

  /* Boxed fallback loop: runs only if fast-path skipped (non-int) or overflowed mid-loop */
  emit_indent(cg);
  emit(cg, "if (!_fast_ran%d || _fbailed%d) {\n", lid, lid);
  cg->indent_level++;
  emit_indent(cg);
  emit(cg, "uint32_t _gctick%d = 0;\n", igc);
  emit_indent(cg);
  emit(cg, "for (int64_t _it = _fresume%d; _step > 0 ? _it <= _end : _it >= _end; _it += _step) {\n",
       lid);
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
  emit(cg, "enlng_gc_tick(&_gctick%d);\n", igc);
  emit_indent(cg);
  emit(cg, "if (enlng_sig_pending_mask != 0) enlng_sig_dispatch_pending();\n");
  cg->indent_level--;
  emit_indent(cg);
  emit(cg, "}\n");
  cg->indent_level--;
  emit_indent(cg);
  emit(cg, "}\n");

  cg->indent_level--;
  emit_indent(cg);
  emit(cg, "}\n");
  return true;
}

static bool cg_try_emit_fast_while(CodeGen *cg, ASTNode *n, int ogc, int igc) {
  if (!cg || !n || cg_in_defer_body || cg_fn_has_defer || !g_unbox_tbl)
    return false;
  LoopBodyInfo info;
  memset(&info, 0, sizeof(info));
  UnboxScope locals;
  locals.count = 0;
  if (!cg_check_loop_bool(cg, n->as.repeat_loop.condition, "__while_none",
                          &locals, g_unbox_tbl, &info))
    return false;
  if (!cg_check_loop_stmts(cg, n->as.repeat_loop.body, n->as.repeat_loop.body_count,
                           "__while_none", &locals, g_unbox_tbl, &info))
    return false;
  if (info.n_ext == 0)
    return false;

  int lid = cg->temp_var_id++;
  char bail_stmt[64];
  snprintf(bail_stmt, sizeof(bail_stmt), "goto _wbail%d", lid);

  emit_indent(cg);
  emit(cg, "{\n");
  cg->indent_level++;
  emit_indent(cg);
  emit(cg, "int _gcs_outer%d = _gc_frame.count;\n", ogc);
  emit_indent(cg);
  emit(cg, "bool _wfast%d = (", lid);
  for (int k = 0; k < info.n_ext; k++)
    emit(cg, "%s.type == ENLNG_VAL_INT%s", cn(info.ext_vars[k]),
         k < info.n_ext - 1 ? " && " : "");
  emit(cg, ");\n");
  emit_indent(cg);
  emit(cg, "bool _wbailed%d = false;\n", lid);
  emit_indent(cg);
  emit(cg, "if (_wfast%d) {\n", lid);
  cg->indent_level++;
  UnboxScope emit_sc;
  emit_sc.count = 0;
  for (int k = 0; k < info.n_ext; k++) {
    unbox_scope_add(&emit_sc, info.ext_vars[k]);
    emit_indent(cg);
    emit(cg, "int64_t _u_%s = %s.as.i;\n", info.ext_vars[k], cn(info.ext_vars[k]));
    if (info.can_bail && info.ext_written[k]) {
      emit_indent(cg);
      emit(cg, "int64_t _snap_%s_%d = _u_%s;\n", info.ext_vars[k], lid, info.ext_vars[k]);
    }
  }
  emit_indent(cg);
  emit(cg, "while (");
  emit_unboxed_bool(cg, n->as.repeat_loop.condition, g_unbox_tbl, bail_stmt);
  emit(cg, ") {\n");
  cg->indent_level++;
  if (info.can_bail) {
    for (int k = 0; k < info.n_ext; k++) {
      if (info.ext_written[k]) {
        emit_indent(cg);
        emit(cg, "_snap_%s_%d = _u_%s;\n", info.ext_vars[k], lid, info.ext_vars[k]);
      }
    }
  }
  emit_unboxed_block(cg, n->as.repeat_loop.body, n->as.repeat_loop.body_count,
                     &emit_sc, g_unbox_tbl, bail_stmt, lid, false);
  if (info.has_skip) {
    emit_indent(cg);
    emit(cg, "_fast_cont%d: ;\n", lid);
  }
  emit_indent(cg);
  emit(cg, "enlng_gc_safepoint();\n");
  cg->indent_level--;
  emit_indent(cg);
  emit(cg, "}\n");
  if (info.can_bail) {
    emit_indent(cg);
    emit(cg, "goto _wdone%d;\n", lid);
    emit_indent(cg);
    emit(cg, "_wbail%d:\n", lid);
    for (int k = 0; k < info.n_ext; k++)
      if (info.ext_written[k]) {
        emit_indent(cg);
        emit(cg, "_u_%s = _snap_%s_%d;\n", info.ext_vars[k], info.ext_vars[k], lid);
      }
    emit_indent(cg);
    emit(cg, "_wbailed%d = true;\n", lid);
    emit_indent(cg);
    emit(cg, "_wdone%d: ;\n", lid);
  }
  for (int k = 0; k < info.n_ext; k++) {
    if (info.ext_written[k]) {
      emit_indent(cg);
      emit(cg, "%s = enlng_make_int(_u_%s);\n", cn(info.ext_vars[k]), info.ext_vars[k]);
    }
  }
  cg->indent_level--;
  emit_indent(cg);
  emit(cg, "}\n");
  emit_indent(cg);
  emit(cg, "if (!_wfast%d || _wbailed%d) {\n", lid, lid);
  cg->indent_level++;
  emit_indent(cg);
  emit(cg, "while (enlng_is_truthy(");
  generate_expression(cg, n->as.repeat_loop.condition);
  emit(cg, ")) {\n");
  cg->indent_level++;
  emit_indent(cg);
  emit(cg, "int _gcs_iter%d = _gc_frame.count;\n", igc);
  for (int i = 0; i < n->as.repeat_loop.body_count; i++)
    generate_statement(cg, n->as.repeat_loop.body[i]);
  emit_indent(cg);
  emit(cg, "_gc_frame.count = _gcs_iter%d;\n", igc);
  emit_indent(cg);
  emit(cg, "enlng_gc_collect_native();\n");
  emit_indent(cg);
  emit(cg, "if (enlng_sig_pending_mask != 0) enlng_sig_dispatch_pending();\n");
  cg->indent_level--;
  emit_indent(cg);
  emit(cg, "}\n");
  cg->indent_level--;
  emit_indent(cg);
  emit(cg, "}\n");
  cg->indent_level--;
  emit_indent(cg);
  emit(cg, "}\n");
  return true;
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

  emit(cg,
       "static inline bool enlng_u_add(int64_t a, int64_t b, int64_t *out) {\n"
       "#if defined(__GNUC__) || defined(__clang__)\n"
       "    return !__builtin_add_overflow(a, b, out);\n"
       "#else\n"
       "    if ((b > 0 && a > INT64_MAX - b) || (b < 0 && a < INT64_MIN - b)) return false;\n"
       "    *out = a + b;\n"
       "    return true;\n"
       "#endif\n"
       "}\n");
  emit(cg,
       "static inline bool enlng_u_sub(int64_t a, int64_t b, int64_t *out) {\n"
       "#if defined(__GNUC__) || defined(__clang__)\n"
       "    return !__builtin_sub_overflow(a, b, out);\n"
       "#else\n"
       "    if ((b < 0 && a > INT64_MAX + b) || (b > 0 && a < INT64_MIN + b)) return false;\n"
       "    *out = a - b;\n"
       "    return true;\n"
       "#endif\n"
       "}\n");
  emit(cg,
       "static inline bool enlng_u_mul(int64_t a, int64_t b, int64_t *out) {\n"
       "#if defined(__GNUC__) || defined(__clang__)\n"
       "    return !__builtin_mul_overflow(a, b, out);\n"
       "#else\n"
       "    if (a == 0 || b == 0) { *out = 0; return true; }\n"
       "    if ((a == -1 && b == INT64_MIN) || (b == -1 && a == INT64_MIN)) return false;\n"
       "    if (a > 0) { if (b > 0 ? a > INT64_MAX / b : b < INT64_MIN / a) return false; }\n"
       "    else { if (b > 0 ? a < INT64_MIN / b : b < INT64_MAX / a) return false; }\n"
       "    *out = a * b;\n"
       "    return true;\n"
       "#endif\n"
       "}\n");
  emit(cg,
       "static inline bool enlng_u_neg(int64_t a, int64_t *out) {\n"
       "    if (a == INT64_MIN) return false;\n"
       "    *out = -a;\n"
       "    return true;\n"
       "}\n"
       "static inline bool enlng_u_mod(int64_t a, int64_t b, int64_t *out) {\n"
       "    if (b == 0 || (a == INT64_MIN && b == -1)) return false;\n"
       "    *out = a %% b;\n"
       "    return true;\n"
       "}\n\n");

  cg_str_lits_clear();
  cg_collect_str_lits_node(program);

  g_unbox_tbl = cg_analyze_unbox(program);

  for (int i = 0; i < cg_n_str_lits; i++) {
    uint8_t fl = (uint8_t)(2 | 4 | (cg_str_lits[i].ascii ? 1 : 0));
    emit(cg, "static struct { EnlngStrHdr hdr; char buf[%lu]; } _enlng_lit_%d = "
             "{{{NULL, ENLNG_GC_MAGIC, ENLNG_OBJ_STRING, 0}, %luu, %luu, 0x%xu, 1, %u}, ",
         (unsigned long)(cg_str_lits[i].len + 1), i,
         (unsigned long)cg_str_lits[i].len, (unsigned long)cg_str_lits[i].len,
         cg_str_lits[i].hash, (unsigned)fl);
    emit_escaped_string(cg, cg_str_lits[i].text);
    emit(cg, "};\n");
  }
  if (cg_n_str_lits > 0)
    emit(cg, "\n");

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
  for (int i = 0; i < g_unbox_tbl->count; i++) {
    if (!g_unbox_tbl->eligible[i])
      continue;
    ASTNode *fn = g_unbox_tbl->fns[i];
    emit(cg, "static bool __unboxed_%s(", fn->as.func_def.name);
    for (int p = 0; p < fn->as.func_def.param_count; p++) {
      emit(cg, "int64_t _u_%s, ", fn->as.func_def.params[p]);
    }
    emit(cg, "int64_t *_u_out);\n");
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

  /* Emit unboxed int64_t function fast-paths */
  for (int i = 0; i < g_unbox_tbl->count; i++) {
    if (g_unbox_tbl->eligible[i])
      emit_unboxed_fn(cg, g_unbox_tbl->fns[i], g_unbox_tbl);
  }

  /* Emit function definitions */
  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *stmt = program->as.program.statements[i];
    if (stmt && stmt->type == AST_FUNCTION) {
      if (stmt->as.func_def.is_ffi) {
        emit_ffi_function(cg, stmt);
        continue;
      }
      int nslots = count_fn_gc_slots(program, stmt);
      cg_ndefer = 0;
      cg_collect_defers_block(stmt->as.func_def.body, stmt->as.func_def.body_count);
      cg_fn_has_defer = (cg_ndefer > 0);
      const char *trace_name = stmt->as.func_def.shown ? stmt->as.func_def.shown
                                                       : stmt->as.func_def.name;
      int uidx = unbox_find_fn(g_unbox_tbl, stmt->as.func_def.name);
      bool unbox_ok = uidx >= 0 && g_unbox_tbl->eligible[uidx] &&
                      g_unbox_tbl->fns[uidx] == stmt;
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
      if (unbox_ok) {
        emit(cg, "    if (");
        if (stmt->as.func_def.param_count == 0) {
          emit(cg, "1");
        } else {
          for (int p = 0; p < stmt->as.func_def.param_count; p++) {
            emit(cg, "%s.type == ENLNG_VAL_INT%s",
                 cn(stmt->as.func_def.params[p]),
                 p < stmt->as.func_def.param_count - 1 ? " && " : "");
          }
        }
        emit(cg, ") {\n");
        emit(cg, "        int64_t _ur = 0;\n");
        emit(cg, "        if (__unboxed_%s(", stmt->as.func_def.name);
        for (int p = 0; p < stmt->as.func_def.param_count; p++) {
          emit(cg, "%s.as.i, ", cn(stmt->as.func_def.params[p]));
        }
        emit(cg, "&_ur)) return enlng_make_int(_ur);\n");
        emit(cg, "    }\n");
      }
      emit(cg, "    EnlngVal *_gc_slots[%d];\n", nslots ? nslots : 1);
      emit(cg, "    EnlngRootFrame _gc_frame = { enlng_native_roots, _gc_slots, 0 };\n");
      emit(cg, "    enlng_native_roots = &_gc_frame;\n");
      emit(cg, "    volatile int _fn_trace_base = enlng_trace_depth();\n");
      emit(cg, "    enlng_trace_push(");
      emit_escaped_string(cg, trace_name);
      emit(cg, ", %d);\n", stmt->line);
      scope_clear(cg);
      fn_global_count = 0;
      for (int p = 0; p < stmt->as.func_def.param_count; p++) {
        scope_add(cg, stmt->as.func_def.params[p]);
        emit(cg, "    _gc_slots[_gc_frame.count++] = &%s;\n",
             cn(stmt->as.func_def.params[p]));
      }
      if (cg_fn_has_defer) {
        cg_collect_globals_block(stmt->as.func_def.body, stmt->as.func_def.body_count);
        cg_hoist_locals(cg, stmt->as.func_def.body, stmt->as.func_def.body_count, false);
        fn_global_count = 0;
        emit_defer_prologue(cg);
      }

      cg_in_main = false;
      cg->indent_level = 1;
      for (int b = 0; b < stmt->as.func_def.body_count; b++) {
        /* Implicit return check: if last statement is an expression */
        ASTNode *bstmt = stmt->as.func_def.body[b];
        if (b == stmt->as.func_def.body_count - 1 &&
            bstmt->type == AST_EXPR_STMT) {
          emit_indent(cg);
          emit(cg, "enlng_trace_set_line(%d);\n", bstmt->line);
          emit_indent(cg);
          if (cg_fn_has_defer) {
            emit(cg, "{ _defer_ret = ");
            generate_expression(cg, bstmt->as.expr_stmt.expr);
            emit(cg, "; enlng_try_stack.eg_depth = _fn_try_base; "
                     "goto _fn_defer_drain; }\n");
          } else {
            emit(cg, "{ EnlngVal _ret = ");
            generate_expression(cg, bstmt->as.expr_stmt.expr);
            emit(cg, "; enlng_trace_restore(_fn_trace_base); enlng_native_roots = _gc_frame.prev; return _ret; }\n");
          }
        } else {
          generate_statement(cg, bstmt);
        }
      }

      if (cg_fn_has_defer) {
        emit_defer_epilogue(cg, false);
      } else {
        emit_indent(cg);
        emit(cg, "enlng_trace_restore(_fn_trace_base);\n");
        emit_indent(cg);
        emit(cg, "enlng_native_roots = _gc_frame.prev;\n");
        emit_indent(cg);
        emit(cg, "return enlng_make_null();\n");
      }
      cg_fn_has_defer = false;
      cg_ndefer = 0;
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
    int va = (stmt->as.func_def.vararg_idx >= 0 && stmt->as.func_def.vararg_idx < own)
                 ? stmt->as.func_def.vararg_idx
                 : -1;
    int kwa = (stmt->as.func_def.kwarg_idx >= 0 && stmt->as.func_def.kwarg_idx < own)
                  ? stmt->as.func_def.kwarg_idx
                  : -1;
    int fixed = (va >= 0 && va < own) ? va : ((kwa >= 0 && kwa < own) ? kwa : own);
    int lo = stmt->as.func_def.has_defaults ? stmt->as.func_def.min_count : fixed;
    if (lo > fixed) lo = fixed;
    const char *shown = stmt->as.func_def.shown ? stmt->as.func_def.shown
                                                : stmt->as.func_def.name;
    emit(cg, "    if (strcmp(f.as.fn->name, \"%s\") == 0) {\n", stmt->as.func_def.name);
    if (va >= 0 || kwa >= 0) {
      if (va >= 0) {
        emit(cg, "        if (argc < %d) enlng_wrong_arity_range(\"%s\", %d, %d, argc);\n",
             lo, shown, lo, 999);
      } else {
        emit(cg, "        if (argc < %d || argc > %d) enlng_wrong_arity_range(\"%s\", %d, %d, argc);\n",
             lo, fixed, shown, lo, fixed);
      }
      emit(cg, "        EnlngVal _va_v = enlng_make_null(), _ka_v = enlng_make_null();\n");
      emit(cg, "        EnlngVal *_vslots[2] = { &_va_v, &_ka_v };\n");
      emit(cg, "        EnlngRootFrame _vrf = { enlng_native_roots, _vslots, 2 };\n");
      emit(cg, "        enlng_native_roots = &_vrf;\n");
      if (va >= 0) {
        emit(cg, "        EnlngList *_vl = enlng_list_create();\n");
        emit(cg, "        _va_v = enlng_make_list(_vl);\n");
        emit(cg, "        for (int _vi = %d; _vi < argc; _vi++) enlng_list_push(_vl, a[_vi]);\n", va);
      }
      if (kwa >= 0) {
        emit(cg, "        _ka_v = enlng_make_map(enlng_map_create());\n");
      }
      emit(cg, "        EnlngVal _vres = enlng_user_%s(", stmt->as.func_def.name);
      for (int p = 0; p < pc; p++) {
        if (p == va)
          emit(cg, "_va_v");
        else if (p == kwa)
          emit(cg, "_ka_v");
        else if (p < lo)
          emit(cg, "a[%d]", p);
        else if (p < own)
          emit(cg, "(argc > %d ? a[%d] : enlng_make_null())", p, p);
        else
          emit(cg, "f.as.fn->caps[%d]", p - own);
        emit(cg, "%s", p < pc - 1 ? ", " : "");
      }
      emit(cg, ");\n        enlng_native_roots = _vrf.prev;\n        return _vres;\n    }\n");
    } else {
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
  }
  emit(cg, "    (void)a;\n");
  emit(cg, "    return enlng_make_null();\n");
  emit(cg, "}\n\n");

  emit(cg, "static EnlngVal enlng_hook_call(EnlngVal f, int argc, EnlngVal *a) {\n");
  emit(cg, "    EnlngRootFrame *_saved_roots = enlng_native_roots;\n");
  emit(cg, "    int _saved_trace = enlng_trace_depth();\n");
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
  emit(cg, "        enlng_trace_restore(_saved_trace);\n");
  emit(cg, "        enlng_throw(enlng_try_stack.eg_msg);\n");
  emit(cg, "    }\n");
  emit(cg, "    return enlng_call_value(f, \"function\", argc, a);\n");
  emit(cg, "}\n\n");

  /* Emit main() */
  int main_slots = count_main_gc_slots(program);
  cg_ndefer = 0;
  cg_collect_defers_block(program->as.program.statements, program->as.program.count);
  cg_fn_has_defer = (cg_ndefer > 0);
  emit(cg, "int main(int argc, char* argv[]) {\n");
  emit(cg, "    enlng_console_utf8();\n");
  emit(cg, "    enlng_call_hook = enlng_hook_call;\n");
  emit(cg, "    enlng_set_args(argc - 1, argv + 1);\n");
  if (g_count > 0) {
    emit(cg, "    enlng_native_globals = _enlng_g_roots;\n");
    emit(cg, "    enlng_native_global_count = %d;\n", g_count);
  }
  emit(cg, "    enlng_native_thread_enter();\n");
  emit(cg, "    EnlngVal *_gc_slots[%d];\n", main_slots ? main_slots : 1);
  emit(cg, "    EnlngRootFrame _gc_frame = { enlng_native_roots, _gc_slots, 0 };\n");
  emit(cg, "    enlng_native_roots = &_gc_frame;\n");
  emit(cg, "    volatile int _fn_trace_base = enlng_trace_depth();\n");
  emit(cg, "    enlng_trace_push(\"<main>\", 1);\n");
  cg_in_main = true;
  cg->indent_level = 1;
  scope_clear(cg);
  fn_global_count = 0;
  if (cg_fn_has_defer) {
    for (int i = 0; i < program->as.program.count; i++) {
      ASTNode *stmt = program->as.program.statements[i];
      if (stmt && stmt->type == AST_DECLARATION)
        scope_add(cg, stmt->as.decl.name);
    }
    cg_hoist_locals(cg, program->as.program.statements, program->as.program.count, true);
    emit_defer_prologue(cg);
  }

  for (int i = 0; i < program->as.program.count; i++) {
    ASTNode *stmt = program->as.program.statements[i];
    if (stmt && stmt->type == AST_DECLARATION) {
      /* a top-level name is the file-level variable, not a local of main */
      scope_add(cg, stmt->as.decl.name);
      emit_indent(cg);
      emit(cg, "enlng_trace_set_line(%d);\n", stmt->line);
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

  if (cg_fn_has_defer) {
    emit_defer_epilogue(cg, true);
  } else {
    emit_indent(cg);
    emit(cg, "enlng_trace_restore(_fn_trace_base);\n");
    emit_indent(cg);
    emit(cg, "enlng_native_roots = _gc_frame.prev;\n");
    emit_indent(cg);
    emit(cg, "enlng_native_thread_leave();\n");
    emit_indent(cg);
    emit(cg, "return 0;\n");
  }
  cg_fn_has_defer = false;
  cg_ndefer = 0;
  emit(cg, "}\n");

  unbox_table_free(g_unbox_tbl);
  g_unbox_tbl = NULL;
  return cg->buffer;
}
