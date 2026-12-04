/*
 * =====================================================================
 *   ENLANG SOVEREIGN PROGRAMMING LANGUAGE (Pure C99 Native)
 *   src/enlng_vm.c - Register Bytecode VM for `enlng run`
 * =====================================================================
 *
 * Compiles the parsed AST directly in memory to flat 8-byte register
 * bytecode with static lexical variable slots, contiguous register call
 * stack, inline int64_t overflow-checked fast paths, computed-goto
 * dispatch (with C99 switch fallback), and full --native parity.
 */

#include <stdarg.h>

#ifndef INTERP_MAX_DEPTH
#ifdef __EMSCRIPTEN__
#define INTERP_MAX_DEPTH 800
#else
#define INTERP_MAX_DEPTH 20000
#endif
#endif

#define ENLNG_VAL_UNINIT ((EnlngValType)-1)
#define VM_INIT_STACK 65536
#define VM_THREAD_INIT_STACK 4096
#define VM_TEMP_BIT 0x8000u

static inline EnlngVal vm_uninit(void) {
  EnlngVal v;
  v.type = ENLNG_VAL_UNINIT;
  v.as.i = 0;
  return v;
}

/* --- Built-in Fast Dispatch Table (zero strcmp at runtime) --- */
#define VM_BI_ENUM(nm, n) BI_##nm,
typedef enum {
  ENLNG_BUILTINS(VM_BI_ENUM)
  BI_COUNT
} VMBuiltinId;

#define VM_BI_NAME(nm, n) #nm,
static const char *const vm_bi_names[BI_COUNT] = {
  ENLNG_BUILTINS(VM_BI_NAME)
};

#define VM_BI_ARITY(nm, n) n,
static const int vm_bi_arity[BI_COUNT] = {
  ENLNG_BUILTINS(VM_BI_ARITY)
};

static int vm_find_builtin(const char *name) {
  if (!name)
    return -1;
  for (int i = 0; i < BI_COUNT; i++) {
    if (vm_bi_names[i][0] == name[0] && strcmp(vm_bi_names[i], name) == 0)
      return i;
  }
  return -1;
}

#define VM_BI_ARGS0
#define VM_BI_ARGS1 a[0]
#define VM_BI_ARGS2 a[0], a[1]
#define VM_BI_ARGS3 a[0], a[1], a[2]
#define VM_BI_ARGS4 a[0], a[1], a[2], a[3]
#define VM_BI_ARGS5 a[0], a[1], a[2], a[3], a[4]
#define VM_BI_ARGS6 a[0], a[1], a[2], a[3], a[4], a[5]
#define VM_BI_CASE(nm, n) case BI_##nm: return enlng_builtin_##nm(VM_BI_ARGS##n);

static inline EnlngVal vm_call_builtin_id(int id, EnlngVal *a) {
  (void)a;
  switch (id) {
    ENLNG_BUILTINS(VM_BI_CASE)
  default:
    return enlng_make_null();
  }
}

/* --- Bytecode Opcodes --- */
typedef enum {
  OP_NOP = 0,
  OP_HALT,

  /* Moves & Constants */
  OP_MOV,            /* a = dst, b = src */
  OP_LOAD_CONST,     /* a = dst, imm = const_idx */
  OP_LOAD_INT,       /* a = dst, imm = int32 */
  OP_LOAD_NULL,      /* a = dst */
  OP_LOAD_TRUE,      /* a = dst */
  OP_LOAD_FALSE,     /* a = dst */
  OP_LOAD_FUNC,      /* a = dst, imm = fn_id */
  OP_LOAD_BUILTIN,   /* a = dst, imm = bi_id */
  OP_CLOSURE,        /* a = dst, b = lambda_desc_id, c = cap_base */
  OP_CLEAR_SLOTS,    /* a = base_slot, imm = count */

  /* Globals & Variables */
  OP_GET_GLOBAL,        /* a = dst, imm = var_desc_id */
  OP_GET_GLOBAL_RAW,    /* a = dst, imm = gid */
  OP_GET_LOCAL_OR_GL,   /* a = dst, imm = maybe_gl_id */
  OP_SET_GLOBAL,        /* a = gid, b = src */
  OP_SET_GLOBAL_DECL,   /* a = gid, b = src, c = name_const_idx */
  OP_SET_MAYBE_GLOBAL,  /* a = src, imm = maybe_gl_id */
  OP_ENABLE_GLOBAL,     /* a = cond_bit */
  OP_FREEZE,            /* a = dst, b = src */

  /* Arithmetic & Logic */
  OP_ADD,       /* a = b + c */
  OP_SUB,       /* a = b - c */
  OP_MUL,       /* a = b * c */
  OP_DIV,       /* a = b / c */
  OP_MOD,       /* a = b % c */
  OP_ADD_SMALL, /* a = b + (int64_t)c */
  OP_SUB_SMALL, /* a = b - (int64_t)c */
  OP_INC_REG,   /* reg[a] += reg[b] */
  OP_DEC_REG,   /* reg[a] -= reg[b] */
  OP_INC_ONE,   /* reg[a] += 1 */
  OP_INC_GLOBAL,/* imm = global_mut_id */
  OP_DEC_GLOBAL,/* imm = global_mut_id */
  OP_NEG,       /* a = -b */
  OP_NOT,       /* a = !truthy(b) */
  OP_TO_BOOL,   /* a = truthy(b) */
  OP_TO_INT,    /* a = enlng_val_to_int(b) as INT */

  /* Comparisons */
  OP_EQ,        /* a = (b == c) */
  OP_NEQ,       /* a = (b != c) */
  OP_LT,        /* a = (b < c) */
  OP_LTE,       /* a = (b <= c) */
  OP_GT,        /* a = (b > c) */
  OP_GTE,       /* a = (b >= c) */
  OP_LT_SMALL,  /* a = (b < (int64_t)c) */
  OP_LTE_SMALL, /* a = (b <= (int64_t)c) */
  OP_GT_SMALL,  /* a = (b > (int64_t)c) */
  OP_GTE_SMALL, /* a = (b >= (int64_t)c) */
  OP_EQ_SMALL,  /* a = (b == (int64_t)c) */
  OP_NEQ_SMALL, /* a = (b != (int64_t)c) */

  /* Control Flow */
  OP_JMP,          /* ip += imm */
  OP_JMP_IF_FALSE, /* if (!truthy(a)) ip += imm */
  OP_JMP_IF_TRUE,  /* if (truthy(a)) ip += imm */
  OP_GC_CHECK,     /* if (enlng_gc_due()) vm_gc(vm) */

  /* Fast Range Loops & Sorted Repeat */
  OP_FOR_RANGE_INIT, /* a = r_base (idx, end, step, var), imm = skip_off */
  OP_FOR_RANGE_STEP, /* a = r_base (idx, end, step, var), imm = back_off */
  OP_SORTED_PUSH,
  OP_SORTED_LOOP_TOP, /* imm = exit_off */
  OP_SORTED_POP,

  /* Calls & Returns */
  OP_CALL_DIRECT,     /* a = dst, b = fn_id, c = arg_base */
  OP_CALL_BUILTIN,    /* a = dst, b = bi_id, c = arg_base */
  OP_CALL_VAL,        /* a = dst, imm = call_desc_id */
  OP_CALL_GLOBAL_BI,  /* a = dst, imm = call_desc_id */
  OP_RETURN,          /* return reg[a] */
  OP_RETURN_NULL,     /* return null */
  OP_DEFER_PUSH,      /* imm = handler_ip */
  OP_DEFER_END,       /* finish current defer handler */

  /* Containers, Strings & Statements */
  OP_LIST_MAKE,    /* a = dst, b = elem_base, c = count */
  OP_LIST_EMPTY,   /* a = dst */
  OP_LIST_PUSH,    /* enlng_list_push(a.as.l, b) */
  OP_LIST_SWAP,    /* enlng_list_swap(a, b, c) */
  OP_LIST_SORT,    /* a = list_reg, b = descending */
  OP_LIST_GET_RAW, /* a = enlng_list_get(b, c.as.i) */
  OP_MAP_EMPTY,    /* a = dst */
  OP_MAP_SET_KEY,  /* enlng_map_set(a, consts[b].as.s, c) */
  OP_MAP_GET_STR,  /* a = enlng_map_get(b, consts[c].as.s) */
  OP_INDEX_GET,    /* a = container_get(b, c) */
  OP_INDEX_SET,    /* container_set(a, b, c) */
  OP_EACH_INIT,    /* a = enlng_each_source(b) */
  OP_EACH_NEXT,    /* a = cond (a+1 = item), b = coll, c = idx */

  OP_COUNT_OF,     /* a = count_of(b) */
  OP_COUNT_IN,     /* a = count_in(b, c) */
  OP_SPLIT,        /* a = split(b, c) */
  OP_JOIN,         /* a = join(b, c) */
  OP_FIND,         /* a = find(b, c) */
  OP_REPLACE,      /* a = replace(reg[b], reg[b+1], reg[b+2]) */
  OP_TRIM,         /* a = trim(b) */
  OP_TO_UPPER,     /* a = upper(b) */
  OP_TO_LOWER,     /* a = lower(b) */
  OP_SUM,          /* a = sum(b) */
  OP_AVG,          /* a = avg(b) */
  OP_MAX,          /* a = max(b) */
  OP_MIN,          /* a = min(b) */
  OP_REVERSE_VAL,  /* a = val_reverse(b) */
  OP_ARRANGE_VAL,  /* a = val_arrange(a, b) */

  OP_SWAP_PAIR,    /* imm = pair_desc_id */
  OP_PRINT,        /* print(reg[a]), b = add_space */
  OP_PRINT_NL,     /* putchar('\n') */
  OP_ASK,          /* a = enlng_ask(consts[imm].as.s) */

  /* Try / Fail / Errors */
  OP_TRY_PUSH,     /* imm = try_desc_id */
  OP_TRY_POP,      /* imm = count */
  OP_FAIL,         /* fail with val_to_str(reg[a]) */
  OP_FAIL_MSG,     /* fail with consts[imm].as.s */
  OP_FAIL_UNDEF,   /* fail undef var consts[imm].as.s */
  OP_FAIL_NOFUNC,  /* fail undef func consts[imm].as.s */
  OP_FAIL_ARITY,   /* imm = arity_desc_id */

  OP_COUNT
} VMOp;

/* Fixed 8-byte instruction */
typedef struct {
  uint8_t op;
  uint8_t flags;
  uint16_t a;
  union {
    struct {
      uint16_t b;
      uint16_t c;
    } r;
    int32_t imm;
  } u;
} VMInsn;

typedef struct {
  const char *name;
  const char *shown;
  int param_count;
  int hidden_count;
  int own_count;
  int min_count;
  bool has_defaults;
  int vararg_idx;
  int kwarg_idx;
  int nvar_slots;
  int nregs;
  VMInsn *code;
  int *lines;
  int code_len;
  int code_cap;
  int line;
  bool is_ffi;
  const char *ffi_lib;
  const char *ffi_sym;
  const uint8_t *ffi_arg_types;
  uint8_t ffi_ret_type;
} VMFunc;

typedef struct {
  int fn_id;
  const char *name;
  const char *shown;
  int ncap;
} VMLambdaDesc;

typedef struct {
  int gid;
  int fn_id;
  int bi_id;
  bool is_pi;
  const char *name;
} VMVarDesc;

typedef struct {
  int fn_reg;
  int gid;
  int arg_base;
  int argc;
  int bi_id;
  const char *name;
} VMCallDesc;

typedef struct {
  int slot;
  int gid;
  int cond_bit;
  const char *name;
} VMMaybeGlobal;

typedef struct {
  int gid;
  int val_reg;
  const char *name;
} VMGlobalMutDesc;

typedef struct {
  int slot_i;
  int slot_left;
  int slot_list;
} VMPairDesc;

typedef struct {
  const char *name;
  int lo;
  int hi;
  int got;
  bool exact;
} VMArityDesc;

typedef struct {
  int handler_ip;
  int err_reg;
  int clear_from;
  int clear_count;
  int sorted_sp;
  int nrestore;
  int restore_gids[16];
  int restore_regs[16];
} VMTryDesc;

typedef struct {
  int fn_id;
  int base;
  int ret_reg;
  int ip;
  bool *sorted_ptr;
  int ncap;
  bool sorted_flags[16];
  int sorted_sp;
  uint32_t global_mask;
  int defer_base;
  uint8_t defer_mode;
  EnlngVal defer_ret;
} VMFrame;

typedef struct {
  int fp;
  int sp;
  int handler_ip;
  int err_reg;
  int clear_from;
  int clear_count;
  int sorted_sp;
  int try_desc_id;
  int defer_sp;
  int trace_depth;
} VMTryEntry;

typedef struct {
  int fp;
  int handler_ip;
} VMDeferEntry;

typedef struct {
  VMTryEntry te;
  char msg[512];
  int active_fp;
} VMUnwindEntry;

typedef struct VM {
  ASTNode *prog;
  const char *file;
  const char *source;

  VMFunc *funcs;
  int nfuncs;
  int capfuncs;

  int *func_ht_idx;
  int func_ht_cap;

  EnlngVal *consts;
  int nconsts;
  int capconsts;

  VMLambdaDesc *lambdas;
  int nlambdas;
  int caplambdas;

  VMVarDesc *var_descs;
  int nvar_descs;
  int capvar_descs;

  VMCallDesc *call_descs;
  int ncall_descs;
  int capcall_descs;

  VMMaybeGlobal *maybe_gls;
  int nmaybe_gls;
  int capmaybe_gls;

  VMGlobalMutDesc *gl_muts;
  int ngl_muts;
  int capgl_muts;

  VMPairDesc *pair_descs;
  int npair_descs;
  int cappair_descs;

  VMArityDesc *arity_descs;
  int narity_descs;
  int caparity_descs;

  VMTryDesc *try_descs;
  int ntry_descs;
  int captry_descs;

  EnlngVal *globals;
  const char **global_names;
  int nglobals;
  int capglobals;
  bool owns_globals;
  bool *global_read_by_func;

  EnlngVal *stack;
  int sp;
  int stack_cap;

  VMFrame frames[INTERP_MAX_DEPTH];
  int fp;

  VMTryEntry try_stack[ENLNG_MAX_TRY];
  int try_sp;
  int try_base;

  VMDeferEntry *defer_stack;
  int defer_sp;
  int defer_cap;
  VMUnwindEntry unwind_stack[ENLNG_MAX_TRY];
  int unwind_sp;

  volatile int cur_line;
  bool failed;
  char err[512];
  int err_line;
  EnlngVal ret;
  EnlngVal tmp;
} VM;

/* --- STW Safepoint Thread Registry & Garbage Collector --- */
static void vm_gc_mark_val(EnlngVal v) {
  if (v.type == ENLNG_VAL_UNINIT)
    return;
  enlng_gc_mark_val(v);
}

static void vm_gc_mark_one(VM *vm) {
  for (int i = 0; i < vm->sp; i++)
    vm_gc_mark_val(vm->stack[i]);
  for (int i = 0; i <= vm->fp; i++) {
    if (vm->frames[i].defer_mode != 0)
      vm_gc_mark_val(vm->frames[i].defer_ret);
  }
  if (vm->owns_globals) {
    for (int i = 0; i < vm->nglobals; i++)
      vm_gc_mark_val(vm->globals[i]);
    for (int i = 0; i < vm->nconsts; i++)
      vm_gc_mark_val(vm->consts[i]);
  }
  vm_gc_mark_val(vm->ret);
  vm_gc_mark_val(vm->tmp);
}

static void vm_mark_thread_roots(void *ctx) {
  VM *vm = (VM *)ctx;
  if (vm)
    vm_gc_mark_one(vm);
}

static void vm_gc(VM *vm) {
  (void)vm;
  enlng_gc_collect_stw();
}

/* --- Error Reporting (byte-for-byte identical to interp_report) --- */
static void vm_report(VM *vm) {
  const char *banner = enlng_try_stack.eg_type[0] ? enlng_try_stack.eg_type : "RuntimeError";
  fflush(stdout);
  fprintf(stderr, "\n-- Enlang %s --------------------------------------------------\n", banner);
  fprintf(stderr, "Location: %s:%d\n\n", vm->file, vm->err_line > 0 ? vm->err_line : 1);
  if (vm->source && vm->err_line > 0) {
    const char *p = vm->source;
    int line = 1;
    while (*p && line < vm->err_line) {
      if (*p == '\n')
        line++;
      p++;
    }
    const char *e = p;
    while (*e && *e != '\n' && *e != '\r')
      e++;
    fprintf(stderr, "  %3d | %.*s\n\n", vm->err_line, (int)(e - p), p);
  }
  fprintf(stderr, "What: %s\n", vm->err);
  if (enlng_last_trace[0] != '\0')
    fprintf(stderr, "Trace:\n%s", enlng_last_trace);
  fprintf(stderr, "------------------------------------------------------------------------\n\n");
}

static void vm_set_err(VM *vm, int line, const char *fmt, ...) {
  if (vm->failed)
    return;
  vm->failed = true;
  vm->err_line = line;
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(vm->err, sizeof(vm->err), fmt, ap);
  va_end(ap);
}

/* --- VM Table Helpers --- */
static int vm_add_const(VM *vm, EnlngVal v) {
  if (v.type == ENLNG_VAL_STRING && v.as.s) {
    for (int i = 0; i < vm->nconsts; i++) {
      if (vm->consts[i].type == ENLNG_VAL_STRING && vm->consts[i].as.s &&
          strcmp(vm->consts[i].as.s, v.as.s) == 0)
        return i;
    }
  } else if (v.type == ENLNG_VAL_INT) {
    for (int i = 0; i < vm->nconsts; i++) {
      if (vm->consts[i].type == ENLNG_VAL_INT && vm->consts[i].as.i == v.as.i)
        return i;
    }
  } else if (v.type == ENLNG_VAL_FLOAT) {
    for (int i = 0; i < vm->nconsts; i++) {
      if (vm->consts[i].type == ENLNG_VAL_FLOAT &&
          memcmp(&vm->consts[i].as.f, &v.as.f, sizeof(double)) == 0)
        return i;
    }
  }
  if (vm->nconsts >= vm->capconsts) {
    vm->capconsts = vm->capconsts ? vm->capconsts * 2 : 64;
    vm->consts = (EnlngVal *)realloc(vm->consts, sizeof(EnlngVal) * (size_t)vm->capconsts);
  }
  enlng_str_mark_shared(v);
  vm->consts[vm->nconsts] = v;
  return vm->nconsts++;
}

static int vm_add_str_const(VM *vm, const char *s) {
  if (!s)
    s = "";
  for (int i = 0; i < vm->nconsts; i++) {
    if (vm->consts[i].type == ENLNG_VAL_STRING && vm->consts[i].as.s &&
        strcmp(vm->consts[i].as.s, s) == 0)
      return i;
  }
  return vm_add_const(vm, enlng_make_string(s));
}

static int vm_find_global(VM *vm, const char *name) {
  if (!name)
    return -1;
  for (int i = 0; i < vm->nglobals; i++) {
    if (vm->global_names[i][0] == name[0] && strcmp(vm->global_names[i], name) == 0)
      return i;
  }
  return -1;
}

static int vm_intern_global(VM *vm, const char *name) {
  int idx = vm_find_global(vm, name);
  if (idx >= 0)
    return idx;
  if (vm->nglobals >= vm->capglobals) {
    int nc = vm->capglobals ? vm->capglobals * 2 : 64;
    vm->globals = (EnlngVal *)realloc(vm->globals, sizeof(EnlngVal) * (size_t)nc);
    vm->global_names = (const char **)realloc((void *)vm->global_names, sizeof(const char *) * (size_t)nc);
    vm->global_read_by_func = (bool *)realloc(vm->global_read_by_func, sizeof(bool) * (size_t)nc);
    vm->capglobals = nc;
  }
  idx = vm->nglobals++;
  vm->global_names[idx] = name;
  vm->globals[idx] = vm_uninit();
  vm->global_read_by_func[idx] = false;
  return idx;
}

static int vm_find_func(VM *vm, const char *name) {
  if (!name || !vm->func_ht_idx || vm->func_ht_cap <= 0)
    return -1;
  unsigned long h = enlng_hash_str(name) & (unsigned long)(vm->func_ht_cap - 1);
  for (;;) {
    int idx = vm->func_ht_idx[h];
    if (idx < 0)
      return -1;
    const char *fn_name = vm->funcs[idx].name;
    if (fn_name && fn_name[0] == name[0] && strcmp(fn_name, name) == 0)
      return idx;
    h = (h + 1) & (unsigned long)(vm->func_ht_cap - 1);
  }
}

static void vm_build_func_ht(VM *vm) {
  int cap = 16;
  while (cap < vm->nfuncs * 2 + 4)
    cap *= 2;
  vm->func_ht_cap = cap;
  vm->func_ht_idx = (int *)malloc(sizeof(int) * (size_t)cap);
  for (int i = 0; i < cap; i++)
    vm->func_ht_idx[i] = -1;
  for (int i = 1; i < vm->nfuncs; i++) {
    const char *name = vm->funcs[i].name;
    if (!name)
      continue;
    unsigned long h = enlng_hash_str(name) & (unsigned long)(cap - 1);
    while (vm->func_ht_idx[h] >= 0)
      h = (h + 1) & (unsigned long)(cap - 1);
    vm->func_ht_idx[h] = i;
  }
}

/* --- Descriptor Adders --- */
static int vm_add_lambda(VM *vm, int fn_id, const char *name, const char *shown, int ncap) {
  if (vm->nlambdas >= vm->caplambdas) {
    vm->caplambdas = vm->caplambdas ? vm->caplambdas * 2 : 16;
    vm->lambdas = (VMLambdaDesc *)realloc(vm->lambdas, sizeof(VMLambdaDesc) * (size_t)vm->caplambdas);
  }
  int id = vm->nlambdas++;
  vm->lambdas[id].fn_id = fn_id;
  vm->lambdas[id].name = name;
  vm->lambdas[id].shown = shown;
  vm->lambdas[id].ncap = ncap;
  return id;
}

static int vm_add_var_desc(VM *vm, int gid, int fn_id, int bi_id, bool is_pi, const char *name) {
  for (int i = 0; i < vm->nvar_descs; i++) {
    VMVarDesc *d = &vm->var_descs[i];
    if (d->gid == gid && d->fn_id == fn_id && d->bi_id == bi_id && d->is_pi == is_pi &&
        strcmp(d->name, name) == 0)
      return i;
  }
  if (vm->nvar_descs >= vm->capvar_descs) {
    vm->capvar_descs = vm->capvar_descs ? vm->capvar_descs * 2 : 32;
    vm->var_descs = (VMVarDesc *)realloc(vm->var_descs, sizeof(VMVarDesc) * (size_t)vm->capvar_descs);
  }
  int id = vm->nvar_descs++;
  vm->var_descs[id].gid = gid;
  vm->var_descs[id].fn_id = fn_id;
  vm->var_descs[id].bi_id = bi_id;
  vm->var_descs[id].is_pi = is_pi;
  vm->var_descs[id].name = name;
  return id;
}

static int vm_add_call_desc(VM *vm, int fn_reg, int gid, int arg_base, int argc, int bi_id, const char *name) {
  if (vm->ncall_descs >= vm->capcall_descs) {
    vm->capcall_descs = vm->capcall_descs ? vm->capcall_descs * 2 : 32;
    vm->call_descs = (VMCallDesc *)realloc(vm->call_descs, sizeof(VMCallDesc) * (size_t)vm->capcall_descs);
  }
  int id = vm->ncall_descs++;
  vm->call_descs[id].fn_reg = fn_reg;
  vm->call_descs[id].gid = gid;
  vm->call_descs[id].arg_base = arg_base;
  vm->call_descs[id].argc = argc;
  vm->call_descs[id].bi_id = bi_id;
  vm->call_descs[id].name = name;
  return id;
}

static int vm_add_maybe_gl(VM *vm, int slot, int gid, int cond_bit, const char *name) {
  if (vm->nmaybe_gls >= vm->capmaybe_gls) {
    vm->capmaybe_gls = vm->capmaybe_gls ? vm->capmaybe_gls * 2 : 16;
    vm->maybe_gls = (VMMaybeGlobal *)realloc(vm->maybe_gls, sizeof(VMMaybeGlobal) * (size_t)vm->capmaybe_gls);
  }
  int id = vm->nmaybe_gls++;
  vm->maybe_gls[id].slot = slot;
  vm->maybe_gls[id].gid = gid;
  vm->maybe_gls[id].cond_bit = cond_bit;
  vm->maybe_gls[id].name = name;
  return id;
}

static int vm_add_gl_mut(VM *vm, int gid, int val_reg, const char *name) {
  if (vm->ngl_muts >= vm->capgl_muts) {
    vm->capgl_muts = vm->capgl_muts ? vm->capgl_muts * 2 : 16;
    vm->gl_muts = (VMGlobalMutDesc *)realloc(vm->gl_muts, sizeof(VMGlobalMutDesc) * (size_t)vm->capgl_muts);
  }
  int id = vm->ngl_muts++;
  vm->gl_muts[id].gid = gid;
  vm->gl_muts[id].val_reg = val_reg;
  vm->gl_muts[id].name = name;
  return id;
}

static int vm_add_pair_desc(VM *vm, int slot_i, int slot_left, int slot_list) {
  if (vm->npair_descs >= vm->cappair_descs) {
    vm->cappair_descs = vm->cappair_descs ? vm->cappair_descs * 2 : 8;
    vm->pair_descs = (VMPairDesc *)realloc(vm->pair_descs, sizeof(VMPairDesc) * (size_t)vm->cappair_descs);
  }
  int id = vm->npair_descs++;
  vm->pair_descs[id].slot_i = slot_i;
  vm->pair_descs[id].slot_left = slot_left;
  vm->pair_descs[id].slot_list = slot_list;
  return id;
}

static int vm_add_arity_desc(VM *vm, const char *name, int lo, int hi, int got, bool exact) {
  if (vm->narity_descs >= vm->caparity_descs) {
    vm->caparity_descs = vm->caparity_descs ? vm->caparity_descs * 2 : 16;
    vm->arity_descs = (VMArityDesc *)realloc(vm->arity_descs, sizeof(VMArityDesc) * (size_t)vm->caparity_descs);
  }
  int id = vm->narity_descs++;
  vm->arity_descs[id].name = name;
  vm->arity_descs[id].lo = lo;
  vm->arity_descs[id].hi = hi;
  vm->arity_descs[id].got = got;
  vm->arity_descs[id].exact = exact;
  return id;
}

static int vm_add_try_desc(VM *vm) {
  if (vm->ntry_descs >= vm->captry_descs) {
    vm->captry_descs = vm->captry_descs ? vm->captry_descs * 2 : 16;
    vm->try_descs = (VMTryDesc *)realloc(vm->try_descs, sizeof(VMTryDesc) * (size_t)vm->captry_descs);
  }
  int id = vm->ntry_descs++;
  memset(&vm->try_descs[id], 0, sizeof(VMTryDesc));
  return id;
}

/* =====================================================================
 *   BYTECODE COMPILER (AST -> Static Lexical Register Bytecode)
 * ===================================================================== */

typedef struct {
  const char *name;
  int slot;
  int scope_depth;
  int cond_bit;
  int gid;
  int save_reg;
} ScopeVar;

typedef struct {
  const char *name;
  int gid;
  int cond_bit;
} GlDecl;

typedef struct {
  int break_var_top;
  int break_nactive;
  int cont_var_top;
  int cont_nactive;
  int try_depth;
  int sorted_depth;
  int *break_jmps;
  int nbreaks, capbreaks;
  int *cont_jmps;
  int nconts, capconts;
} LoopCtx;

typedef struct {
  VM *vm;
  VMFunc *fn;
  int fn_id;

  ScopeVar *vars;
  int nvars, capvars;

  GlDecl *gls;
  int ngls, capgls;
  int next_cond_bit;

  int cur_var_top;
  int max_var_top;
  int scope_depth;

  int cur_temp;
  int max_temp;

  LoopCtx *loops;
  int nloops, caploops;

  int try_depth;
  int sorted_depth;
  int cur_line;
} FnComp;

static void prescan_stmt(VM *vm, ASTNode *n, bool in_func);

static void prescan_expr(VM *vm, ASTNode *n, bool in_func) {
  if (!n)
    return;
  switch (n->type) {
  case AST_EXPR_VARIABLE:
    if (in_func) {
      int gid = vm_find_global(vm, n->as.variable.name);
      if (gid >= 0)
        vm->global_read_by_func[gid] = true;
    }
    break;
  case AST_EXPR_INDEX:
    prescan_expr(vm, n->as.index_expr.target, in_func);
    if (!n->as.index_expr.target && n->as.index_expr.arr_name && in_func) {
      int gid = vm_find_global(vm, n->as.index_expr.arr_name);
      if (gid >= 0)
        vm->global_read_by_func[gid] = true;
    }
    prescan_expr(vm, n->as.index_expr.index_expr, in_func);
    break;
  case AST_EXPR_FIELD:
    if (n->as.field_expr.obj_name && strcmp(n->as.field_expr.obj_name, "pair") == 0) {
      if (in_func && n->as.field_expr.field_name) {
        if (strcmp(n->as.field_expr.field_name, "left") == 0) {
          int gid = vm_find_global(vm, "pair_left");
          if (gid >= 0) vm->global_read_by_func[gid] = true;
        } else if (strcmp(n->as.field_expr.field_name, "right") == 0) {
          int gid = vm_find_global(vm, "pair_right");
          if (gid >= 0) vm->global_read_by_func[gid] = true;
        }
      }
      break;
    }
    prescan_expr(vm, n->as.field_expr.target, in_func);
    if (!n->as.field_expr.target && n->as.field_expr.obj_name && in_func) {
      int gid = vm_find_global(vm, n->as.field_expr.obj_name);
      if (gid >= 0)
        vm->global_read_by_func[gid] = true;
    }
    break;
  case AST_EXPR_CALL:
    if (in_func && !n->as.call_expr.builtin_only && n->as.call_expr.func_name) {
      int gid = vm_find_global(vm, n->as.call_expr.func_name);
      if (gid >= 0)
        vm->global_read_by_func[gid] = true;
    }
    for (int i = 0; i < n->as.call_expr.arg_count; i++)
      prescan_expr(vm, n->as.call_expr.args[i], in_func);
    break;
  case AST_EXPR_BINARY:
    prescan_expr(vm, n->as.binary_expr.left, in_func);
    prescan_expr(vm, n->as.binary_expr.right, in_func);
    break;
  case AST_EXPR_UNARY:
    prescan_expr(vm, n->as.unary_expr.operand, in_func);
    break;
  case AST_EXPR_TERNARY:
    prescan_expr(vm, n->as.ternary.cond, in_func);
    prescan_expr(vm, n->as.ternary.yes, in_func);
    prescan_expr(vm, n->as.ternary.no, in_func);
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
    prescan_expr(vm, n->as.single_target_expr.target, in_func);
    break;
  case AST_EXPR_COUNT_IN:
  case AST_EXPR_SPLIT:
  case AST_EXPR_JOIN:
  case AST_EXPR_FIND:
    prescan_expr(vm, n->as.count_in_expr.target, in_func);
    prescan_expr(vm, n->as.count_in_expr.container, in_func);
    break;
  case AST_EXPR_REPLACE:
    prescan_expr(vm, n->as.replace_expr.target, in_func);
    prescan_expr(vm, n->as.replace_expr.replacement, in_func);
    prescan_expr(vm, n->as.replace_expr.container, in_func);
    break;
  case AST_EXPR_LIST_LITERAL:
    for (int i = 0; i < n->as.list_literal.count; i++)
      prescan_expr(vm, n->as.list_literal.elements[i], in_func);
    break;
  case AST_EXPR_MAP_LITERAL:
    for (int i = 0; i < n->as.map_literal.count; i++)
      prescan_expr(vm, n->as.map_literal.values[i], in_func);
    break;
  case AST_EXPR_LAMBDA:
    if (in_func) {
      for (int i = 0; i < n->as.lambda_expr.ncap; i++) {
        int gid = vm_find_global(vm, n->as.lambda_expr.caps[i]);
        if (gid >= 0)
          vm->global_read_by_func[gid] = true;
      }
    }
    break;
  default:
    break;
  }
}

static void prescan_block(VM *vm, ASTNode **body, int count, bool in_func) {
  for (int i = 0; i < count; i++)
    prescan_stmt(vm, body[i], in_func);
}

static void prescan_stmt(VM *vm, ASTNode *n, bool in_func) {
  if (!n)
    return;
  switch (n->type) {
  case AST_DECLARATION:
    prescan_expr(vm, n->as.decl.init_expr, in_func);
    if (!in_func)
      vm_intern_global(vm, n->as.decl.name);
    break;
  case AST_MUTATION:
    prescan_expr(vm, n->as.mutation.val_expr, in_func);
    if (!in_func)
      vm_intern_global(vm, n->as.mutation.name);
    else if (n->as.mutation.op == ENLNG_TOKEN_INC_BY || n->as.mutation.op == ENLNG_TOKEN_DEC_BY) {
      int gid = vm_find_global(vm, n->as.mutation.name);
      if (gid >= 0)
        vm->global_read_by_func[gid] = true;
    }
    break;
  case AST_ASK:
    if (!in_func)
      vm_intern_global(vm, n->as.ask_stmt.var_name);
    break;
  case AST_GLOBAL:
    for (int i = 0; i < n->as.global_stmt.count; i++) {
      int gid = vm_intern_global(vm, n->as.global_stmt.names[i]);
      vm->global_read_by_func[gid] = true;
    }
    break;
  case AST_INDEX_MUTATION:
    prescan_expr(vm, n->as.index_mutation.target_expr, in_func);
    if (!n->as.index_mutation.target_expr && n->as.index_mutation.arr_name && in_func) {
      int gid = vm_find_global(vm, n->as.index_mutation.arr_name);
      if (gid >= 0)
        vm->global_read_by_func[gid] = true;
    }
    prescan_expr(vm, n->as.index_mutation.index_expr, in_func);
    prescan_expr(vm, n->as.index_mutation.val_expr, in_func);
    break;
  case AST_WHEN:
    prescan_expr(vm, n->as.when_stmt.condition, in_func);
    prescan_block(vm, n->as.when_stmt.then_body, n->as.when_stmt.then_count, in_func);
    prescan_block(vm, n->as.when_stmt.else_body, n->as.when_stmt.else_count, in_func);
    break;
  case AST_TRY:
    if (!in_func)
      vm_intern_global(vm, n->as.try_stmt.err_name);
    prescan_block(vm, n->as.try_stmt.body, n->as.try_stmt.body_count, in_func);
    prescan_block(vm, n->as.try_stmt.handler, n->as.try_stmt.handler_count, in_func);
    break;
  case AST_FAIL:
    prescan_expr(vm, n->as.fail_stmt.message, in_func);
    break;
  case AST_FOR_RANGE:
    if (!in_func)
      vm_intern_global(vm, n->as.for_range.var_name);
    prescan_expr(vm, n->as.for_range.start_expr, in_func);
    prescan_expr(vm, n->as.for_range.end_expr, in_func);
    prescan_expr(vm, n->as.for_range.step_expr, in_func);
    prescan_block(vm, n->as.for_range.body, n->as.for_range.body_count, in_func);
    break;
  case AST_FOR_PAIR:
    if (!in_func) {
      vm_intern_global(vm, "pair_left");
      vm_intern_global(vm, "pair_right");
      vm_intern_global(vm, "\x01pair_i");
      vm_intern_global(vm, "\x01pair_list");
    } else if (n->as.for_pair.list_name) {
      int gid = vm_find_global(vm, n->as.for_pair.list_name);
      if (gid >= 0) vm->global_read_by_func[gid] = true;
    }
    prescan_block(vm, n->as.for_pair.body, n->as.for_pair.body_count, in_func);
    break;
  case AST_FOR_EACH:
    if (!in_func)
      vm_intern_global(vm, n->as.for_each.item_name);
    if (n->as.for_each.list_expr)
      prescan_expr(vm, n->as.for_each.list_expr, in_func);
    else if (in_func && n->as.for_each.list_name) {
      int gid = vm_find_global(vm, n->as.for_each.list_name);
      if (gid >= 0) vm->global_read_by_func[gid] = true;
    }
    prescan_block(vm, n->as.for_each.body, n->as.for_each.body_count, in_func);
    break;
  case AST_REPEAT_WHILE:
  case AST_REPEAT_UNTIL:
    prescan_expr(vm, n->as.repeat_loop.condition, in_func);
    prescan_block(vm, n->as.repeat_loop.body, n->as.repeat_loop.body_count, in_func);
    break;
  case AST_REPEAT_TIMES:
    prescan_expr(vm, n->as.repeat_times.count_expr, in_func);
    prescan_block(vm, n->as.repeat_times.body, n->as.repeat_times.body_count, in_func);
    break;
  case AST_GIVE:
    prescan_expr(vm, n->as.give_stmt.expr, in_func);
    break;
  case AST_SWAP:
    if (!n->as.swap_stmt.is_pair) {
      prescan_expr(vm, n->as.swap_stmt.left, in_func);
      prescan_expr(vm, n->as.swap_stmt.right, in_func);
      if (!in_func) {
        if (n->as.swap_stmt.left && n->as.swap_stmt.left->type == AST_EXPR_VARIABLE)
          vm_intern_global(vm, n->as.swap_stmt.left->as.variable.name);
        if (n->as.swap_stmt.right && n->as.swap_stmt.right->type == AST_EXPR_VARIABLE)
          vm_intern_global(vm, n->as.swap_stmt.right->as.variable.name);
      }
    }
    break;
  case AST_ARRANGE_STMT:
    prescan_expr(vm, n->as.arrange_stmt.indices_expr, in_func);
    break;
  case AST_SHOW:
    for (int i = 0; i < n->as.show_stmt.count; i++)
      prescan_expr(vm, n->as.show_stmt.items[i], in_func);
    break;
  case AST_EXPR_STMT:
    prescan_expr(vm, n->as.expr_stmt.expr, in_func);
    break;
  default:
    break;
  }
}

/* --- Emitter Helpers --- */
static int fc_emit(FnComp *fc, uint8_t op, uint16_t a, uint16_t b, uint16_t c) {
  VMFunc *fn = fc->fn;
  if (fn->code_len >= fn->code_cap) {
    fn->code_cap = fn->code_cap ? fn->code_cap * 2 : 64;
    fn->code = (VMInsn *)realloc(fn->code, sizeof(VMInsn) * (size_t)fn->code_cap);
    fn->lines = (int *)realloc(fn->lines, sizeof(int) * (size_t)fn->code_cap);
  }
  int ip = fn->code_len++;
  fn->code[ip].op = op;
  fn->code[ip].flags = 0;
  fn->code[ip].a = a;
  fn->code[ip].u.r.b = b;
  fn->code[ip].u.r.c = c;
  fn->lines[ip] = fc->cur_line;
  return ip;
}

static int fc_emit_imm(FnComp *fc, uint8_t op, uint16_t a, int32_t imm) {
  VMFunc *fn = fc->fn;
  if (fn->code_len >= fn->code_cap) {
    fn->code_cap = fn->code_cap ? fn->code_cap * 2 : 64;
    fn->code = (VMInsn *)realloc(fn->code, sizeof(VMInsn) * (size_t)fn->code_cap);
    fn->lines = (int *)realloc(fn->lines, sizeof(int) * (size_t)fn->code_cap);
  }
  int ip = fn->code_len++;
  fn->code[ip].op = op;
  fn->code[ip].flags = 0;
  fn->code[ip].a = a;
  fn->code[ip].u.imm = imm;
  fn->lines[ip] = fc->cur_line;
  return ip;
}

static void fc_patch_jmp(FnComp *fc, int jmp_ip, int target_ip) {
  fc->fn->code[jmp_ip].u.imm = target_ip - jmp_ip;
}

static int fc_alloc_var(FnComp *fc) {
  int s = fc->cur_var_top++;
  if (fc->cur_var_top > fc->max_var_top)
    fc->max_var_top = fc->cur_var_top;
  return s;
}

static int fc_alloc_temp(FnComp *fc) {
  int t = fc->cur_temp++;
  if (fc->cur_temp > fc->max_temp)
    fc->max_temp = fc->cur_temp;
  return (int)(VM_TEMP_BIT | (uint16_t)t);
}

static int fc_alloc_temps(FnComp *fc, int count) {
  int base = fc->cur_temp;
  fc->cur_temp += count;
  if (fc->cur_temp > fc->max_temp)
    fc->max_temp = fc->cur_temp;
  return (int)(VM_TEMP_BIT | (uint16_t)base);
}

static ScopeVar *fc_find_var(FnComp *fc, const char *name) {
  for (int i = fc->nvars - 1; i >= 0; i--) {
    if (fc->vars[i].name[0] == name[0] && strcmp(fc->vars[i].name, name) == 0)
      return &fc->vars[i];
  }
  return NULL;
}

static ScopeVar *fc_find_var_in_scope(FnComp *fc, const char *name, int depth) {
  for (int i = fc->nvars - 1; i >= 0; i--) {
    if (fc->vars[i].scope_depth < depth)
      break;
    if (fc->vars[i].name[0] == name[0] && strcmp(fc->vars[i].name, name) == 0)
      return &fc->vars[i];
  }
  return NULL;
}

static void fc_push_var(FnComp *fc, const char *name, int slot, int cond_bit, int gid, int save_reg) {
  if (fc->nvars >= fc->capvars) {
    fc->capvars = fc->capvars ? fc->capvars * 2 : 32;
    fc->vars = (ScopeVar *)realloc(fc->vars, sizeof(ScopeVar) * (size_t)fc->capvars);
  }
  ScopeVar *v = &fc->vars[fc->nvars++];
  v->name = name;
  v->slot = slot;
  v->scope_depth = fc->scope_depth;
  v->cond_bit = cond_bit;
  v->gid = gid;
  v->save_reg = save_reg;
}

static GlDecl *fc_find_gl(FnComp *fc, const char *name) {
  for (int i = 0; i < fc->ngls; i++) {
    if (fc->gls[i].name[0] == name[0] && strcmp(fc->gls[i].name, name) == 0)
      return &fc->gls[i];
  }
  return NULL;
}

static void fc_add_gl(FnComp *fc, const char *name, int gid, int cond_bit) {
  GlDecl *existing = fc_find_gl(fc, name);
  if (existing) {
    if (cond_bit < 0)
      existing->cond_bit = -1;
    return;
  }
  if (fc->ngls >= fc->capgls) {
    fc->capgls = fc->capgls ? fc->capgls * 2 : 16;
    fc->gls = (GlDecl *)realloc(fc->gls, sizeof(GlDecl) * (size_t)fc->capgls);
  }
  fc->gls[fc->ngls].name = name;
  fc->gls[fc->ngls].gid = gid;
  fc->gls[fc->ngls].cond_bit = cond_bit;
  fc->ngls++;
}

static bool fc_is_mirrored_global(FnComp *fc, const char *name, int *out_gid) {
  if (fc->fn_id != 0)
    return false;
  int gid = vm_find_global(fc->vm, name);
  if (gid < 0)
    return false;
  if (fc->scope_depth == 0 || fc->vm->global_read_by_func[gid]) {
    *out_gid = gid;
    return true;
  }
  return false;
}

static void fc_emit_define(FnComp *fc, const char *name, int val_reg) {
  ScopeVar *sv = fc_find_var_in_scope(fc, name, fc->scope_depth);
  if (sv) {
    if (sv->slot >= 0) {
      if (sv->slot != val_reg)
        fc_emit(fc, OP_MOV, (uint16_t)sv->slot, (uint16_t)val_reg, 0);
    } else {
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)sv->gid, (uint16_t)val_reg, 0);
    }
    return;
  }
  int gid = -1;
  if (fc_is_mirrored_global(fc, name, &gid)) {
    if (fc->scope_depth == 0) {
      fc_push_var(fc, name, -1, -1, gid, -1);
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)gid, (uint16_t)val_reg, 0);
    } else {
      int save_reg = fc_alloc_var(fc);
      fc_emit_imm(fc, OP_GET_GLOBAL_RAW, (uint16_t)save_reg, gid);
      fc_push_var(fc, name, -1, -1, gid, save_reg);
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)gid, (uint16_t)val_reg, 0);
    }
    return;
  }
  int slot = fc_alloc_var(fc);
  fc_push_var(fc, name, slot, -1, -1, -1);
  if (slot != val_reg)
    fc_emit(fc, OP_MOV, (uint16_t)slot, (uint16_t)val_reg, 0);
}

static void fc_emit_unwind_vars(FnComp *fc, int target_nactive, int target_var_top) {
  for (int i = fc->nvars - 1; i >= target_nactive; i--) {
    if (fc->vars[i].gid >= 0 && fc->vars[i].save_reg >= 0) {
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)fc->vars[i].gid, (uint16_t)fc->vars[i].save_reg, 0);
    }
  }
  if (fc->cur_var_top > target_var_top) {
    fc_emit_imm(fc, OP_CLEAR_SLOTS, (uint16_t)target_var_top,
                fc->cur_var_top - target_var_top);
  }
}

static int fc_compile_expr(FnComp *fc, ASTNode *n, int preferred_dst);
static void fc_compile_stmt(FnComp *fc, ASTNode *n);

static int fc_compile_var_read(FnComp *fc, const char *name, int preferred_dst) {
  ScopeVar *sv = fc_find_var(fc, name);
  if (sv) {
    if (sv->cond_bit >= 0) {
      int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
      int mg = vm_add_maybe_gl(fc->vm, sv->slot, sv->gid, sv->cond_bit, name);
      fc_emit_imm(fc, OP_GET_LOCAL_OR_GL, (uint16_t)dst, mg);
      return dst;
    }
    if (sv->slot >= 0) {
      if (preferred_dst >= 0 && preferred_dst != sv->slot) {
        fc_emit(fc, OP_MOV, (uint16_t)preferred_dst, (uint16_t)sv->slot, 0);
        return preferred_dst;
      }
      return sv->slot;
    }
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int vd = vm_add_var_desc(fc->vm, sv->gid, -1, -1, false, name);
    fc_emit_imm(fc, OP_GET_GLOBAL, (uint16_t)dst, vd);
    return dst;
  }

  int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
  int gid = vm_find_global(fc->vm, name);
  int fn_id = vm_find_func(fc->vm, name);
  int bi_id = vm_find_builtin(name);
  bool is_pi = (strcmp(name, "pi") == 0);

  if (gid >= 0) {
    int vd = vm_add_var_desc(fc->vm, gid, fn_id, bi_id, is_pi, name);
    fc_emit_imm(fc, OP_GET_GLOBAL, (uint16_t)dst, vd);
    return dst;
  }
  if (fn_id >= 1) {
    fc_emit_imm(fc, OP_LOAD_FUNC, (uint16_t)dst, fn_id);
    return dst;
  }
  if (is_pi) {
    int ci = vm_add_const(fc->vm, enlng_make_float(3.14159265358979323846));
    fc_emit_imm(fc, OP_LOAD_CONST, (uint16_t)dst, ci);
    return dst;
  }
  if (bi_id >= 0) {
    fc_emit_imm(fc, OP_LOAD_BUILTIN, (uint16_t)dst, bi_id);
    return dst;
  }
  int ni = vm_add_str_const(fc->vm, name);
  fc_emit_imm(fc, OP_FAIL_UNDEF, 0, ni);
  return dst;
}

static bool is_small_u16_int(ASTNode *n, uint16_t *out) {
  if (n && n->type == AST_EXPR_LITERAL_INT &&
      n->as.literal.int_val >= 0 && n->as.literal.int_val <= 65535) {
    *out = (uint16_t)n->as.literal.int_val;
    return true;
  }
  return false;
}

static int fc_compile_expr(FnComp *fc, ASTNode *n, int preferred_dst) {
  if (!n) {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    fc_emit(fc, OP_LOAD_NULL, (uint16_t)dst, 0, 0);
    return dst;
  }
  fc->cur_line = n->line;

  switch (n->type) {
  case AST_EXPR_LITERAL_INT: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int64_t iv = n->as.literal.int_val;
    if (iv >= INT32_MIN && iv <= INT32_MAX) {
      fc_emit_imm(fc, OP_LOAD_INT, (uint16_t)dst, (int32_t)iv);
    } else {
      int ci = vm_add_const(fc->vm, enlng_make_int(iv));
      fc_emit_imm(fc, OP_LOAD_CONST, (uint16_t)dst, ci);
    }
    return dst;
  }

  case AST_EXPR_LITERAL_FLOAT: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int ci = vm_add_const(fc->vm, enlng_make_float(n->as.literal.float_val));
    fc_emit_imm(fc, OP_LOAD_CONST, (uint16_t)dst, ci);
    return dst;
  }

  case AST_EXPR_LITERAL_BOOL: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    fc_emit(fc, n->as.literal.bool_val ? OP_LOAD_TRUE : OP_LOAD_FALSE, (uint16_t)dst, 0, 0);
    return dst;
  }

  case AST_EXPR_LITERAL_NULL: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    fc_emit(fc, OP_LOAD_NULL, (uint16_t)dst, 0, 0);
    return dst;
  }

  case AST_EXPR_LITERAL_STRING: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int ci = vm_add_str_const(fc->vm, n->as.literal.string_val ? n->as.literal.string_val : "");
    fc_emit_imm(fc, OP_LOAD_CONST, (uint16_t)dst, ci);
    return dst;
  }

  case AST_EXPR_VARIABLE:
    return fc_compile_var_read(fc, n->as.variable.name, preferred_dst);

  case AST_EXPR_TERNARY: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;
    int rc = fc_compile_expr(fc, n->as.ternary.cond, -1);
    int jfalse = fc_emit_imm(fc, OP_JMP_IF_FALSE, (uint16_t)rc, 0);
    fc->cur_temp = saved_t;
    fc_compile_expr(fc, n->as.ternary.yes, dst);
    int jend = fc_emit_imm(fc, OP_JMP, 0, 0);
    fc_patch_jmp(fc, jfalse, fc->fn->code_len);
    fc->cur_temp = saved_t;
    fc_compile_expr(fc, n->as.ternary.no, dst);
    fc_patch_jmp(fc, jend, fc->fn->code_len);
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_BINARY: {
    EnlngTokenType op = n->as.binary_expr.op;
    if (op == ENLNG_TOKEN_AND) {
      int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
      int saved_t = fc->cur_temp;
      int rl = fc_compile_expr(fc, n->as.binary_expr.left, -1);
      int jfalse = fc_emit_imm(fc, OP_JMP_IF_FALSE, (uint16_t)rl, 0);
      fc->cur_temp = saved_t;
      int rr = fc_compile_expr(fc, n->as.binary_expr.right, dst);
      fc_emit(fc, OP_TO_BOOL, (uint16_t)dst, (uint16_t)rr, 0);
      int jend = fc_emit_imm(fc, OP_JMP, 0, 0);
      fc_patch_jmp(fc, jfalse, fc->fn->code_len);
      fc_emit(fc, OP_LOAD_FALSE, (uint16_t)dst, 0, 0);
      fc_patch_jmp(fc, jend, fc->fn->code_len);
      fc->cur_temp = saved_t;
      return dst;
    }
    if (op == ENLNG_TOKEN_OR) {
      int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
      int saved_t = fc->cur_temp;
      int rl = fc_compile_expr(fc, n->as.binary_expr.left, -1);
      int jtrue = fc_emit_imm(fc, OP_JMP_IF_TRUE, (uint16_t)rl, 0);
      fc->cur_temp = saved_t;
      int rr = fc_compile_expr(fc, n->as.binary_expr.right, dst);
      fc_emit(fc, OP_TO_BOOL, (uint16_t)dst, (uint16_t)rr, 0);
      int jend = fc_emit_imm(fc, OP_JMP, 0, 0);
      fc_patch_jmp(fc, jtrue, fc->fn->code_len);
      fc_emit(fc, OP_LOAD_TRUE, (uint16_t)dst, 0, 0);
      fc_patch_jmp(fc, jend, fc->fn->code_len);
      fc->cur_temp = saved_t;
      return dst;
    }

    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;
    uint16_t imm = 0;
    if ((op == ENLNG_TOKEN_ADD || op == ENLNG_TOKEN_SUB || op == ENLNG_TOKEN_LT ||
         op == ENLNG_TOKEN_LTE || op == ENLNG_TOKEN_GT || op == ENLNG_TOKEN_GTE ||
         op == ENLNG_TOKEN_EQ || op == ENLNG_TOKEN_NEQ) &&
        is_small_u16_int(n->as.binary_expr.right, &imm)) {
      int rl = fc_compile_expr(fc, n->as.binary_expr.left, -1);
      fc->cur_line = n->line;
      uint8_t vmop = OP_NOP;
      switch (op) {
      case ENLNG_TOKEN_ADD: vmop = OP_ADD_SMALL; break;
      case ENLNG_TOKEN_SUB: vmop = OP_SUB_SMALL; break;
      case ENLNG_TOKEN_LT:  vmop = OP_LT_SMALL; break;
      case ENLNG_TOKEN_LTE: vmop = OP_LTE_SMALL; break;
      case ENLNG_TOKEN_GT:  vmop = OP_GT_SMALL; break;
      case ENLNG_TOKEN_GTE: vmop = OP_GTE_SMALL; break;
      case ENLNG_TOKEN_EQ:  vmop = OP_EQ_SMALL; break;
      case ENLNG_TOKEN_NEQ: vmop = OP_NEQ_SMALL; break;
      default: break;
      }
      fc_emit(fc, vmop, (uint16_t)dst, (uint16_t)rl, imm);
      fc->cur_temp = saved_t;
      return dst;
    }

    int rl = fc_compile_expr(fc, n->as.binary_expr.left, -1);
    int rr = fc_compile_expr(fc, n->as.binary_expr.right, -1);
    fc->cur_line = n->line;
    uint8_t vmop = OP_NOP;
    switch (op) {
    case ENLNG_TOKEN_ADD: vmop = OP_ADD; break;
    case ENLNG_TOKEN_SUB: vmop = OP_SUB; break;
    case ENLNG_TOKEN_MUL: vmop = OP_MUL; break;
    case ENLNG_TOKEN_DIV: vmop = OP_DIV; break;
    case ENLNG_TOKEN_MOD: vmop = OP_MOD; break;
    case ENLNG_TOKEN_EQ:  vmop = OP_EQ; break;
    case ENLNG_TOKEN_NEQ: vmop = OP_NEQ; break;
    case ENLNG_TOKEN_GT:  vmop = OP_GT; break;
    case ENLNG_TOKEN_LT:  vmop = OP_LT; break;
    case ENLNG_TOKEN_GTE: vmop = OP_GTE; break;
    case ENLNG_TOKEN_LTE: vmop = OP_LTE; break;
    default: break;
    }
    if (vmop != OP_NOP)
      fc_emit(fc, vmop, (uint16_t)dst, (uint16_t)rl, (uint16_t)rr);
    else
      fc_emit(fc, OP_LOAD_NULL, (uint16_t)dst, 0, 0);
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_UNARY: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;
    int rop = fc_compile_expr(fc, n->as.unary_expr.operand, -1);
    fc->cur_line = n->line;
    if (n->as.unary_expr.op == ENLNG_TOKEN_NOT)
      fc_emit(fc, OP_NOT, (uint16_t)dst, (uint16_t)rop, 0);
    else if (n->as.unary_expr.op == ENLNG_TOKEN_SUB)
      fc_emit(fc, OP_NEG, (uint16_t)dst, (uint16_t)rop, 0);
    else
      fc_emit(fc, OP_LOAD_NULL, (uint16_t)dst, 0, 0);
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_INDEX: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;
    int rc = n->as.index_expr.target
                 ? fc_compile_expr(fc, n->as.index_expr.target, -1)
                 : fc_compile_var_read(fc, n->as.index_expr.arr_name, -1);
    int rk = fc_compile_expr(fc, n->as.index_expr.index_expr, -1);
    fc->cur_line = n->line;
    fc_emit(fc, OP_INDEX_GET, (uint16_t)dst, (uint16_t)rc, (uint16_t)rk);
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_FIELD: {
    const char *obj = n->as.field_expr.obj_name;
    const char *fld = n->as.field_expr.field_name;
    if (obj && strcmp(obj, "pair") == 0) {
      if (fld && strcmp(fld, "left") == 0)
        return fc_compile_var_read(fc, "pair_left", preferred_dst);
      if (fld && strcmp(fld, "right") == 0)
        return fc_compile_var_read(fc, "pair_right", preferred_dst);
      int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
      fc_emit(fc, OP_LOAD_NULL, (uint16_t)dst, 0, 0);
      return dst;
    }
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;
    int rm = n->as.field_expr.target
                 ? fc_compile_expr(fc, n->as.field_expr.target, -1)
                 : fc_compile_var_read(fc, obj ? obj : "", -1);
    int fi = vm_add_str_const(fc->vm, fld ? fld : "");
    fc->cur_line = n->line;
    fc_emit(fc, OP_MAP_GET_STR, (uint16_t)dst, (uint16_t)rm, (uint16_t)fi);
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_COUNT_OF:
  case AST_EXPR_REVERSE:
  case AST_EXPR_TRIM:
  case AST_EXPR_TO_UPPER:
  case AST_EXPR_TO_LOWER:
  case AST_EXPR_SUM:
  case AST_EXPR_AVG:
  case AST_EXPR_MAX:
  case AST_EXPR_MIN: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;
    int rt = fc_compile_expr(fc, n->as.single_target_expr.target, -1);
    fc->cur_line = n->line;
    uint8_t vmop = OP_COUNT_OF;
    switch (n->type) {
    case AST_EXPR_COUNT_OF: vmop = OP_COUNT_OF; break;
    case AST_EXPR_REVERSE:  vmop = OP_REVERSE_VAL; break;
    case AST_EXPR_TRIM:     vmop = OP_TRIM; break;
    case AST_EXPR_TO_UPPER: vmop = OP_TO_UPPER; break;
    case AST_EXPR_TO_LOWER: vmop = OP_TO_LOWER; break;
    case AST_EXPR_SUM:      vmop = OP_SUM; break;
    case AST_EXPR_AVG:      vmop = OP_AVG; break;
    case AST_EXPR_MAX:      vmop = OP_MAX; break;
    case AST_EXPR_MIN:      vmop = OP_MIN; break;
    default: break;
    }
    fc_emit(fc, vmop, (uint16_t)dst, (uint16_t)rt, 0);
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_COUNT_IN:
  case AST_EXPR_SPLIT:
  case AST_EXPR_JOIN:
  case AST_EXPR_FIND: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;
    int rt = fc_compile_expr(fc, n->as.count_in_expr.target, -1);
    int rc = fc_compile_expr(fc, n->as.count_in_expr.container, -1);
    fc->cur_line = n->line;
    uint8_t vmop = OP_COUNT_IN;
    if (n->type == AST_EXPR_SPLIT) vmop = OP_SPLIT;
    else if (n->type == AST_EXPR_JOIN) vmop = OP_JOIN;
    else if (n->type == AST_EXPR_FIND) vmop = OP_FIND;
    fc_emit(fc, vmop, (uint16_t)dst, (uint16_t)rt, (uint16_t)rc);
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_REPLACE: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;
    int base = fc_alloc_temps(fc, 3);
    fc_compile_expr(fc, n->as.replace_expr.target, base);
    fc_compile_expr(fc, n->as.replace_expr.replacement, base + 1);
    fc_compile_expr(fc, n->as.replace_expr.container, base + 2);
    fc->cur_line = n->line;
    fc_emit(fc, OP_REPLACE, (uint16_t)dst, (uint16_t)base, 0);
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_LAMBDA: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;
    ASTNode *fn = n->as.lambda_expr.fn;
    int fn_id = vm_find_func(fc->vm, fn->as.func_def.name);
    int k = n->as.lambda_expr.ncap;
    int cap_base = k > 0 ? fc_alloc_temps(fc, k) : 0;
    for (int i = 0; i < k; i++) {
      const char *cname = n->as.lambda_expr.caps[i];
      ScopeVar *sv = fc_find_var(fc, cname);
      if (sv && sv->slot >= 0 && sv->cond_bit < 0) {
        fc_emit(fc, OP_MOV, (uint16_t)(cap_base + i), (uint16_t)sv->slot, 0);
      } else {
        int gid = vm_find_global(fc->vm, cname);
        if (gid >= 0) {
          fc_emit_imm(fc, OP_GET_GLOBAL_RAW, (uint16_t)(cap_base + i), gid);
        } else {
          fc_emit(fc, OP_LOAD_NULL, (uint16_t)(cap_base + i), 0, 0);
        }
      }
    }
    int lid = vm_add_lambda(fc->vm, fn_id, fn->as.func_def.name,
                            fn->as.func_def.shown ? fn->as.func_def.shown : fn->as.func_def.name, k);
    fc->cur_line = n->line;
    fc_emit(fc, OP_CLOSURE, (uint16_t)dst, (uint16_t)lid, (uint16_t)cap_base);
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_LIST_LITERAL: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int cnt = n->as.list_literal.count;
    int saved_t = fc->cur_temp;
    if (cnt == 0) {
      fc_emit(fc, OP_LIST_EMPTY, (uint16_t)dst, 0, 0);
    } else if (cnt <= 32) {
      int base = fc_alloc_temps(fc, cnt);
      for (int i = 0; i < cnt; i++)
        fc_compile_expr(fc, n->as.list_literal.elements[i], base + i);
      fc->cur_line = n->line;
      fc_emit(fc, OP_LIST_MAKE, (uint16_t)dst, (uint16_t)base, (uint16_t)cnt);
    } else {
      int list_reg = fc_alloc_temp(fc);
      fc_emit(fc, OP_LIST_EMPTY, (uint16_t)list_reg, 0, 0);
      for (int i = 0; i < cnt; i++) {
        int item_r = fc_compile_expr(fc, n->as.list_literal.elements[i], -1);
        fc->cur_line = n->line;
        fc_emit(fc, OP_LIST_PUSH, (uint16_t)list_reg, (uint16_t)item_r, 0);
      }
      if (dst != list_reg)
        fc_emit(fc, OP_MOV, (uint16_t)dst, (uint16_t)list_reg, 0);
    }
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_MAP_LITERAL: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;
    int map_reg = fc_alloc_temp(fc);
    fc_emit(fc, OP_MAP_EMPTY, (uint16_t)map_reg, 0, 0);
    for (int i = 0; i < n->as.map_literal.count; i++) {
      int vr = fc_compile_expr(fc, n->as.map_literal.values[i], -1);
      int ki = vm_add_str_const(fc->vm, n->as.map_literal.keys[i]);
      fc->cur_line = n->line;
      fc_emit(fc, OP_MAP_SET_KEY, (uint16_t)map_reg, (uint16_t)ki, (uint16_t)vr);
    }
    if (dst != map_reg)
      fc_emit(fc, OP_MOV, (uint16_t)dst, (uint16_t)map_reg, 0);
    fc->cur_temp = saved_t;
    return dst;
  }

  case AST_EXPR_CALL: {
    const char *name = n->as.call_expr.func_name;
    int argc = n->as.call_expr.arg_count;
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    int saved_t = fc->cur_temp;

    int fn_id = n->as.call_expr.builtin_only ? -1 : vm_find_func(fc->vm, name);
    int pad_args = 0;
    if (fn_id >= 1) {
      VMFunc *callee = &fc->vm->funcs[fn_id];
      int own = n->as.call_expr.direct_full_args ? callee->param_count : callee->own_count;
      int lo = callee->has_defaults ? callee->min_count : own;
      if (argc >= lo && argc <= own)
        pad_args = own - argc;
    }

    int arg_base = (argc + pad_args) > 0 ? fc_alloc_temps(fc, argc + pad_args) : 0;
    for (int i = 0; i < argc; i++)
      fc_compile_expr(fc, n->as.call_expr.args[i], arg_base + i);
    fc->cur_line = n->line;

    if (fn_id >= 1) {
      VMFunc *callee = &fc->vm->funcs[fn_id];
      int own = n->as.call_expr.direct_full_args ? callee->param_count : callee->own_count;
      int lo = callee->has_defaults ? callee->min_count : own;
      if (argc < lo || argc > own) {
        int ad = vm_add_arity_desc(fc->vm, name, lo, own, argc, lo == own);
        fc_emit_imm(fc, OP_FAIL_ARITY, 0, ad);
      } else {
        for (int p = argc; p < own; p++)
          fc_emit(fc, OP_LOAD_NULL, (uint16_t)(arg_base + p), 0, 0);
        int ci = fc_emit(fc, OP_CALL_DIRECT, (uint16_t)dst, (uint16_t)fn_id, (uint16_t)arg_base);
        if (n->as.call_expr.direct_full_args)
          fc->fn->code[ci].flags = 1;
      }
      fc->cur_temp = saved_t;
      return dst;
    }

    int bi_id = vm_find_builtin(name);
    if (n->as.call_expr.builtin_only) {
      if (bi_id < 0) {
        int ni = vm_add_str_const(fc->vm, name);
        fc_emit_imm(fc, OP_FAIL_NOFUNC, 0, ni);
      } else if (argc != vm_bi_arity[bi_id]) {
        int ad = vm_add_arity_desc(fc->vm, name, vm_bi_arity[bi_id], vm_bi_arity[bi_id], argc, true);
        fc_emit_imm(fc, OP_FAIL_ARITY, 0, ad);
      } else {
        fc_emit(fc, OP_CALL_BUILTIN, (uint16_t)dst, (uint16_t)bi_id, (uint16_t)arg_base);
      }
      fc->cur_temp = saved_t;
      return dst;
    }

    ScopeVar *sv = fc_find_var(fc, name);
    if (sv && sv->slot >= 0 && sv->cond_bit < 0) {
      int cd = vm_add_call_desc(fc->vm, sv->slot, -1, arg_base, argc, bi_id, name);
      fc_emit_imm(fc, OP_CALL_VAL, (uint16_t)dst, cd);
      fc->cur_temp = saved_t;
      return dst;
    }

    int gid = (sv && sv->gid >= 0) ? sv->gid : vm_find_global(fc->vm, name);
    if (gid >= 0) {
      int fn_slot = (sv && sv->slot >= 0) ? sv->slot : -1;
      int cd = vm_add_call_desc(fc->vm, fn_slot, gid, arg_base, argc, bi_id, name);
      fc_emit_imm(fc, OP_CALL_GLOBAL_BI, (uint16_t)dst, cd);
      fc->cur_temp = saved_t;
      return dst;
    }

    if (bi_id >= 0) {
      if (argc != vm_bi_arity[bi_id]) {
        int ad = vm_add_arity_desc(fc->vm, name, vm_bi_arity[bi_id], vm_bi_arity[bi_id], argc, true);
        fc_emit_imm(fc, OP_FAIL_ARITY, 0, ad);
      } else {
        fc_emit(fc, OP_CALL_BUILTIN, (uint16_t)dst, (uint16_t)bi_id, (uint16_t)arg_base);
      }
      fc->cur_temp = saved_t;
      return dst;
    }

    int ni = vm_add_str_const(fc->vm, name);
    fc_emit_imm(fc, OP_FAIL_NOFUNC, 0, ni);
    fc->cur_temp = saved_t;
    return dst;
  }

  default: {
    int dst = preferred_dst >= 0 ? preferred_dst : fc_alloc_temp(fc);
    fc_emit(fc, OP_LOAD_NULL, (uint16_t)dst, 0, 0);
    return dst;
  }
  }
}

static void fc_compile_block(FnComp *fc, ASTNode **body, int count) {
  int saved_var_top = fc->cur_var_top;
  int saved_nactive = fc->nvars;
  fc->scope_depth++;
  for (int i = 0; i < count; i++)
    fc_compile_stmt(fc, body[i]);
  fc_emit_unwind_vars(fc, saved_nactive, saved_var_top);
  fc->nvars = saved_nactive;
  fc->cur_var_top = saved_var_top;
  fc->scope_depth--;
}

static LoopCtx *fc_push_loop(FnComp *fc) {
  if (fc->nloops >= fc->caploops) {
    fc->caploops = fc->caploops ? fc->caploops * 2 : 8;
    fc->loops = (LoopCtx *)realloc(fc->loops, sizeof(LoopCtx) * (size_t)fc->caploops);
  }
  LoopCtx *lp = &fc->loops[fc->nloops++];
  memset(lp, 0, sizeof(LoopCtx));
  lp->break_var_top = fc->cur_var_top;
  lp->break_nactive = fc->nvars;
  lp->cont_var_top = fc->cur_var_top;
  lp->cont_nactive = fc->nvars;
  lp->try_depth = fc->try_depth;
  lp->sorted_depth = fc->sorted_depth;
  return lp;
}

static void fc_pop_loop(FnComp *fc, int break_ip, int cont_ip) {
  LoopCtx *lp = &fc->loops[--fc->nloops];
  for (int i = 0; i < lp->nbreaks; i++)
    fc_patch_jmp(fc, lp->break_jmps[i], break_ip);
  for (int i = 0; i < lp->nconts; i++)
    fc_patch_jmp(fc, lp->cont_jmps[i], cont_ip);
  free(lp->break_jmps);
  free(lp->cont_jmps);
}

static void loop_add_break(LoopCtx *lp, int ip) {
  if (lp->nbreaks >= lp->capbreaks) {
    lp->capbreaks = lp->capbreaks ? lp->capbreaks * 2 : 8;
    lp->break_jmps = (int *)realloc(lp->break_jmps, sizeof(int) * (size_t)lp->capbreaks);
  }
  lp->break_jmps[lp->nbreaks++] = ip;
}

static void loop_add_cont(LoopCtx *lp, int ip) {
  if (lp->nconts >= lp->capconts) {
    lp->capconts = lp->capconts ? lp->capconts * 2 : 8;
    lp->cont_jmps = (int *)realloc(lp->cont_jmps, sizeof(int) * (size_t)lp->capconts);
  }
  lp->cont_jmps[lp->nconts++] = ip;
}

static void fc_emit_lvalue_assign(FnComp *fc, ASTNode *target, int val_reg, int line) {
  fc->cur_line = line;
  if (target->type == AST_EXPR_VARIABLE) {
    const char *name = target->as.variable.name;
    ScopeVar *sv = fc_find_var(fc, name);
    if (sv) {
      if (sv->cond_bit >= 0) {
        int mg = vm_add_maybe_gl(fc->vm, sv->slot, sv->gid, sv->cond_bit, name);
        fc_emit_imm(fc, OP_SET_MAYBE_GLOBAL, (uint16_t)val_reg, mg);
      } else if (sv->slot >= 0) {
        fc_emit(fc, OP_MOV, (uint16_t)sv->slot, (uint16_t)val_reg, 0);
      } else {
        fc_emit(fc, OP_SET_GLOBAL, (uint16_t)sv->gid, (uint16_t)val_reg, 0);
      }
      return;
    }
    GlDecl *gl = fc_find_gl(fc, name);
    if (gl && fc->fn_id != 0) {
      if (gl->cond_bit < 0) {
        int ni = vm_add_str_const(fc->vm, name);
        fc_emit(fc, OP_SET_GLOBAL_DECL, (uint16_t)gl->gid, (uint16_t)val_reg, (uint16_t)ni);
      } else {
        int slot = fc_alloc_var(fc);
        fc_push_var(fc, name, slot, gl->cond_bit, gl->gid, -1);
        int mg = vm_add_maybe_gl(fc->vm, slot, gl->gid, gl->cond_bit, name);
        fc_emit_imm(fc, OP_SET_MAYBE_GLOBAL, (uint16_t)val_reg, mg);
      }
      return;
    }
    fc_emit_define(fc, name, val_reg);
  } else if (target->type == AST_EXPR_INDEX) {
    int saved_t = fc->cur_temp;
    int rc = target->as.index_expr.target
                 ? fc_compile_expr(fc, target->as.index_expr.target, -1)
                 : fc_compile_var_read(fc, target->as.index_expr.arr_name, -1);
    int rk = fc_compile_expr(fc, target->as.index_expr.index_expr, -1);
    fc->cur_line = line;
    fc_emit(fc, OP_INDEX_SET, (uint16_t)rc, (uint16_t)rk, (uint16_t)val_reg);
    fc->cur_temp = saved_t;
  } else {
    int mi = vm_add_str_const(fc->vm, "I can't change that with 'swap'. Use names or list items like items[0].");
    fc_emit_imm(fc, OP_FAIL_MSG, 0, mi);
  }
}

static bool vm_is_sorted_cond(ASTNode *c) {
  return c && c->type == AST_EXPR_VARIABLE &&
         strcmp(c->as.variable.name, "sorted") == 0;
}

static bool vm_expr_has_call(ASTNode *e) {
  if (!e)
    return false;
  switch (e->type) {
  case AST_EXPR_CALL:
  case AST_EXPR_LAMBDA:
    return true;
  case AST_EXPR_BINARY:
    return vm_expr_has_call(e->as.binary_expr.left) ||
           vm_expr_has_call(e->as.binary_expr.right);
  case AST_EXPR_UNARY:
    return vm_expr_has_call(e->as.unary_expr.operand);
  case AST_EXPR_TERNARY:
    return vm_expr_has_call(e->as.ternary.cond) ||
           vm_expr_has_call(e->as.ternary.yes) ||
           vm_expr_has_call(e->as.ternary.no);
  case AST_EXPR_INDEX:
    return vm_expr_has_call(e->as.index_expr.target) ||
           vm_expr_has_call(e->as.index_expr.index_expr);
  case AST_EXPR_FIELD:
    return vm_expr_has_call(e->as.field_expr.target);
  default:
    return false;
  }
}

static void fc_compile_stmt(FnComp *fc, ASTNode *n) {
  if (!n)
    return;
  fc->cur_line = n->line;

  switch (n->type) {
  case AST_DECLARATION: {
    int saved_t = fc->cur_temp;
    int rv = fc_compile_expr(fc, n->as.decl.init_expr, -1);
    fc->cur_line = n->line;
    if (n->as.decl.is_frozen)
      fc_emit(fc, OP_FREEZE, (uint16_t)rv, (uint16_t)rv, 0);
    fc_emit_define(fc, n->as.decl.name, rv);
    fc->cur_temp = saved_t;
    break;
  }

  case AST_MUTATION: {
    const char *name = n->as.mutation.name;
    int saved_t = fc->cur_temp;
    ASTNode *rhs_self = NULL;
    if (n->as.mutation.op == ENLNG_TOKEN_ASSIGN && n->as.mutation.val_expr &&
        n->as.mutation.val_expr->type == AST_EXPR_BINARY &&
        n->as.mutation.val_expr->as.binary_expr.op == ENLNG_TOKEN_ADD &&
        n->as.mutation.val_expr->as.binary_expr.left &&
        n->as.mutation.val_expr->as.binary_expr.left->type == AST_EXPR_VARIABLE &&
        strcmp(n->as.mutation.val_expr->as.binary_expr.left->as.variable.name, name) == 0 &&
        !vm_expr_has_call(n->as.mutation.val_expr->as.binary_expr.right)) {
      ScopeVar *sv = fc_find_var(fc, name);
      if (sv && sv->cond_bit < 0 && (sv->slot >= 0 || sv->gid >= 0))
        rhs_self = n->as.mutation.val_expr->as.binary_expr.right;
    }
    if (rhs_self) {
      int rv = fc_compile_expr(fc, rhs_self, -1);
      fc->cur_line = n->line;
      ScopeVar *sv = fc_find_var(fc, name);
      if (sv->slot >= 0) {
        fc_emit(fc, OP_INC_REG, (uint16_t)sv->slot, (uint16_t)rv, 0);
      } else {
        int gm = vm_add_gl_mut(fc->vm, sv->gid, rv, name);
        fc_emit_imm(fc, OP_INC_GLOBAL, 0, gm);
      }
      fc->cur_temp = saved_t;
      break;
    }
    int rv = fc_compile_expr(fc, n->as.mutation.val_expr, -1);
    fc->cur_line = n->line;
    if (n->as.mutation.op == ENLNG_TOKEN_INC_BY ||
        n->as.mutation.op == ENLNG_TOKEN_DEC_BY) {
      bool is_inc = (n->as.mutation.op == ENLNG_TOKEN_INC_BY);
      ScopeVar *sv = fc_find_var(fc, name);
      if (sv && sv->slot >= 0 && sv->cond_bit < 0) {
        fc_emit(fc, is_inc ? OP_INC_REG : OP_DEC_REG, (uint16_t)sv->slot, (uint16_t)rv, 0);
      } else {
        int gid = (sv && sv->gid >= 0) ? sv->gid : vm_find_global(fc->vm, name);
        if (gid >= 0) {
          int gm = vm_add_gl_mut(fc->vm, gid, rv, name);
          fc_emit_imm(fc, is_inc ? OP_INC_GLOBAL : OP_DEC_GLOBAL, 0, gm);
        } else {
          char msg[256];
          snprintf(msg, sizeof(msg),
                   "I don't know a name '%s' here. Define it first, for example: remember %s as 0",
                   name, name);
          int mi = vm_add_str_const(fc->vm, msg);
          fc_emit_imm(fc, OP_FAIL_MSG, 0, mi);
        }
      }
    } else {
      ScopeVar *sv = fc_find_var(fc, name);
      if (sv) {
        if (sv->cond_bit >= 0) {
          int mg = vm_add_maybe_gl(fc->vm, sv->slot, sv->gid, sv->cond_bit, name);
          fc_emit_imm(fc, OP_SET_MAYBE_GLOBAL, (uint16_t)rv, mg);
        } else if (sv->slot >= 0) {
          fc_emit(fc, OP_MOV, (uint16_t)sv->slot, (uint16_t)rv, 0);
        } else {
          fc_emit(fc, OP_SET_GLOBAL, (uint16_t)sv->gid, (uint16_t)rv, 0);
        }
      } else {
        GlDecl *gl = fc_find_gl(fc, name);
        if (gl && fc->fn_id != 0) {
          if (gl->cond_bit < 0) {
            int ni = vm_add_str_const(fc->vm, name);
            fc_emit(fc, OP_SET_GLOBAL_DECL, (uint16_t)gl->gid, (uint16_t)rv, (uint16_t)ni);
          } else {
            int slot = fc_alloc_var(fc);
            fc_push_var(fc, name, slot, gl->cond_bit, gl->gid, -1);
            int mg = vm_add_maybe_gl(fc->vm, slot, gl->gid, gl->cond_bit, name);
            fc_emit_imm(fc, OP_SET_MAYBE_GLOBAL, (uint16_t)rv, mg);
          }
        } else {
          fc_emit_define(fc, name, rv);
        }
      }
    }
    fc->cur_temp = saved_t;
    break;
  }

  case AST_INDEX_MUTATION: {
    int saved_t = fc->cur_temp;
    int rc = n->as.index_mutation.target_expr
                 ? fc_compile_expr(fc, n->as.index_mutation.target_expr, -1)
                 : fc_compile_var_read(fc, n->as.index_mutation.arr_name, -1);
    int rk = fc_compile_expr(fc, n->as.index_mutation.index_expr, -1);
    int rv = fc_compile_expr(fc, n->as.index_mutation.val_expr, -1);
    fc->cur_line = n->line;
    if (n->as.index_mutation.op == ENLNG_TOKEN_INC_BY ||
        n->as.index_mutation.op == ENLNG_TOKEN_DEC_BY) {
      int rcur = fc_alloc_temp(fc);
      fc_emit(fc, OP_INDEX_GET, (uint16_t)rcur, (uint16_t)rc, (uint16_t)rk);
      fc_emit(fc, n->as.index_mutation.op == ENLNG_TOKEN_INC_BY ? OP_ADD : OP_SUB,
              (uint16_t)rcur, (uint16_t)rcur, (uint16_t)rv);
      rv = rcur;
    }
    fc_emit(fc, OP_INDEX_SET, (uint16_t)rc, (uint16_t)rk, (uint16_t)rv);
    fc->cur_temp = saved_t;
    break;
  }

  case AST_GLOBAL: {
    for (int i = 0; i < n->as.global_stmt.count; i++) {
      const char *name = n->as.global_stmt.names[i];
      int gid = vm_intern_global(fc->vm, name);
      if (fc->scope_depth == 0) {
        fc_add_gl(fc, name, gid, -1);
      } else {
        int cb = fc->next_cond_bit++;
        fc_add_gl(fc, name, gid, cb);
        fc_emit(fc, OP_ENABLE_GLOBAL, (uint16_t)cb, 0, 0);
      }
    }
    break;
  }

  case AST_FAIL: {
    int saved_t = fc->cur_temp;
    int rm = fc_compile_expr(fc, n->as.fail_stmt.message, -1);
    fc->cur_line = n->line;
    fc_emit(fc, OP_FAIL, (uint16_t)rm, 0, 0);
    fc->cur_temp = saved_t;
    break;
  }

  case AST_TRY: {
    int td_id = vm_add_try_desc(fc->vm);
    fc_emit_imm(fc, OP_TRY_PUSH, 0, td_id);

    int saved_var_top = fc->cur_var_top;
    int saved_nactive = fc->nvars;
    int saved_try_depth = fc->try_depth++;
    int saved_sorted_depth = fc->sorted_depth;

    fc->scope_depth++;
    for (int i = 0; i < n->as.try_stmt.body_count; i++)
      fc_compile_stmt(fc, n->as.try_stmt.body[i]);

    VMTryDesc *td = &fc->vm->try_descs[td_id];
    td->clear_from = saved_var_top;
    td->clear_count = fc->cur_var_top - saved_var_top;
    td->sorted_sp = saved_sorted_depth;
    td->nrestore = 0;
    for (int i = fc->nvars - 1; i >= saved_nactive; i--) {
      if (fc->vars[i].gid >= 0 && fc->vars[i].save_reg >= 0 && td->nrestore < 16) {
        td->restore_gids[td->nrestore] = fc->vars[i].gid;
        td->restore_regs[td->nrestore] = fc->vars[i].save_reg;
        td->nrestore++;
      }
    }

    fc_emit_unwind_vars(fc, saved_nactive, saved_var_top);
    fc->nvars = saved_nactive;
    fc->cur_var_top = saved_var_top;
    fc->scope_depth--;
    fc->try_depth = saved_try_depth;

    fc_emit_imm(fc, OP_TRY_POP, 0, 1);
    int jend = fc_emit_imm(fc, OP_JMP, 0, 0);

    int handler_ip = fc->fn->code_len;
    int err_reg = fc_alloc_var(fc);
    td = &fc->vm->try_descs[td_id];
    td->handler_ip = handler_ip;
    td->err_reg = err_reg;

    fc->scope_depth++;
    int h_saved_nactive = fc->nvars;
    int h_saved_var_top = saved_var_top;
    int gid = -1;
    if (fc_is_mirrored_global(fc, n->as.try_stmt.err_name, &gid)) {
      int save_reg = fc_alloc_var(fc);
      fc_emit_imm(fc, OP_GET_GLOBAL_RAW, (uint16_t)save_reg, gid);
      fc_push_var(fc, n->as.try_stmt.err_name, -1, -1, gid, save_reg);
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)gid, (uint16_t)err_reg, 0);
    } else {
      fc_push_var(fc, n->as.try_stmt.err_name, err_reg, -1, -1, -1);
    }
    for (int i = 0; i < n->as.try_stmt.handler_count; i++)
      fc_compile_stmt(fc, n->as.try_stmt.handler[i]);
    fc_emit_unwind_vars(fc, h_saved_nactive, h_saved_var_top);
    fc->nvars = h_saved_nactive;
    fc->cur_var_top = h_saved_var_top;
    fc->scope_depth--;

    fc_patch_jmp(fc, jend, fc->fn->code_len);
    break;
  }

  case AST_WHEN: {
    int saved_t = fc->cur_temp;
    int rc = fc_compile_expr(fc, n->as.when_stmt.condition, -1);
    fc->cur_line = n->line;
    int jfalse = fc_emit_imm(fc, OP_JMP_IF_FALSE, (uint16_t)rc, 0);
    fc->cur_temp = saved_t;
    fc_compile_block(fc, n->as.when_stmt.then_body, n->as.when_stmt.then_count);
    if (n->as.when_stmt.else_count > 0) {
      int jend = fc_emit_imm(fc, OP_JMP, 0, 0);
      fc_patch_jmp(fc, jfalse, fc->fn->code_len);
      fc_compile_block(fc, n->as.when_stmt.else_body, n->as.when_stmt.else_count);
      fc_patch_jmp(fc, jend, fc->fn->code_len);
    } else {
      fc_patch_jmp(fc, jfalse, fc->fn->code_len);
    }
    fc->cur_temp = saved_t;
    break;
  }

  case AST_FOR_RANGE: {
    int saved_var_top = fc->cur_var_top;
    int saved_nactive = fc->nvars;
    int saved_t = fc->cur_temp;

    int r_base = fc_alloc_var(fc);
    int r_end = fc_alloc_var(fc);
    int r_step = fc_alloc_var(fc);
    int r_var = fc_alloc_var(fc);

    fc_compile_expr(fc, n->as.for_range.start_expr, r_base);
    fc_compile_expr(fc, n->as.for_range.end_expr, r_end);
    if (n->as.for_range.step_expr)
      fc_compile_expr(fc, n->as.for_range.step_expr, r_step);
    else
      fc_emit_imm(fc, OP_LOAD_INT, (uint16_t)r_step, 1);
    fc->cur_temp = saved_t;

    fc->cur_line = n->line;
    int init_ip = fc_emit_imm(fc, OP_FOR_RANGE_INIT, (uint16_t)r_base, 0);

    LoopCtx *lp = fc_push_loop(fc);
    lp->break_var_top = saved_var_top;
    lp->break_nactive = saved_nactive;

    fc->scope_depth++;
    int gid = -1;
    if (fc_is_mirrored_global(fc, n->as.for_range.var_name, &gid)) {
      int save_reg = fc_alloc_var(fc);
      fc_emit_imm(fc, OP_GET_GLOBAL_RAW, (uint16_t)save_reg, gid);
      fc_push_var(fc, n->as.for_range.var_name, -1, -1, gid, save_reg);
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)gid, (uint16_t)r_var, 0);
    } else {
      fc_push_var(fc, n->as.for_range.var_name, r_var, -1, -1, -1);
    }

    int body_var_top = fc->cur_var_top;
    int body_nactive = fc->nvars;
    lp->cont_var_top = body_var_top;
    lp->cont_nactive = body_nactive;

    int body_start = fc->fn->code_len;
    if (gid >= 0)
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)gid, (uint16_t)r_var, 0);

    for (int i = 0; i < n->as.for_range.body_count; i++)
      fc_compile_stmt(fc, n->as.for_range.body[i]);

    fc_emit_unwind_vars(fc, body_nactive, body_var_top);
    fc->nvars = body_nactive;
    fc->cur_var_top = body_var_top;

    int cont_ip = fc->fn->code_len;
    fc->cur_line = n->line;
    int step_ip = fc_emit_imm(fc, OP_FOR_RANGE_STEP, (uint16_t)r_base, 0);
    fc_patch_jmp(fc, step_ip, body_start);

    int exit_ip = fc->fn->code_len;
    fc_patch_jmp(fc, init_ip, exit_ip);
    fc_emit_unwind_vars(fc, saved_nactive, saved_var_top);
    int after_ip = fc->fn->code_len;
    fc_pop_loop(fc, after_ip, cont_ip);

    fc->nvars = saved_nactive;
    fc->cur_var_top = saved_var_top;
    fc->scope_depth--;
    break;
  }

  case AST_FOR_PAIR: {
    int saved_var_top = fc->cur_var_top;
    int saved_nactive = fc->nvars;
    int saved_t = fc->cur_temp;

    int r_list = fc_alloc_var(fc);
    int r_lim = fc_alloc_var(fc);
    int r_idx = fc_alloc_var(fc);
    int r_tmp = fc_alloc_temp(fc);
    int r_src = fc_compile_var_read(fc, n->as.for_pair.list_name, r_list);
    if (r_src != r_list)
      fc_emit(fc, OP_MOV, (uint16_t)r_list, (uint16_t)r_src, 0);
    fc->cur_line = n->line;
    fc_emit(fc, OP_COUNT_OF, (uint16_t)r_lim, (uint16_t)r_list, 0);
    fc_emit(fc, OP_SUB_SMALL, (uint16_t)r_lim, (uint16_t)r_lim, 1);
    fc_emit_imm(fc, OP_LOAD_INT, (uint16_t)r_idx, 0);
    fc->cur_temp = saved_t;

    int loop_top = fc->fn->code_len;
    fc_emit(fc, OP_LT, (uint16_t)r_tmp, (uint16_t)r_idx, (uint16_t)r_lim);
    int jexit = fc_emit_imm(fc, OP_JMP_IF_FALSE, (uint16_t)r_tmp, 0);
    fc->cur_temp = saved_t;

    LoopCtx *lp = fc_push_loop(fc);
    lp->break_var_top = saved_var_top;
    lp->break_nactive = saved_nactive;

    fc->scope_depth++;
    int body_var_top = fc->cur_var_top;
    int body_nactive = fc->nvars;
    lp->cont_var_top = body_var_top;
    lp->cont_nactive = body_nactive;

    int r_pleft = fc_alloc_var(fc);
    int r_pright = fc_alloc_var(fc);
    int r_pi = fc_alloc_var(fc);
    int r_plist = fc_alloc_var(fc);
    int r_idx1 = fc_alloc_temp(fc);

    fc_emit(fc, OP_LIST_GET_RAW, (uint16_t)r_pleft, (uint16_t)r_list, (uint16_t)r_idx);
    fc_emit(fc, OP_ADD_SMALL, (uint16_t)r_idx1, (uint16_t)r_idx, 1);
    fc_emit(fc, OP_LIST_GET_RAW, (uint16_t)r_pright, (uint16_t)r_list, (uint16_t)r_idx1);
    fc_emit(fc, OP_MOV, (uint16_t)r_pi, (uint16_t)r_idx, 0);
    fc_emit(fc, OP_MOV, (uint16_t)r_plist, (uint16_t)r_list, 0);
    fc->cur_temp = saved_t;

    fc_push_var(fc, "pair_left", r_pleft, -1, -1, -1);
    fc_push_var(fc, "pair_right", r_pright, -1, -1, -1);
    fc_push_var(fc, "\x01pair_i", r_pi, -1, -1, -1);
    fc_push_var(fc, "\x01pair_list", r_plist, -1, -1, -1);

    int g_pl = vm_find_global(fc->vm, "pair_left");
    int g_pr = vm_find_global(fc->vm, "pair_right");
    if (fc->fn_id == 0 && g_pl >= 0 && fc->vm->global_read_by_func[g_pl]) {
      int sv = fc_alloc_var(fc);
      fc_emit_imm(fc, OP_GET_GLOBAL_RAW, (uint16_t)sv, g_pl);
      fc_push_var(fc, "pair_left", r_pleft, -1, g_pl, sv);
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)g_pl, (uint16_t)r_pleft, 0);
    }
    if (fc->fn_id == 0 && g_pr >= 0 && fc->vm->global_read_by_func[g_pr]) {
      int sv = fc_alloc_var(fc);
      fc_emit_imm(fc, OP_GET_GLOBAL_RAW, (uint16_t)sv, g_pr);
      fc_push_var(fc, "pair_right", r_pright, -1, g_pr, sv);
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)g_pr, (uint16_t)r_pright, 0);
    }

    for (int i = 0; i < n->as.for_pair.body_count; i++)
      fc_compile_stmt(fc, n->as.for_pair.body[i]);

    fc_emit_unwind_vars(fc, body_nactive, body_var_top);
    fc->nvars = body_nactive;
    fc->cur_var_top = body_var_top;

    int cont_ip = fc->fn->code_len;
    fc_emit(fc, OP_INC_ONE, (uint16_t)r_idx, 0, 0);
    fc_emit(fc, OP_GC_CHECK, 0, 0, 0);
    int jback = fc_emit_imm(fc, OP_JMP, 0, 0);
    fc_patch_jmp(fc, jback, loop_top);

    int exit_ip = fc->fn->code_len;
    fc_patch_jmp(fc, jexit, exit_ip);
    fc_emit_unwind_vars(fc, saved_nactive, saved_var_top);
    int after_ip = fc->fn->code_len;
    fc_pop_loop(fc, after_ip, cont_ip);

    fc->nvars = saved_nactive;
    fc->cur_var_top = saved_var_top;
    fc->scope_depth--;
    break;
  }

  case AST_FOR_EACH: {
    int saved_var_top = fc->cur_var_top;
    int saved_nactive = fc->nvars;
    int saved_t = fc->cur_temp;

    int r_coll = fc_alloc_var(fc);
    int r_idx = fc_alloc_var(fc);

    int r_src = n->as.for_each.list_expr
                    ? fc_compile_expr(fc, n->as.for_each.list_expr, -1)
                    : fc_compile_var_read(fc, n->as.for_each.list_name, -1);
    fc->cur_line = n->line;
    fc_emit(fc, OP_EACH_INIT, (uint16_t)r_coll, (uint16_t)r_src, 0);
    fc_emit_imm(fc, OP_LOAD_INT, (uint16_t)r_idx, 0);
    fc->cur_temp = saved_t;

    int loop_top = fc->fn->code_len;
    int r_pair = fc_alloc_temps(fc, 2);
    fc->cur_line = n->line;
    fc_emit(fc, OP_EACH_NEXT, (uint16_t)r_pair, (uint16_t)r_coll, (uint16_t)r_idx);
    int jexit = fc_emit_imm(fc, OP_JMP_IF_FALSE, (uint16_t)r_pair, 0);

    LoopCtx *lp = fc_push_loop(fc);
    lp->break_var_top = saved_var_top;
    lp->break_nactive = saved_nactive;

    fc->scope_depth++;
    int body_var_top = fc->cur_var_top;
    int body_nactive = fc->nvars;
    lp->cont_var_top = body_var_top;
    lp->cont_nactive = body_nactive;

    int r_item = fc_alloc_var(fc);
    fc_emit(fc, OP_MOV, (uint16_t)r_item, (uint16_t)(r_pair + 1), 0);
    fc->cur_temp = saved_t;
    fc_emit_define(fc, n->as.for_each.item_name, r_item);

    for (int i = 0; i < n->as.for_each.body_count; i++)
      fc_compile_stmt(fc, n->as.for_each.body[i]);

    fc_emit_unwind_vars(fc, body_nactive, body_var_top);
    fc->nvars = body_nactive;
    fc->cur_var_top = body_var_top;

    int cont_ip = fc->fn->code_len;
    fc_emit(fc, OP_GC_CHECK, 0, 0, 0);
    int jback = fc_emit_imm(fc, OP_JMP, 0, 0);
    fc_patch_jmp(fc, jback, loop_top);

    int exit_ip = fc->fn->code_len;
    fc_patch_jmp(fc, jexit, exit_ip);
    fc_emit_unwind_vars(fc, saved_nactive, saved_var_top);
    int after_ip = fc->fn->code_len;
    fc_pop_loop(fc, after_ip, cont_ip);

    fc->nvars = saved_nactive;
    fc->cur_var_top = saved_var_top;
    fc->scope_depth--;
    break;
  }

  case AST_REPEAT_WHILE: {
    int saved_t = fc->cur_temp;
    int loop_top = fc->fn->code_len;
    int rc = fc_compile_expr(fc, n->as.repeat_loop.condition, -1);
    fc->cur_line = n->line;
    int jexit = fc_emit_imm(fc, OP_JMP_IF_FALSE, (uint16_t)rc, 0);
    fc->cur_temp = saved_t;

    LoopCtx *lp = fc_push_loop(fc);
    (void)lp;
    fc_compile_block(fc, n->as.repeat_loop.body, n->as.repeat_loop.body_count);
    int cont_ip = fc->fn->code_len;
    fc_emit(fc, OP_GC_CHECK, 0, 0, 0);
    int jback = fc_emit_imm(fc, OP_JMP, 0, 0);
    fc_patch_jmp(fc, jback, loop_top);

    int exit_ip = fc->fn->code_len;
    fc_patch_jmp(fc, jexit, exit_ip);
    fc_pop_loop(fc, exit_ip, cont_ip);
    break;
  }

  case AST_REPEAT_UNTIL: {
    if (vm_is_sorted_cond(n->as.repeat_loop.condition)) {
      fc_emit(fc, OP_SORTED_PUSH, 0, 0, 0);
      fc->sorted_depth++;
      int loop_top = fc->fn->code_len;
      int jexit = fc_emit_imm(fc, OP_SORTED_LOOP_TOP, 0, 0);

      LoopCtx *lp = fc_push_loop(fc);
      lp->sorted_depth = fc->sorted_depth;
      fc_compile_block(fc, n->as.repeat_loop.body, n->as.repeat_loop.body_count);
      int cont_ip = fc->fn->code_len;
      fc_emit(fc, OP_GC_CHECK, 0, 0, 0);
      int jback = fc_emit_imm(fc, OP_JMP, 0, 0);
      fc_patch_jmp(fc, jback, loop_top);

      int exit_ip = fc->fn->code_len;
      fc_patch_jmp(fc, jexit, exit_ip);
      fc_emit(fc, OP_SORTED_POP, 0, 0, 0);
      int after_ip = fc->fn->code_len;
      /* On break out of repeat until sorted, sorted_depth was already popped to lp->sorted_depth - 1?
         Wait: lp->sorted_depth is fc->sorted_depth (inside sorted), so break pops 0 here and jumps to exit_ip (which runs OP_SORTED_POP)! */
      fc_pop_loop(fc, exit_ip, cont_ip);
      (void)after_ip;
      fc->sorted_depth--;
    } else {
      int saved_t = fc->cur_temp;
      int loop_top = fc->fn->code_len;
      int rc = fc_compile_expr(fc, n->as.repeat_loop.condition, -1);
      fc->cur_line = n->line;
      int jexit = fc_emit_imm(fc, OP_JMP_IF_TRUE, (uint16_t)rc, 0);
      fc->cur_temp = saved_t;

      LoopCtx *lp = fc_push_loop(fc);
      (void)lp;
      fc_compile_block(fc, n->as.repeat_loop.body, n->as.repeat_loop.body_count);
      int cont_ip = fc->fn->code_len;
      fc_emit(fc, OP_GC_CHECK, 0, 0, 0);
      int jback = fc_emit_imm(fc, OP_JMP, 0, 0);
      fc_patch_jmp(fc, jback, loop_top);

      int exit_ip = fc->fn->code_len;
      fc_patch_jmp(fc, jexit, exit_ip);
      fc_pop_loop(fc, exit_ip, cont_ip);
    }
    break;
  }

  case AST_REPEAT_TIMES: {
    int saved_var_top = fc->cur_var_top;
    int saved_nactive = fc->nvars;
    int saved_t = fc->cur_temp;

    int r_lim = fc_alloc_var(fc);
    int r_idx = fc_alloc_var(fc);
    fc_compile_expr(fc, n->as.repeat_times.count_expr, r_lim);
    fc->cur_line = n->line;
    fc_emit(fc, OP_TO_INT, (uint16_t)r_lim, (uint16_t)r_lim, 0);
    fc_emit_imm(fc, OP_LOAD_INT, (uint16_t)r_idx, 0);
    fc->cur_temp = saved_t;

    int loop_top = fc->fn->code_len;
    int r_cond = fc_alloc_temp(fc);
    fc_emit(fc, OP_LT, (uint16_t)r_cond, (uint16_t)r_idx, (uint16_t)r_lim);
    int jexit = fc_emit_imm(fc, OP_JMP_IF_FALSE, (uint16_t)r_cond, 0);
    fc->cur_temp = saved_t;

    LoopCtx *lp = fc_push_loop(fc);
    lp->break_var_top = saved_var_top;
    lp->break_nactive = saved_nactive;
    lp->cont_var_top = fc->cur_var_top;
    lp->cont_nactive = fc->nvars;

    fc_compile_block(fc, n->as.repeat_times.body, n->as.repeat_times.body_count);
    int cont_ip = fc->fn->code_len;
    fc_emit(fc, OP_INC_ONE, (uint16_t)r_idx, 0, 0);
    fc_emit(fc, OP_GC_CHECK, 0, 0, 0);
    int jback = fc_emit_imm(fc, OP_JMP, 0, 0);
    fc_patch_jmp(fc, jback, loop_top);

    int exit_ip = fc->fn->code_len;
    fc_patch_jmp(fc, jexit, exit_ip);
    fc_emit_unwind_vars(fc, saved_nactive, saved_var_top);
    int after_ip = fc->fn->code_len;
    fc_pop_loop(fc, after_ip, cont_ip);

    fc->nvars = saved_nactive;
    fc->cur_var_top = saved_var_top;
    break;
  }

  case AST_GIVE: {
    int saved_t = fc->cur_temp;
    int rv = -1;
    if (n->as.give_stmt.expr)
      rv = fc_compile_expr(fc, n->as.give_stmt.expr, -1);
    fc->cur_line = n->line;
    if (fc->try_depth > 0)
      fc_emit_imm(fc, OP_TRY_POP, 0, fc->try_depth);
    if (fc->fn_id == 0) {
      fc_emit_unwind_vars(fc, 0, 0);
      fc_emit(fc, OP_HALT, 0, 0, 0);
    } else if (rv >= 0) {
      fc_emit(fc, OP_RETURN, (uint16_t)rv, 0, 0);
    } else {
      fc_emit(fc, OP_RETURN_NULL, 0, 0, 0);
    }
    fc->cur_temp = saved_t;
    break;
  }

  case AST_STOP: {
    if (fc->nloops > 0) {
      LoopCtx *lp = &fc->loops[fc->nloops - 1];
      fc_emit_unwind_vars(fc, lp->break_nactive, lp->break_var_top);
      if (fc->try_depth > lp->try_depth)
        fc_emit_imm(fc, OP_TRY_POP, 0, fc->try_depth - lp->try_depth);
      for (int s = fc->sorted_depth; s > lp->sorted_depth; s--)
        fc_emit(fc, OP_SORTED_POP, 0, 0, 0);
      int j = fc_emit_imm(fc, OP_JMP, 0, 0);
      loop_add_break(lp, j);
    }
    break;
  }

  case AST_SKIP: {
    if (fc->nloops > 0) {
      LoopCtx *lp = &fc->loops[fc->nloops - 1];
      fc_emit_unwind_vars(fc, lp->cont_nactive, lp->cont_var_top);
      if (fc->try_depth > lp->try_depth)
        fc_emit_imm(fc, OP_TRY_POP, 0, fc->try_depth - lp->try_depth);
      for (int s = fc->sorted_depth; s > lp->sorted_depth; s--)
        fc_emit(fc, OP_SORTED_POP, 0, 0, 0);
      int j = fc_emit_imm(fc, OP_JMP, 0, 0);
      loop_add_cont(lp, j);
    }
    break;
  }

  case AST_SWAP: {
    if (n->as.swap_stmt.is_pair) {
      ScopeVar *vi = fc_find_var(fc, "\x01pair_i");
      ScopeVar *vl = fc_find_var(fc, "pair_left");
      ScopeVar *vlst = fc_find_var(fc, "\x01pair_list");
      if (!vi || !vl || !vlst || vi->slot < 0 || vlst->slot < 0) {
        int mi = vm_add_str_const(fc->vm, "'swap pair' only works inside: for each pair in <list>:");
        fc_emit_imm(fc, OP_FAIL_MSG, 0, mi);
      } else {
        int pd = vm_add_pair_desc(fc->vm, vi->slot, vl->slot, vlst->slot);
        fc_emit_imm(fc, OP_SWAP_PAIR, 0, pd);
      }
      break;
    }
    ASTNode *l = n->as.swap_stmt.left, *r = n->as.swap_stmt.right;
    if (l->type == AST_EXPR_INDEX && r->type == AST_EXPR_INDEX &&
        l->as.index_expr.arr_name && r->as.index_expr.arr_name &&
        strcmp(l->as.index_expr.arr_name, r->as.index_expr.arr_name) == 0) {
      int saved_t = fc->cur_temp;
      int rc = fc_compile_var_read(fc, l->as.index_expr.arr_name, -1);
      int ra = fc_compile_expr(fc, l->as.index_expr.index_expr, -1);
      int rb = fc_compile_expr(fc, r->as.index_expr.index_expr, -1);
      fc->cur_line = n->line;
      fc_emit(fc, OP_LIST_SWAP, (uint16_t)rc, (uint16_t)ra, (uint16_t)rb);
      fc->cur_temp = saved_t;
      break;
    }
    int saved_t = fc->cur_temp;
    int rlv = fc_alloc_temp(fc);
    fc_compile_expr(fc, l, rlv);
    int rrv = fc_alloc_temp(fc);
    fc_compile_expr(fc, r, rrv);
    fc_emit_lvalue_assign(fc, l, rrv, n->line);
    fc_emit_lvalue_assign(fc, r, rlv, n->line);
    fc->cur_temp = saved_t;
    break;
  }

  case AST_REVERSE_STMT: {
    const char *tname = n->as.reverse_stmt.target_name;
    ScopeVar *sv = fc_find_var(fc, tname);
    if (!sv) {
      char msg[256];
      snprintf(msg, sizeof(msg), "I don't know a name '%s' here.", tname);
      int mi = vm_add_str_const(fc->vm, msg);
      fc_emit_imm(fc, OP_FAIL_MSG, 0, mi);
    } else if (sv->slot >= 0) {
      fc_emit(fc, OP_REVERSE_VAL, (uint16_t)sv->slot, (uint16_t)sv->slot, 0);
    } else {
      int rt = fc_alloc_temp(fc);
      int vd = vm_add_var_desc(fc->vm, sv->gid, -1, -1, false, tname);
      fc_emit_imm(fc, OP_GET_GLOBAL, (uint16_t)rt, vd);
      fc_emit(fc, OP_REVERSE_VAL, (uint16_t)rt, (uint16_t)rt, 0);
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)sv->gid, (uint16_t)rt, 0);
      fc->cur_temp--;
    }
    break;
  }

  case AST_ARRANGE_STMT: {
    int saved_t = fc->cur_temp;
    int ridx = fc_compile_expr(fc, n->as.arrange_stmt.indices_expr, -1);
    fc->cur_line = n->line;
    const char *tname = n->as.arrange_stmt.target_name;
    ScopeVar *sv = fc_find_var(fc, tname);
    if (!sv) {
      char msg[256];
      snprintf(msg, sizeof(msg), "I don't know a name '%s' here.", tname);
      int mi = vm_add_str_const(fc->vm, msg);
      fc_emit_imm(fc, OP_FAIL_MSG, 0, mi);
    } else if (sv->slot >= 0) {
      fc_emit(fc, OP_ARRANGE_VAL, (uint16_t)sv->slot, (uint16_t)ridx, 0);
    } else {
      int rt = fc_alloc_temp(fc);
      int vd = vm_add_var_desc(fc->vm, sv->gid, -1, -1, false, tname);
      fc_emit_imm(fc, OP_GET_GLOBAL, (uint16_t)rt, vd);
      fc_emit(fc, OP_ARRANGE_VAL, (uint16_t)rt, (uint16_t)ridx, 0);
      fc_emit(fc, OP_SET_GLOBAL, (uint16_t)sv->gid, (uint16_t)rt, 0);
    }
    fc->cur_temp = saved_t;
    break;
  }

  case AST_SORT: {
    const char *tname = n->as.sort_stmt.target_name;
    ScopeVar *sv = fc_find_var(fc, tname);
    if (!sv) {
      char msg[256];
      snprintf(msg, sizeof(msg), "I don't know a name '%s' here.", tname);
      int mi = vm_add_str_const(fc->vm, msg);
      fc_emit_imm(fc, OP_FAIL_MSG, 0, mi);
    } else if (sv->slot >= 0) {
      fc_emit(fc, OP_LIST_SORT, (uint16_t)sv->slot, n->as.sort_stmt.descending ? 1 : 0, 0);
    } else {
      int rt = fc_alloc_temp(fc);
      int vd = vm_add_var_desc(fc->vm, sv->gid, -1, -1, false, tname);
      fc_emit_imm(fc, OP_GET_GLOBAL, (uint16_t)rt, vd);
      fc_emit(fc, OP_LIST_SORT, (uint16_t)rt, n->as.sort_stmt.descending ? 1 : 0, 0);
      fc->cur_temp--;
    }
    break;
  }

  case AST_SHOW: {
    int saved_t = fc->cur_temp;
    for (int i = 0; i < n->as.show_stmt.count; i++) {
      int rv = fc_compile_expr(fc, n->as.show_stmt.items[i], -1);
      fc->cur_line = n->line;
      fc_emit(fc, OP_PRINT, (uint16_t)rv, (i < n->as.show_stmt.count - 1) ? 1 : 0, 0);
      fc->cur_temp = saved_t;
    }
    fc->cur_line = n->line;
    fc_emit(fc, OP_PRINT_NL, 0, 0, 0);
    break;
  }

  case AST_ASK: {
    int saved_t = fc->cur_temp;
    int r = fc_alloc_temp(fc);
    int pi = vm_add_str_const(fc->vm, n->as.ask_stmt.prompt ? n->as.ask_stmt.prompt : "");
    fc_emit_imm(fc, OP_ASK, (uint16_t)r, pi);
    fc_emit_define(fc, n->as.ask_stmt.var_name, r);
    fc->cur_temp = saved_t;
    break;
  }

  case AST_EXPR_STMT: {
    int saved_t = fc->cur_temp;
    fc_compile_expr(fc, n->as.expr_stmt.expr, -1);
    fc->cur_temp = saved_t;
    break;
  }

  case AST_DEFER: {
    int jskip = fc_emit_imm(fc, OP_JMP, 0, 0);
    int handler_ip = fc->fn->code_len;
    fc_compile_block(fc, n->as.defer_stmt.body, n->as.defer_stmt.body_count);
    fc_emit(fc, OP_DEFER_END, 0, 0, 0);
    fc_patch_jmp(fc, jskip, fc->fn->code_len);
    fc_emit_imm(fc, OP_DEFER_PUSH, 0, handler_ip);
    break;
  }

  default:
    break;
  }
}

static inline uint16_t vm_reloc_reg(uint16_t r, int voff) {
  return (r & VM_TEMP_BIT) ? (uint16_t)(voff + (r & ~VM_TEMP_BIT)) : r;
}

static void vm_compile_func(VM *vm, int fn_id, ASTNode *ast_fn) {
  FnComp fc;
  memset(&fc, 0, sizeof(fc));
  fc.vm = vm;
  fc.fn_id = fn_id;
  fc.fn = &vm->funcs[fn_id];

  int call_start = vm->ncall_descs;
  int gl_mut_start = vm->ngl_muts;

  if (fn_id == 0) {
    ASTNode *p = vm->prog;
    fc.cur_line = 1;
    for (int i = 0; i < p->as.program.count; i++) {
      ASTNode *s = p->as.program.statements[i];
      if (!s || s->type == AST_FUNCTION)
        continue;
      fc_compile_stmt(&fc, s);
    }
    fc_emit(&fc, OP_HALT, 0, 0, 0);
  } else if (ast_fn && ast_fn->as.func_def.is_ffi) {
    fc.cur_line = ast_fn->line;
    fc_emit(&fc, OP_RETURN_NULL, 0, 0, 0);
  } else {
    fc.cur_line = ast_fn->line;
    int pc = ast_fn->as.func_def.param_count;
    for (int i = 0; i < pc; i++) {
      int slot = fc_alloc_var(&fc);
      fc_push_var(&fc, ast_fn->as.func_def.params[i], slot, -1, -1, -1);
    }
    int count = ast_fn->as.func_def.body_count;
    for (int b = 0; b < count; b++) {
      ASTNode *s = ast_fn->as.func_def.body[b];
      if (b == count - 1 && s && s->type == AST_EXPR_STMT) {
        fc.cur_line = s->line;
        int rv = fc_compile_expr(&fc, s->as.expr_stmt.expr, -1);
        fc.cur_line = s->line;
        fc_emit(&fc, OP_RETURN, (uint16_t)rv, 0, 0);
        goto done_fn;
      }
      fc_compile_stmt(&fc, s);
    }
    fc_emit(&fc, OP_RETURN_NULL, 0, 0, 0);
  }

done_fn:
  fc.fn->nvar_slots = fc.max_var_top;
  fc.fn->nregs = fc.max_var_top + fc.max_temp;
  if (fc.fn->nregs < fc.fn->param_count)
    fc.fn->nregs = fc.fn->param_count;
  if (fc.fn->nregs == 0)
    fc.fn->nregs = 1;

  int voff = fc.fn->nvar_slots;
  for (int ip = 0; ip < fc.fn->code_len; ip++) {
    VMInsn *in = &fc.fn->code[ip];
    switch (in->op) {
    case OP_NOP:
    case OP_HALT:
    case OP_JMP:
    case OP_GC_CHECK:
    case OP_SORTED_PUSH:
    case OP_SORTED_LOOP_TOP:
    case OP_SORTED_POP:
    case OP_RETURN_NULL:
    case OP_DEFER_PUSH:
    case OP_DEFER_END:
    case OP_PRINT_NL:
    case OP_TRY_PUSH:
    case OP_TRY_POP:
    case OP_FAIL_MSG:
    case OP_FAIL_UNDEF:
    case OP_FAIL_NOFUNC:
    case OP_FAIL_ARITY:
    case OP_INC_GLOBAL:
    case OP_DEC_GLOBAL:
    case OP_ENABLE_GLOBAL:
    case OP_SWAP_PAIR:
      break;
    case OP_SET_GLOBAL:
    case OP_SET_GLOBAL_DECL:
      in->u.r.b = vm_reloc_reg(in->u.r.b, voff);
      break;
    case OP_LOAD_CONST:
    case OP_LOAD_INT:
    case OP_LOAD_NULL:
    case OP_LOAD_TRUE:
    case OP_LOAD_FALSE:
    case OP_LOAD_FUNC:
    case OP_LOAD_BUILTIN:
    case OP_CLEAR_SLOTS:
    case OP_GET_GLOBAL:
    case OP_GET_GLOBAL_RAW:
    case OP_GET_LOCAL_OR_GL:
    case OP_SET_MAYBE_GLOBAL:
    case OP_INC_ONE:
    case OP_JMP_IF_FALSE:
    case OP_JMP_IF_TRUE:
    case OP_FOR_RANGE_INIT:
    case OP_FOR_RANGE_STEP:
    case OP_CALL_VAL:
    case OP_CALL_GLOBAL_BI:
    case OP_RETURN:
    case OP_LIST_EMPTY:
    case OP_LIST_SORT:
    case OP_MAP_EMPTY:
    case OP_PRINT:
    case OP_ASK:
    case OP_FAIL:
      in->a = vm_reloc_reg(in->a, voff);
      break;
    case OP_CLOSURE:
    case OP_CALL_DIRECT:
    case OP_CALL_BUILTIN:
      in->a = vm_reloc_reg(in->a, voff);
      in->u.r.c = vm_reloc_reg(in->u.r.c, voff);
      break;
    case OP_MAP_SET_KEY:
      in->a = vm_reloc_reg(in->a, voff);
      in->u.r.c = vm_reloc_reg(in->u.r.c, voff);
      break;
    case OP_MOV:
    case OP_FREEZE:
    case OP_INC_REG:
    case OP_DEC_REG:
    case OP_NEG:
    case OP_NOT:
    case OP_TO_BOOL:
    case OP_TO_INT:
    case OP_ADD_SMALL:
    case OP_SUB_SMALL:
    case OP_LT_SMALL:
    case OP_LTE_SMALL:
    case OP_GT_SMALL:
    case OP_GTE_SMALL:
    case OP_EQ_SMALL:
    case OP_NEQ_SMALL:
    case OP_LIST_MAKE:
    case OP_LIST_PUSH:
    case OP_MAP_GET_STR:
    case OP_EACH_INIT:
    case OP_COUNT_OF:
    case OP_REPLACE:
    case OP_TRIM:
    case OP_TO_UPPER:
    case OP_TO_LOWER:
    case OP_SUM:
    case OP_AVG:
    case OP_MAX:
    case OP_MIN:
    case OP_REVERSE_VAL:
    case OP_ARRANGE_VAL:
      in->a = vm_reloc_reg(in->a, voff);
      in->u.r.b = vm_reloc_reg(in->u.r.b, voff);
      break;
    default:
      in->a = vm_reloc_reg(in->a, voff);
      in->u.r.b = vm_reloc_reg(in->u.r.b, voff);
      in->u.r.c = vm_reloc_reg(in->u.r.c, voff);
      break;
    }
  }
  for (int i = call_start; i < vm->ncall_descs; i++) {
    if (vm->call_descs[i].fn_reg >= 0)
      vm->call_descs[i].fn_reg = (int)vm_reloc_reg((uint16_t)vm->call_descs[i].fn_reg, voff);
    if (vm->call_descs[i].argc > 0)
      vm->call_descs[i].arg_base = (int)vm_reloc_reg((uint16_t)vm->call_descs[i].arg_base, voff);
  }
  for (int i = gl_mut_start; i < vm->ngl_muts; i++) {
    vm->gl_muts[i].val_reg = (int)vm_reloc_reg((uint16_t)vm->gl_muts[i].val_reg, voff);
  }

  free(fc.vars);
  free(fc.gls);
  free(fc.loops);
}

static void vm_compile_program(VM *vm, ASTNode *prog) {
  vm->prog = prog;
  int nfn = 1;
  for (int i = 0; i < prog->as.program.count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (s && s->type == AST_FUNCTION)
      nfn++;
  }
  vm->funcs = (VMFunc *)calloc((size_t)nfn, sizeof(VMFunc));
  vm->nfuncs = nfn;
  vm->capfuncs = nfn;

  vm->funcs[0].name = "<main>";
  vm->funcs[0].shown = "<main>";
  vm->funcs[0].vararg_idx = -1;
  vm->funcs[0].kwarg_idx = -1;

  ASTNode **fn_asts = (ASTNode **)calloc((size_t)nfn, sizeof(ASTNode *));
  int fi = 1;
  for (int i = 0; i < prog->as.program.count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (s && s->type == AST_FUNCTION) {
      fn_asts[fi] = s;
      VMFunc *f = &vm->funcs[fi];
      f->name = s->as.func_def.name;
      f->shown = s->as.func_def.shown ? s->as.func_def.shown : s->as.func_def.name;
      f->param_count = s->as.func_def.param_count;
      f->hidden_count = s->as.func_def.hidden_count;
      f->own_count = f->param_count - f->hidden_count;
      f->min_count = s->as.func_def.min_count;
      f->has_defaults = s->as.func_def.has_defaults;
      f->vararg_idx = s->as.func_def.vararg_idx;
      f->kwarg_idx = s->as.func_def.kwarg_idx;
      f->line = s->line;
      f->is_ffi = s->as.func_def.is_ffi;
      f->ffi_lib = s->as.func_def.ffi_lib;
      f->ffi_sym = s->as.func_def.ffi_sym;
      f->ffi_arg_types = s->as.func_def.ffi_arg_types;
      f->ffi_ret_type = s->as.func_def.ffi_ret_type;
      fi++;
    }
  }
  vm_build_func_ht(vm);

  /* Pre-scan top-level and function bodies for global variable table */
  for (int i = 0; i < prog->as.program.count; i++) {
    ASTNode *s = prog->as.program.statements[i];
    if (s && s->type != AST_FUNCTION)
      prescan_stmt(vm, s, false);
  }
  for (int i = 1; i < nfn; i++) {
    ASTNode *f = fn_asts[i];
    if (!f->as.func_def.is_ffi)
      prescan_block(vm, f->as.func_def.body, f->as.func_def.body_count, true);
  }

  /* Compile <main> and all functions */
  vm_compile_func(vm, 0, NULL);
  for (int i = 1; i < nfn; i++)
    vm_compile_func(vm, i, fn_asts[i]);

  free(fn_asts);
}

/* =====================================================================
 *   BYTECODE EXECUTION ENGINE
 * ===================================================================== */

static void vm_ensure_stack(VM *vm, int needed) {
  if (needed <= vm->stack_cap)
    return;
  int nc = vm->stack_cap ? vm->stack_cap : VM_INIT_STACK;
  while (nc < needed)
    nc *= 2;
  vm->stack = (EnlngVal *)realloc(vm->stack, sizeof(EnlngVal) * (size_t)nc);
  vm->stack_cap = nc;
}

static void vm_finish_try_unwind(VM *vm, VMTryEntry te, const char *msg) {
  for (int i = vm->fp; i > te.fp; i--) {
    vm->frames[i].defer_mode = 0;
    vm->frames[i].defer_ret = vm_uninit();
  }
  vm->fp = te.fp;
  vm->sp = te.sp;
  VMFrame *frame = &vm->frames[vm->fp];
  frame->sorted_sp = te.sorted_sp;
  frame->sorted_ptr = te.sorted_sp > 0 ? &frame->sorted_flags[te.sorted_sp - 1] : NULL;
  EnlngVal *regs = vm->stack + frame->base;
  VMTryDesc *td = &vm->try_descs[te.try_desc_id];
  for (int i = 0; i < td->nrestore; i++) {
    vm->globals[td->restore_gids[i]] = regs[td->restore_regs[i]];
  }
  for (int i = 0; i < te.clear_count; i++) {
    regs[te.clear_from + i] = vm_uninit();
  }
  regs[te.err_reg] = enlng_make_string(msg ? msg : "error");
  enlng_trace_restore(te.trace_depth);
  frame->ip = te.handler_ip;
}

static bool vm_unwind_try(VM *vm, const char *msg) {
  if (vm->try_sp <= vm->try_base)
    return false;
  VMTryEntry te = vm->try_stack[--vm->try_sp];
  while (vm->unwind_sp > 0 && vm->unwind_stack[vm->unwind_sp - 1].active_fp > te.fp)
    vm->unwind_sp--;
  if (vm->defer_sp > te.defer_sp) {
    VMDeferEntry de = vm->defer_stack[--vm->defer_sp];
    while (vm->fp > de.fp) {
      vm->frames[vm->fp].defer_mode = 0;
      vm->frames[vm->fp].defer_ret = vm_uninit();
      vm->fp--;
      enlng_trace_pop();
    }
    if (vm->unwind_sp < ENLNG_MAX_TRY) {
      VMUnwindEntry *uw = &vm->unwind_stack[vm->unwind_sp++];
      uw->te = te;
      snprintf(uw->msg, sizeof(uw->msg), "%s", msg ? msg : "error");
      uw->active_fp = de.fp;
    }
    VMFrame *df = &vm->frames[vm->fp];
    vm->sp = df->base + vm->funcs[df->fn_id].nregs;
    df->ip = de.handler_ip;
    return true;
  }
  vm_finish_try_unwind(vm, te, msg);
  return true;
}

/* Execute starting at current vm->frames[vm->fp] down to entry_fp. */
static void vm_exec(VM *vm, int entry_fp) {
  int saved_try_base = vm->try_base;
  vm->try_base = vm->try_sp;

  if (enlng_try_stack.eg_depth >= ENLNG_MAX_TRY) {
    vm_set_err(vm, vm->cur_line, "Too many 'try' blocks inside each other.");
    vm->try_base = saved_try_base;
    return;
  }
  int jb_idx = enlng_try_stack.eg_depth++;
  EnlngRootFrame * volatile saved_roots = enlng_native_roots;

  if (setjmp(enlng_try_stack.eg_jb[jb_idx]) != 0) {
    enlng_native_roots = saved_roots;
    if (!vm_unwind_try(vm, enlng_try_stack.eg_msg)) {
      enlng_try_stack.eg_depth = jb_idx;
      vm->try_base = saved_try_base;
      if (jb_idx > 0) {
        longjmp(enlng_try_stack.eg_jb[jb_idx - 1], 1);
      }
      vm_set_err(vm, vm->cur_line, "%s", enlng_try_stack.eg_msg);
      return;
    }
  }

  VMFrame *frame = &vm->frames[vm->fp];
  VMFunc *fn = &vm->funcs[frame->fn_id];
  VMInsn *code = fn->code;
  int *lines = fn->lines;
  EnlngVal *regs = vm->stack + frame->base;
  EnlngVal *consts = vm->consts;
  EnlngVal *globals = vm->globals;
  int ip = frame->ip;

#define VM_RELOAD_FRAME() do { \
  frame = &vm->frames[vm->fp]; \
  fn = &vm->funcs[frame->fn_id]; \
  code = fn->code; \
  lines = fn->lines; \
  regs = vm->stack + frame->base; \
  ip = frame->ip; \
} while (0)

#define VM_SAVE_IP() do { \
  vm->cur_line = lines[ip]; \
  frame->ip = ip; \
  enlng_trace_set_line(lines[ip]); \
} while (0)

#define VM_FAIL_FMT(...) do { \
  char msg_[512]; \
  snprintf(msg_, sizeof(msg_), __VA_ARGS__); \
  snprintf(enlng_try_stack.eg_type, sizeof(enlng_try_stack.eg_type), "RuntimeError"); \
  enlng_trace_set_line(lines[ip]); \
  if (enlng_trace_stack.depth > 0) \
    enlng_trace_format(enlng_last_trace, sizeof(enlng_last_trace)); \
  else \
    enlng_last_trace[0] = '\0'; \
  if (vm_unwind_try(vm, msg_)) { \
    VM_RELOAD_FRAME(); \
    DISPATCH_CUR(); \
  } \
  enlng_try_stack.eg_depth = jb_idx; \
  vm->try_base = saved_try_base; \
  if (jb_idx > 0) { \
    snprintf(enlng_try_stack.eg_msg, sizeof(enlng_try_stack.eg_msg), "%s", msg_); \
    longjmp(enlng_try_stack.eg_jb[jb_idx - 1], 1); \
  } \
  vm_set_err(vm, lines[ip], "%s", msg_); \
  return; \
} while (0)

#if defined(__GNUC__) || defined(__clang__)
#define VM_USE_COMPUTED_GOTO 1
  static void *const dispatch_tbl[OP_COUNT] = {
    [OP_NOP] = __extension__ &&L_OP_NOP,
    [OP_HALT] = __extension__ &&L_OP_HALT,
    [OP_MOV] = __extension__ &&L_OP_MOV,
    [OP_LOAD_CONST] = __extension__ &&L_OP_LOAD_CONST,
    [OP_LOAD_INT] = __extension__ &&L_OP_LOAD_INT,
    [OP_LOAD_NULL] = __extension__ &&L_OP_LOAD_NULL,
    [OP_LOAD_TRUE] = __extension__ &&L_OP_LOAD_TRUE,
    [OP_LOAD_FALSE] = __extension__ &&L_OP_LOAD_FALSE,
    [OP_LOAD_FUNC] = __extension__ &&L_OP_LOAD_FUNC,
    [OP_LOAD_BUILTIN] = __extension__ &&L_OP_LOAD_BUILTIN,
    [OP_CLOSURE] = __extension__ &&L_OP_CLOSURE,
    [OP_CLEAR_SLOTS] = __extension__ &&L_OP_CLEAR_SLOTS,
    [OP_GET_GLOBAL] = __extension__ &&L_OP_GET_GLOBAL,
    [OP_GET_GLOBAL_RAW] = __extension__ &&L_OP_GET_GLOBAL_RAW,
    [OP_GET_LOCAL_OR_GL] = __extension__ &&L_OP_GET_LOCAL_OR_GL,
    [OP_SET_GLOBAL] = __extension__ &&L_OP_SET_GLOBAL,
    [OP_SET_GLOBAL_DECL] = __extension__ &&L_OP_SET_GLOBAL_DECL,
    [OP_SET_MAYBE_GLOBAL] = __extension__ &&L_OP_SET_MAYBE_GLOBAL,
    [OP_ENABLE_GLOBAL] = __extension__ &&L_OP_ENABLE_GLOBAL,
    [OP_FREEZE] = __extension__ &&L_OP_FREEZE,
    [OP_ADD] = __extension__ &&L_OP_ADD,
    [OP_SUB] = __extension__ &&L_OP_SUB,
    [OP_MUL] = __extension__ &&L_OP_MUL,
    [OP_DIV] = __extension__ &&L_OP_DIV,
    [OP_MOD] = __extension__ &&L_OP_MOD,
    [OP_ADD_SMALL] = __extension__ &&L_OP_ADD_SMALL,
    [OP_SUB_SMALL] = __extension__ &&L_OP_SUB_SMALL,
    [OP_INC_REG] = __extension__ &&L_OP_INC_REG,
    [OP_DEC_REG] = __extension__ &&L_OP_DEC_REG,
    [OP_INC_ONE] = __extension__ &&L_OP_INC_ONE,
    [OP_INC_GLOBAL] = __extension__ &&L_OP_INC_GLOBAL,
    [OP_DEC_GLOBAL] = __extension__ &&L_OP_DEC_GLOBAL,
    [OP_NEG] = __extension__ &&L_OP_NEG,
    [OP_NOT] = __extension__ &&L_OP_NOT,
    [OP_TO_BOOL] = __extension__ &&L_OP_TO_BOOL,
    [OP_TO_INT] = __extension__ &&L_OP_TO_INT,
    [OP_EQ] = __extension__ &&L_OP_EQ,
    [OP_NEQ] = __extension__ &&L_OP_NEQ,
    [OP_LT] = __extension__ &&L_OP_LT,
    [OP_LTE] = __extension__ &&L_OP_LTE,
    [OP_GT] = __extension__ &&L_OP_GT,
    [OP_GTE] = __extension__ &&L_OP_GTE,
    [OP_LT_SMALL] = __extension__ &&L_OP_LT_SMALL,
    [OP_LTE_SMALL] = __extension__ &&L_OP_LTE_SMALL,
    [OP_GT_SMALL] = __extension__ &&L_OP_GT_SMALL,
    [OP_GTE_SMALL] = __extension__ &&L_OP_GTE_SMALL,
    [OP_EQ_SMALL] = __extension__ &&L_OP_EQ_SMALL,
    [OP_NEQ_SMALL] = __extension__ &&L_OP_NEQ_SMALL,
    [OP_JMP] = __extension__ &&L_OP_JMP,
    [OP_JMP_IF_FALSE] = __extension__ &&L_OP_JMP_IF_FALSE,
    [OP_JMP_IF_TRUE] = __extension__ &&L_OP_JMP_IF_TRUE,
    [OP_GC_CHECK] = __extension__ &&L_OP_GC_CHECK,
    [OP_FOR_RANGE_INIT] = __extension__ &&L_OP_FOR_RANGE_INIT,
    [OP_FOR_RANGE_STEP] = __extension__ &&L_OP_FOR_RANGE_STEP,
    [OP_SORTED_PUSH] = __extension__ &&L_OP_SORTED_PUSH,
    [OP_SORTED_LOOP_TOP] = __extension__ &&L_OP_SORTED_LOOP_TOP,
    [OP_SORTED_POP] = __extension__ &&L_OP_SORTED_POP,
    [OP_CALL_DIRECT] = __extension__ &&L_OP_CALL_DIRECT,
    [OP_CALL_BUILTIN] = __extension__ &&L_OP_CALL_BUILTIN,
    [OP_CALL_VAL] = __extension__ &&L_OP_CALL_VAL,
    [OP_CALL_GLOBAL_BI] = __extension__ &&L_OP_CALL_GLOBAL_BI,
    [OP_RETURN] = __extension__ &&L_OP_RETURN,
    [OP_RETURN_NULL] = __extension__ &&L_OP_RETURN_NULL,
    [OP_DEFER_PUSH] = __extension__ &&L_OP_DEFER_PUSH,
    [OP_DEFER_END] = __extension__ &&L_OP_DEFER_END,
    [OP_LIST_MAKE] = __extension__ &&L_OP_LIST_MAKE,
    [OP_LIST_EMPTY] = __extension__ &&L_OP_LIST_EMPTY,
    [OP_LIST_PUSH] = __extension__ &&L_OP_LIST_PUSH,
    [OP_LIST_SWAP] = __extension__ &&L_OP_LIST_SWAP,
    [OP_LIST_SORT] = __extension__ &&L_OP_LIST_SORT,
    [OP_LIST_GET_RAW] = __extension__ &&L_OP_LIST_GET_RAW,
    [OP_MAP_EMPTY] = __extension__ &&L_OP_MAP_EMPTY,
    [OP_MAP_SET_KEY] = __extension__ &&L_OP_MAP_SET_KEY,
    [OP_MAP_GET_STR] = __extension__ &&L_OP_MAP_GET_STR,
    [OP_INDEX_GET] = __extension__ &&L_OP_INDEX_GET,
    [OP_INDEX_SET] = __extension__ &&L_OP_INDEX_SET,
    [OP_EACH_INIT] = __extension__ &&L_OP_EACH_INIT,
    [OP_EACH_NEXT] = __extension__ &&L_OP_EACH_NEXT,
    [OP_COUNT_OF] = __extension__ &&L_OP_COUNT_OF,
    [OP_COUNT_IN] = __extension__ &&L_OP_COUNT_IN,
    [OP_SPLIT] = __extension__ &&L_OP_SPLIT,
    [OP_JOIN] = __extension__ &&L_OP_JOIN,
    [OP_FIND] = __extension__ &&L_OP_FIND,
    [OP_REPLACE] = __extension__ &&L_OP_REPLACE,
    [OP_TRIM] = __extension__ &&L_OP_TRIM,
    [OP_TO_UPPER] = __extension__ &&L_OP_TO_UPPER,
    [OP_TO_LOWER] = __extension__ &&L_OP_TO_LOWER,
    [OP_SUM] = __extension__ &&L_OP_SUM,
    [OP_AVG] = __extension__ &&L_OP_AVG,
    [OP_MAX] = __extension__ &&L_OP_MAX,
    [OP_MIN] = __extension__ &&L_OP_MIN,
    [OP_REVERSE_VAL] = __extension__ &&L_OP_REVERSE_VAL,
    [OP_ARRANGE_VAL] = __extension__ &&L_OP_ARRANGE_VAL,
    [OP_SWAP_PAIR] = __extension__ &&L_OP_SWAP_PAIR,
    [OP_PRINT] = __extension__ &&L_OP_PRINT,
    [OP_PRINT_NL] = __extension__ &&L_OP_PRINT_NL,
    [OP_ASK] = __extension__ &&L_OP_ASK,
    [OP_TRY_PUSH] = __extension__ &&L_OP_TRY_PUSH,
    [OP_TRY_POP] = __extension__ &&L_OP_TRY_POP,
    [OP_FAIL] = __extension__ &&L_OP_FAIL,
    [OP_FAIL_MSG] = __extension__ &&L_OP_FAIL_MSG,
    [OP_FAIL_UNDEF] = __extension__ &&L_OP_FAIL_UNDEF,
    [OP_FAIL_NOFUNC] = __extension__ &&L_OP_FAIL_NOFUNC,
    [OP_FAIL_ARITY] = __extension__ &&L_OP_FAIL_ARITY,
  };
#define DISPATCH_CUR() do { \
  if (__builtin_expect(enlng_gc_stress > 0, 0)) { VM_SAVE_IP(); vm_gc(vm); } \
  goto *dispatch_tbl[code[ip].op]; \
} while (0)
#define DISPATCH_NEXT() do { ip++; DISPATCH_CUR(); } while (0)
#define TARGET(name) L_##name:
#else
#define DISPATCH_CUR() continue
#define DISPATCH_NEXT() do { ip++; continue; } while (0)
#define TARGET(name) case name:
#endif

#if VM_USE_COMPUTED_GOTO
  DISPATCH_CUR();
#else
  for (;;) {
    if (enlng_gc_stress > 0) { VM_SAVE_IP(); vm_gc(vm); }
    switch (code[ip].op) {
#endif

  TARGET(OP_NOP)
    DISPATCH_NEXT();

  TARGET(OP_HALT)
    if (vm->defer_sp > frame->defer_base) {
      frame->defer_mode = 1;
      frame->defer_ret = enlng_make_null();
      ip = vm->defer_stack[--vm->defer_sp].handler_ip;
      DISPATCH_CUR();
    }
    enlng_try_stack.eg_depth = jb_idx;
    vm->try_base = saved_try_base;
    return;

  TARGET(OP_MOV) {
    EnlngVal mv = regs[code[ip].u.r.b];
    enlng_str_mark_shared(mv);
    regs[code[ip].a] = mv;
    DISPATCH_NEXT();
  }

  TARGET(OP_LOAD_CONST)
    regs[code[ip].a] = consts[code[ip].u.imm];
    DISPATCH_NEXT();

  TARGET(OP_LOAD_INT)
    regs[code[ip].a] = enlng_make_int((int64_t)code[ip].u.imm);
    DISPATCH_NEXT();

  TARGET(OP_LOAD_NULL)
    regs[code[ip].a] = enlng_make_null();
    DISPATCH_NEXT();

  TARGET(OP_LOAD_TRUE)
    regs[code[ip].a] = enlng_make_bool(true);
    DISPATCH_NEXT();

  TARGET(OP_LOAD_FALSE)
    regs[code[ip].a] = enlng_make_bool(false);
    DISPATCH_NEXT();

  TARGET(OP_LOAD_FUNC) {
    int fid = code[ip].u.imm;
    regs[code[ip].a] = enlng_make_func(vm->funcs[fid].name);
    DISPATCH_NEXT();
  }

  TARGET(OP_LOAD_BUILTIN) {
    int bid = code[ip].u.imm;
    regs[code[ip].a] = enlng_make_builtin_func(vm_bi_names[bid]);
    DISPATCH_NEXT();
  }

  TARGET(OP_CLOSURE) {
    VMLambdaDesc *ld = &vm->lambdas[code[ip].u.r.b];
    regs[code[ip].a] = enlng_make_closure(
        ld->name, ld->shown, false, ld->ncap,
        ld->ncap > 0 ? &regs[code[ip].u.r.c] : NULL);
    DISPATCH_NEXT();
  }

  TARGET(OP_CLEAR_SLOTS) {
    uint16_t base_s = code[ip].a;
    int32_t cnt = code[ip].u.imm;
    for (int32_t i = 0; i < cnt; i++)
      regs[base_s + i] = vm_uninit();
    DISPATCH_NEXT();
  }

  TARGET(OP_GET_GLOBAL) {
    VMVarDesc *vd = &vm->var_descs[code[ip].u.imm];
    EnlngVal v = globals[vd->gid];
    if (v.type != ENLNG_VAL_UNINIT) {
      enlng_str_mark_shared(v);
      regs[code[ip].a] = v;
      DISPATCH_NEXT();
    }
    if (vd->fn_id >= 1) {
      regs[code[ip].a] = enlng_make_func(vm->funcs[vd->fn_id].name);
      DISPATCH_NEXT();
    }
    if (vd->is_pi) {
      regs[code[ip].a] = enlng_make_float(3.14159265358979323846);
      DISPATCH_NEXT();
    }
    if (vd->bi_id >= 0) {
      regs[code[ip].a] = enlng_make_builtin_func(vm_bi_names[vd->bi_id]);
      DISPATCH_NEXT();
    }
    VM_FAIL_FMT("I don't know a name '%s' here. Define it first, for example: remember %s as 0",
                vd->name, vd->name);
  }

  TARGET(OP_GET_GLOBAL_RAW) {
    EnlngVal gv = globals[code[ip].u.imm];
    enlng_str_mark_shared(gv);
    regs[code[ip].a] = gv;
    DISPATCH_NEXT();
  }

  TARGET(OP_GET_LOCAL_OR_GL) {
    VMMaybeGlobal *mg = &vm->maybe_gls[code[ip].u.imm];
    EnlngVal v = regs[mg->slot];
    if (v.type != ENLNG_VAL_UNINIT) {
      enlng_str_mark_shared(v);
      regs[code[ip].a] = v;
      DISPATCH_NEXT();
    }
    v = globals[mg->gid];
    if (v.type != ENLNG_VAL_UNINIT) {
      enlng_str_mark_shared(v);
      regs[code[ip].a] = v;
      DISPATCH_NEXT();
    }
    VM_FAIL_FMT("I don't know a name '%s' here. Define it first, for example: remember %s as 0",
                mg->name, mg->name);
  }

  TARGET(OP_SET_GLOBAL) {
    EnlngVal sv = regs[code[ip].u.r.b];
    enlng_str_mark_shared(sv);
    globals[code[ip].a] = sv;
    DISPATCH_NEXT();
  }

  TARGET(OP_SET_GLOBAL_DECL) {
    uint16_t gid = code[ip].a;
    if (globals[gid].type == ENLNG_VAL_UNINIT) {
      const char *nm = consts[code[ip].u.r.c].as.s;
      VM_FAIL_FMT("There is no name '%s' at the top of the program to change. "
                  "Make it there first, for example: remember %s as 0", nm, nm);
    }
    EnlngVal sv = regs[code[ip].u.r.b];
    enlng_str_mark_shared(sv);
    globals[gid] = sv;
    DISPATCH_NEXT();
  }

  TARGET(OP_SET_MAYBE_GLOBAL) {
    VMMaybeGlobal *mg = &vm->maybe_gls[code[ip].u.imm];
    EnlngVal sv = regs[code[ip].a];
    enlng_str_mark_shared(sv);
    if (mg->cond_bit < 32 && (frame->global_mask & (1u << mg->cond_bit))) {
      if (globals[mg->gid].type == ENLNG_VAL_UNINIT) {
        VM_FAIL_FMT("There is no name '%s' at the top of the program to change. "
                    "Make it there first, for example: remember %s as 0", mg->name, mg->name);
      }
      globals[mg->gid] = sv;
    } else {
      regs[mg->slot] = sv;
    }
    DISPATCH_NEXT();
  }

  TARGET(OP_ENABLE_GLOBAL) {
    if (code[ip].a < 32)
      frame->global_mask |= (1u << code[ip].a);
    DISPATCH_NEXT();
  }

  TARGET(OP_FREEZE)
    VM_SAVE_IP();
    regs[code[ip].a] = enlng_freeze_val(regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_ADD) {
    EnlngVal l = regs[code[ip].u.r.b];
    EnlngVal r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      int64_t res;
      if (__builtin_expect(!__builtin_add_overflow(l.as.i, r.as.i, &res), 1)) {
        regs[code[ip].a] = enlng_make_int(res);
        DISPATCH_NEXT();
      }
    }
    VM_SAVE_IP();
    { EnlngVal _r = enlng_val_add_self(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = _r; }
    DISPATCH_NEXT();
  }

  TARGET(OP_SUB) {
    EnlngVal l = regs[code[ip].u.r.b];
    EnlngVal r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      int64_t res;
      if (__builtin_expect(!__builtin_sub_overflow(l.as.i, r.as.i, &res), 1)) {
        regs[code[ip].a] = enlng_make_int(res);
        DISPATCH_NEXT();
      }
    }
    VM_SAVE_IP();
    { EnlngVal _r = enlng_val_sub(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = _r; }
    DISPATCH_NEXT();
  }

  TARGET(OP_MUL) {
    EnlngVal l = regs[code[ip].u.r.b];
    EnlngVal r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      int64_t res;
      if (__builtin_expect(!__builtin_mul_overflow(l.as.i, r.as.i, &res), 1)) {
        regs[code[ip].a] = enlng_make_int(res);
        DISPATCH_NEXT();
      }
    }
    VM_SAVE_IP();
    { EnlngVal _r = enlng_val_mul(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = _r; }
    DISPATCH_NEXT();
  }

  TARGET(OP_DIV) {
    EnlngVal l = regs[code[ip].u.r.b];
    EnlngVal r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT &&
                         r.as.i != 0 && !(r.as.i == -1 && l.as.i == INT64_MIN), 1)) {
      regs[code[ip].a] = enlng_make_int(l.as.i / r.as.i);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { EnlngVal _r = enlng_val_div(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = _r; }
    DISPATCH_NEXT();
  }

  TARGET(OP_MOD) {
    EnlngVal l = regs[code[ip].u.r.b];
    EnlngVal r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT && r.as.i != 0, 1)) {
      regs[code[ip].a] = enlng_make_int(r.as.i == -1 ? 0 : l.as.i % r.as.i);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { EnlngVal _r = enlng_val_mod(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = _r; }
    DISPATCH_NEXT();
  }

  TARGET(OP_ADD_SMALL) {
    EnlngVal l = regs[code[ip].u.r.b];
    int64_t imm = (int64_t)code[ip].u.r.c;
    if (__builtin_expect(l.type == ENLNG_VAL_INT, 1)) {
      int64_t res;
      if (__builtin_expect(!__builtin_add_overflow(l.as.i, imm, &res), 1)) {
        regs[code[ip].a] = enlng_make_int(res);
        DISPATCH_NEXT();
      }
    }
    VM_SAVE_IP();
    { EnlngVal _r = enlng_val_add(l, enlng_make_int(imm)); VM_RELOAD_FRAME(); regs[code[ip].a] = _r; }
    DISPATCH_NEXT();
  }

  TARGET(OP_SUB_SMALL) {
    EnlngVal l = regs[code[ip].u.r.b];
    int64_t imm = (int64_t)code[ip].u.r.c;
    if (__builtin_expect(l.type == ENLNG_VAL_INT, 1)) {
      int64_t res;
      if (__builtin_expect(!__builtin_sub_overflow(l.as.i, imm, &res), 1)) {
        regs[code[ip].a] = enlng_make_int(res);
        DISPATCH_NEXT();
      }
    }
    VM_SAVE_IP();
    { EnlngVal _r = enlng_val_sub(l, enlng_make_int(imm)); VM_RELOAD_FRAME(); regs[code[ip].a] = _r; }
    DISPATCH_NEXT();
  }

  TARGET(OP_INC_REG) {
    EnlngVal l = regs[code[ip].a];
    EnlngVal r = regs[code[ip].u.r.b];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      int64_t res;
      if (__builtin_expect(!__builtin_add_overflow(l.as.i, r.as.i, &res), 1)) {
        regs[code[ip].a] = enlng_make_int(res);
        DISPATCH_NEXT();
      }
    }
    VM_SAVE_IP();
    regs[code[ip].a] = enlng_val_add_self(l, r);
    DISPATCH_NEXT();
  }

  TARGET(OP_DEC_REG) {
    EnlngVal l = regs[code[ip].a];
    EnlngVal r = regs[code[ip].u.r.b];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      int64_t res;
      if (__builtin_expect(!__builtin_sub_overflow(l.as.i, r.as.i, &res), 1)) {
        regs[code[ip].a] = enlng_make_int(res);
        DISPATCH_NEXT();
      }
    }
    VM_SAVE_IP();
    regs[code[ip].a] = enlng_val_sub(l, r);
    DISPATCH_NEXT();
  }

  TARGET(OP_INC_ONE) {
    regs[code[ip].a].as.i++;
    DISPATCH_NEXT();
  }

  TARGET(OP_INC_GLOBAL) {
    VMGlobalMutDesc *gm = &vm->gl_muts[code[ip].u.imm];
    EnlngVal cur = globals[gm->gid];
    if (cur.type == ENLNG_VAL_UNINIT) {
      VM_FAIL_FMT("I don't know a name '%s' here. Define it first, for example: remember %s as 0",
                  gm->name, gm->name);
    }
    EnlngVal rv = regs[gm->val_reg];
    if (__builtin_expect(cur.type == ENLNG_VAL_INT && rv.type == ENLNG_VAL_INT, 1)) {
      int64_t res;
      if (__builtin_expect(!__builtin_add_overflow(cur.as.i, rv.as.i, &res), 1)) {
        globals[gm->gid] = enlng_make_int(res);
        DISPATCH_NEXT();
      }
    }
    VM_SAVE_IP();
    globals[gm->gid] = enlng_val_add_self(cur, rv);
    DISPATCH_NEXT();
  }

  TARGET(OP_DEC_GLOBAL) {
    VMGlobalMutDesc *gm = &vm->gl_muts[code[ip].u.imm];
    EnlngVal cur = globals[gm->gid];
    if (cur.type == ENLNG_VAL_UNINIT) {
      VM_FAIL_FMT("I don't know a name '%s' here. Define it first, for example: remember %s as 0",
                  gm->name, gm->name);
    }
    EnlngVal rv = regs[gm->val_reg];
    if (__builtin_expect(cur.type == ENLNG_VAL_INT && rv.type == ENLNG_VAL_INT, 1)) {
      int64_t res;
      if (__builtin_expect(!__builtin_sub_overflow(cur.as.i, rv.as.i, &res), 1)) {
        globals[gm->gid] = enlng_make_int(res);
        DISPATCH_NEXT();
      }
    }
    VM_SAVE_IP();
    globals[gm->gid] = enlng_val_sub(cur, rv);
    DISPATCH_NEXT();
  }

  TARGET(OP_NEG) {
    EnlngVal v = regs[code[ip].u.r.b];
    if (__builtin_expect(v.type == ENLNG_VAL_INT && v.as.i != INT64_MIN, 1)) {
      regs[code[ip].a] = enlng_make_int(-v.as.i);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { EnlngVal _r = enlng_val_neg(v); VM_RELOAD_FRAME(); regs[code[ip].a] = _r; }
    DISPATCH_NEXT();
  }

  TARGET(OP_NOT)
    regs[code[ip].a] = enlng_make_bool(!enlng_is_truthy(regs[code[ip].u.r.b]));
    DISPATCH_NEXT();

  TARGET(OP_TO_BOOL)
    regs[code[ip].a] = enlng_make_bool(enlng_is_truthy(regs[code[ip].u.r.b]));
    DISPATCH_NEXT();

  TARGET(OP_TO_INT) {
    EnlngVal v = regs[code[ip].u.r.b];
    if (__builtin_expect(v.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = v;
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    regs[code[ip].a] = enlng_make_int(enlng_val_to_int(v));
    DISPATCH_NEXT();
  }

  TARGET(OP_EQ) {
    EnlngVal l = regs[code[ip].u.r.b], r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i == r.as.i);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _eq = enlng_vals_equal(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_eq); }
    DISPATCH_NEXT();
  }

  TARGET(OP_NEQ) {
    EnlngVal l = regs[code[ip].u.r.b], r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i != r.as.i);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _eq = !enlng_vals_equal(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_eq); }
    DISPATCH_NEXT();
  }

  TARGET(OP_LT) {
    EnlngVal l = regs[code[ip].u.r.b], r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i < r.as.i);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _lt = enlng_vals_lt(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_lt); }
    DISPATCH_NEXT();
  }

  TARGET(OP_LTE) {
    EnlngVal l = regs[code[ip].u.r.b], r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i <= r.as.i);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _le = enlng_vals_lte(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_le); }
    DISPATCH_NEXT();
  }

  TARGET(OP_GT) {
    EnlngVal l = regs[code[ip].u.r.b], r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i > r.as.i);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _gt = enlng_vals_gt(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_gt); }
    DISPATCH_NEXT();
  }

  TARGET(OP_GTE) {
    EnlngVal l = regs[code[ip].u.r.b], r = regs[code[ip].u.r.c];
    if (__builtin_expect(l.type == ENLNG_VAL_INT && r.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i >= r.as.i);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _ge = enlng_vals_gte(l, r); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_ge); }
    DISPATCH_NEXT();
  }

  TARGET(OP_LT_SMALL) {
    EnlngVal l = regs[code[ip].u.r.b];
    int64_t imm = (int64_t)code[ip].u.r.c;
    if (__builtin_expect(l.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i < imm);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _lt = enlng_vals_lt(l, enlng_make_int(imm)); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_lt); }
    DISPATCH_NEXT();
  }

  TARGET(OP_LTE_SMALL) {
    EnlngVal l = regs[code[ip].u.r.b];
    int64_t imm = (int64_t)code[ip].u.r.c;
    if (__builtin_expect(l.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i <= imm);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _le = enlng_vals_lte(l, enlng_make_int(imm)); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_le); }
    DISPATCH_NEXT();
  }

  TARGET(OP_GT_SMALL) {
    EnlngVal l = regs[code[ip].u.r.b];
    int64_t imm = (int64_t)code[ip].u.r.c;
    if (__builtin_expect(l.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i > imm);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _gt = enlng_vals_gt(l, enlng_make_int(imm)); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_gt); }
    DISPATCH_NEXT();
  }

  TARGET(OP_GTE_SMALL) {
    EnlngVal l = regs[code[ip].u.r.b];
    int64_t imm = (int64_t)code[ip].u.r.c;
    if (__builtin_expect(l.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i >= imm);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _ge = enlng_vals_gte(l, enlng_make_int(imm)); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_ge); }
    DISPATCH_NEXT();
  }

  TARGET(OP_EQ_SMALL) {
    EnlngVal l = regs[code[ip].u.r.b];
    int64_t imm = (int64_t)code[ip].u.r.c;
    if (__builtin_expect(l.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i == imm);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _eq = enlng_vals_equal(l, enlng_make_int(imm)); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_eq); }
    DISPATCH_NEXT();
  }

  TARGET(OP_NEQ_SMALL) {
    EnlngVal l = regs[code[ip].u.r.b];
    int64_t imm = (int64_t)code[ip].u.r.c;
    if (__builtin_expect(l.type == ENLNG_VAL_INT, 1)) {
      regs[code[ip].a] = enlng_make_bool(l.as.i != imm);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    { bool _eq = !enlng_vals_equal(l, enlng_make_int(imm)); VM_RELOAD_FRAME(); regs[code[ip].a] = enlng_make_bool(_eq); }
    DISPATCH_NEXT();
  }

  TARGET(OP_JMP)
    ip += code[ip].u.imm;
    DISPATCH_CUR();

  TARGET(OP_JMP_IF_FALSE)
    if (!enlng_is_truthy(regs[code[ip].a])) {
      ip += code[ip].u.imm;
      DISPATCH_CUR();
    }
    DISPATCH_NEXT();

  TARGET(OP_JMP_IF_TRUE)
    if (enlng_is_truthy(regs[code[ip].a])) {
      ip += code[ip].u.imm;
      DISPATCH_CUR();
    }
    DISPATCH_NEXT();

  TARGET(OP_GC_CHECK)
    enlng_gc_safepoint();
    if (__builtin_expect(enlng_gc_due(), 0)) {
      VM_SAVE_IP();
      vm_gc(vm);
    }
    if (__builtin_expect(enlng_sig_pending_mask != 0, 0)) {
      VM_SAVE_IP();
      enlng_sig_dispatch_pending();
    }
    DISPATCH_NEXT();

  TARGET(OP_FOR_RANGE_INIT) {
    uint16_t b = code[ip].a;
    int64_t idx, end, step;
    if (__builtin_expect(regs[b].type == ENLNG_VAL_INT &&
                         regs[b + 1].type == ENLNG_VAL_INT &&
                         regs[b + 2].type == ENLNG_VAL_INT, 1)) {
      idx = regs[b].as.i;
      end = regs[b + 1].as.i;
      step = regs[b + 2].as.i;
    } else {
      VM_SAVE_IP();
      idx = enlng_val_to_int(regs[b]);
      end = enlng_val_to_int(regs[b + 1]);
      step = enlng_val_to_int(regs[b + 2]);
      regs[b] = enlng_make_int(idx);
      regs[b + 1] = enlng_make_int(end);
      regs[b + 2] = enlng_make_int(step);
    }
    if (step == 0) {
      VM_FAIL_FMT("This loop would never end because the step is 0. Use a step such as 1, or -1 to count down.");
    }
    if (step > 0 ? (idx > end) : (idx < end)) {
      ip += code[ip].u.imm;
      DISPATCH_CUR();
    }
    regs[b + 3] = regs[b];
    DISPATCH_NEXT();
  }

  TARGET(OP_FOR_RANGE_STEP) {
    enlng_gc_safepoint();
    if (__builtin_expect(enlng_gc_due(), 0)) {
      VM_SAVE_IP();
      vm_gc(vm);
    }
    uint16_t b = code[ip].a;
    int64_t step = regs[b + 2].as.i;
    int64_t end = regs[b + 1].as.i;
    int64_t next = (int64_t)((uint64_t)regs[b].as.i + (uint64_t)step);
    if (step > 0 ? (next <= end) : (next >= end)) {
      regs[b].as.i = next;
      regs[b + 3] = regs[b];
      ip += code[ip].u.imm;
      DISPATCH_CUR();
    }
    DISPATCH_NEXT();
  }

  TARGET(OP_SORTED_PUSH)
    if (frame->sorted_sp < 16) {
      frame->sorted_flags[frame->sorted_sp] = false;
      frame->sorted_ptr = &frame->sorted_flags[frame->sorted_sp];
      frame->sorted_sp++;
    }
    DISPATCH_NEXT();

  TARGET(OP_SORTED_LOOP_TOP)
    if (frame->sorted_ptr && *frame->sorted_ptr) {
      ip += code[ip].u.imm;
      DISPATCH_CUR();
    }
    if (frame->sorted_ptr)
      *frame->sorted_ptr = true;
    DISPATCH_NEXT();

  TARGET(OP_SORTED_POP)
    if (frame->sorted_sp > 0) {
      frame->sorted_sp--;
      frame->sorted_ptr = frame->sorted_sp > 0 ? &frame->sorted_flags[frame->sorted_sp - 1] : NULL;
    }
    DISPATCH_NEXT();

  TARGET(OP_CALL_DIRECT) {
    enlng_gc_safepoint();
    if (__builtin_expect(enlng_gc_due(), 0)) {
      VM_SAVE_IP();
      vm_gc(vm);
    }
    uint16_t dst = code[ip].a;
    uint16_t callee_id = code[ip].u.r.b;
    uint16_t arg_base = code[ip].u.r.c;
    VMFunc *callee = &vm->funcs[callee_id];
    if (__builtin_expect(callee->is_ffi, 0)) {
      VM_SAVE_IP();
      regs[dst] = enlng_ffi_call(
          callee->ffi_lib, callee->ffi_sym, callee->own_count,
          callee->ffi_arg_types, callee->ffi_ret_type,
          callee->own_count > 0 ? &regs[arg_base] : NULL);
      DISPATCH_NEXT();
    }
    if (__builtin_expect(vm->fp + 1 >= INTERP_MAX_DEPTH, 0)) {
      VM_FAIL_FMT("'%s' called itself too many times (over %d levels deep). Check that it has a way to stop.",
                  callee->name, INTERP_MAX_DEPTH);
    }
    int new_base = frame->base + fn->nregs;
    int need_sp = new_base + callee->nregs;
    if (__builtin_expect(need_sp > vm->stack_cap, 0)) {
      vm_ensure_stack(vm, need_sp);
      regs = vm->stack + frame->base;
    }
    EnlngVal *c_regs = vm->stack + new_base;
    int own = (code[ip].flags & 1) ? callee->param_count : callee->own_count;
    for (int i = 0; i < own; i++) {
      EnlngVal av = regs[arg_base + i];
      enlng_str_mark_shared(av);
      c_regs[i] = av;
    }
    for (int i = own; i < callee->nregs; i++)
      c_regs[i] = vm_uninit();

    frame->ip = ip + 1;
    enlng_trace_set_line(lines[ip]);
    enlng_trace_push(callee->shown ? callee->shown : callee->name, callee->line);
    vm->fp++;
    VMFrame *nf = &vm->frames[vm->fp];
    nf->fn_id = callee_id;
    nf->base = new_base;
    nf->ret_reg = dst;
    nf->ip = 0;
    nf->sorted_ptr = NULL;
    nf->sorted_sp = 0;
    nf->ncap = 0;
    nf->global_mask = 0;
    nf->defer_base = vm->defer_sp;
    nf->defer_mode = 0;
    nf->defer_ret = vm_uninit();
    vm->sp = need_sp;

    frame = nf;
    fn = callee;
    code = fn->code;
    lines = fn->lines;
    regs = c_regs;
    ip = 0;
    DISPATCH_CUR();
  }

  TARGET(OP_CALL_BUILTIN) {
    VM_SAVE_IP();
    uint16_t dst = code[ip].a;
    uint16_t bid = code[ip].u.r.b;
    uint16_t arg_base = code[ip].u.r.c;
    regs[dst] = vm_call_builtin_id(bid, &regs[arg_base]);
    enlng_gc_safepoint();
    DISPATCH_NEXT();
  }

  TARGET(OP_CALL_VAL) {
    enlng_gc_safepoint();
    if (__builtin_expect(enlng_gc_due(), 0)) {
      VM_SAVE_IP();
      vm_gc(vm);
    }
    VMCallDesc *cd = &vm->call_descs[code[ip].u.imm];
    EnlngVal fv = regs[cd->fn_reg];
    if (fv.type != ENLNG_VAL_FUNC || !fv.as.fn) {
      if (cd->bi_id >= 0) {
        int need = vm_bi_arity[cd->bi_id];
        if (cd->argc != need) {
          VM_FAIL_FMT("'%s' needs %d input%s but was given %d.",
                      cd->name, need, need == 1 ? "" : "s", cd->argc);
        }
        VM_SAVE_IP();
        regs[code[ip].a] = vm_call_builtin_id(cd->bi_id, cd->argc > 0 ? &regs[cd->arg_base] : NULL);
        DISPATCH_NEXT();
      }
      VM_FAIL_FMT("'%s' is %s, not a function, so it cannot be called.", cd->name, enlng_kind(fv));
    }
    EnlngFunc *h = fv.as.fn;
    if (h->builtin) {
      int bid = vm_find_builtin(h->name);
      int need = bid >= 0 ? vm_bi_arity[bid] : enlng_builtin_arity(h->name);
      if (cd->argc != need) {
        VM_FAIL_FMT("'%s' needs %d input%s but was given %d.",
                    h->name, need, need == 1 ? "" : "s", cd->argc);
      }
      VM_SAVE_IP();
      regs[code[ip].a] = bid >= 0
          ? vm_call_builtin_id(bid, cd->argc > 0 ? &regs[cd->arg_base] : NULL)
          : enlng_call_builtin(h->name, cd->argc > 0 ? &regs[cd->arg_base] : NULL);
      DISPATCH_NEXT();
    }
    int callee_id = vm_find_func(vm, h->name);
    if (callee_id < 1) {
      VM_FAIL_FMT("I don't know a function called '%s'.", h->shown);
    }
    VMFunc *callee = &vm->funcs[callee_id];
    int own = callee->own_count;
    int va = callee->vararg_idx;
    int kwa = callee->kwarg_idx;
    int fixed = (va >= 0 && va < own) ? va : ((kwa >= 0 && kwa < own) ? kwa : own);
    int lo = callee->has_defaults ? callee->min_count : fixed;
    if (lo > fixed) lo = fixed;
    if (va >= 0) {
      if (cd->argc < lo)
        VM_FAIL_FMT("'%s' needs at least %d input%s but was given %d.", h->shown, lo, lo == 1 ? "" : "s", cd->argc);
    } else if (cd->argc < lo || cd->argc > fixed) {
      if (lo == fixed)
        VM_FAIL_FMT("'%s' needs %d input%s but was given %d.", h->shown, fixed, fixed == 1 ? "" : "s", cd->argc);
      else
        VM_FAIL_FMT("'%s' needs %d to %d inputs but was given %d.", h->shown, lo, fixed, cd->argc);
    }
    if (__builtin_expect(callee->is_ffi, 0)) {
      VM_SAVE_IP();
      regs[code[ip].a] = enlng_ffi_call(
          callee->ffi_lib, callee->ffi_sym, cd->argc,
          callee->ffi_arg_types, callee->ffi_ret_type,
          cd->argc > 0 ? &regs[cd->arg_base] : NULL);
      DISPATCH_NEXT();
    }
    if (vm->fp + 1 >= INTERP_MAX_DEPTH) {
      VM_FAIL_FMT("'%s' called itself too many times (over %d levels deep). Check that it has a way to stop.",
                  h->shown, INTERP_MAX_DEPTH);
    }
    int new_base = frame->base + fn->nregs;
    int need_sp = new_base + callee->nregs;
    if (need_sp > vm->stack_cap) {
      vm_ensure_stack(vm, need_sp);
      regs = vm->stack + frame->base;
    }
    EnlngVal *c_regs = vm->stack + new_base;
    for (int i = 0; i < own; i++) {
      if (i == va) {
        EnlngList *vl = enlng_list_create();
        for (int vi = va; vi < cd->argc; vi++)
          enlng_list_push(vl, regs[cd->arg_base + vi]);
        c_regs[i] = enlng_make_list(vl);
      } else if (i == kwa) {
        EnlngVal av = (i < cd->argc && regs[cd->arg_base + i].type == ENLNG_VAL_MAP)
                          ? regs[cd->arg_base + i]
                          : enlng_make_map(enlng_map_create());
        c_regs[i] = av;
      } else {
        EnlngVal av = i < cd->argc ? regs[cd->arg_base + i] : enlng_make_null();
        enlng_str_mark_shared(av);
        c_regs[i] = av;
      }
    }
    for (int c = 0; c < h->ncap && own + c < callee->nregs; c++)
      c_regs[own + c] = h->caps[c];
    for (int i = own + h->ncap; i < callee->nregs; i++)
      c_regs[i] = vm_uninit();

    frame->ip = ip + 1;
    enlng_trace_set_line(lines[ip]);
    enlng_trace_push(callee->shown ? callee->shown : callee->name, callee->line);
    vm->fp++;
    VMFrame *nf = &vm->frames[vm->fp];
    nf->fn_id = callee_id;
    nf->base = new_base;
    nf->ret_reg = code[ip].a;
    nf->ip = 0;
    nf->sorted_ptr = NULL;
    nf->sorted_sp = 0;
    nf->ncap = h->ncap;
    nf->global_mask = 0;
    nf->defer_base = vm->defer_sp;
    nf->defer_mode = 0;
    nf->defer_ret = vm_uninit();
    vm->sp = need_sp;

    frame = nf;
    fn = callee;
    code = fn->code;
    lines = fn->lines;
    regs = c_regs;
    ip = 0;
    DISPATCH_CUR();
  }

  TARGET(OP_CALL_GLOBAL_BI) {
    enlng_gc_safepoint();
    if (__builtin_expect(enlng_gc_due(), 0)) {
      VM_SAVE_IP();
      vm_gc(vm);
    }
    VMCallDesc *cd = &vm->call_descs[code[ip].u.imm];
    EnlngVal fv = vm_uninit();
    if (cd->fn_reg >= 0 && regs[cd->fn_reg].type != ENLNG_VAL_UNINIT)
      fv = regs[cd->fn_reg];
    else if (cd->gid >= 0)
      fv = globals[cd->gid];

    if (fv.type != ENLNG_VAL_UNINIT) {
      if (fv.type == ENLNG_VAL_FUNC && fv.as.fn) {
        EnlngFunc *h = fv.as.fn;
        if (h->builtin) {
          int bid = vm_find_builtin(h->name);
          int need = bid >= 0 ? vm_bi_arity[bid] : enlng_builtin_arity(h->name);
          if (cd->argc != need)
            VM_FAIL_FMT("'%s' needs %d input%s but was given %d.", h->name, need, need == 1 ? "" : "s", cd->argc);
          VM_SAVE_IP();
          regs[code[ip].a] = bid >= 0
              ? vm_call_builtin_id(bid, cd->argc > 0 ? &regs[cd->arg_base] : NULL)
              : enlng_call_builtin(h->name, cd->argc > 0 ? &regs[cd->arg_base] : NULL);
          DISPATCH_NEXT();
        }
        int callee_id = vm_find_func(vm, h->name);
        if (callee_id < 1)
          VM_FAIL_FMT("I don't know a function called '%s'.", h->shown);
        VMFunc *callee = &vm->funcs[callee_id];
        int own = callee->own_count;
        int va = callee->vararg_idx;
        int kwa = callee->kwarg_idx;
        int fixed = (va >= 0 && va < own) ? va : ((kwa >= 0 && kwa < own) ? kwa : own);
        int lo = callee->has_defaults ? callee->min_count : fixed;
        if (lo > fixed) lo = fixed;
        if (va >= 0) {
          if (cd->argc < lo)
            VM_FAIL_FMT("'%s' needs at least %d input%s but was given %d.", h->shown, lo, lo == 1 ? "" : "s", cd->argc);
        } else if (cd->argc < lo || cd->argc > fixed) {
          if (lo == fixed)
            VM_FAIL_FMT("'%s' needs %d input%s but was given %d.", h->shown, fixed, fixed == 1 ? "" : "s", cd->argc);
          else
            VM_FAIL_FMT("'%s' needs %d to %d inputs but was given %d.", h->shown, lo, fixed, cd->argc);
        }
        if (__builtin_expect(callee->is_ffi, 0)) {
          VM_SAVE_IP();
          regs[code[ip].a] = enlng_ffi_call(
              callee->ffi_lib, callee->ffi_sym, cd->argc,
              callee->ffi_arg_types, callee->ffi_ret_type,
              cd->argc > 0 ? &regs[cd->arg_base] : NULL);
          DISPATCH_NEXT();
        }
        if (vm->fp + 1 >= INTERP_MAX_DEPTH)
          VM_FAIL_FMT("'%s' called itself too many times (over %d levels deep). Check that it has a way to stop.",
                      h->shown, INTERP_MAX_DEPTH);
        int new_base = frame->base + fn->nregs;
        int need_sp = new_base + callee->nregs;
        if (need_sp > vm->stack_cap) {
          vm_ensure_stack(vm, need_sp);
          regs = vm->stack + frame->base;
        }
        EnlngVal *c_regs = vm->stack + new_base;
        for (int i = 0; i < own; i++) {
          if (i == va) {
            EnlngList *vl = enlng_list_create();
            for (int vi = va; vi < cd->argc; vi++)
              enlng_list_push(vl, regs[cd->arg_base + vi]);
            c_regs[i] = enlng_make_list(vl);
          } else if (i == kwa) {
            EnlngVal av = (i < cd->argc && regs[cd->arg_base + i].type == ENLNG_VAL_MAP)
                              ? regs[cd->arg_base + i]
                              : enlng_make_map(enlng_map_create());
            c_regs[i] = av;
          } else {
            EnlngVal av = i < cd->argc ? regs[cd->arg_base + i] : enlng_make_null();
            enlng_str_mark_shared(av);
            c_regs[i] = av;
          }
        }
        for (int c = 0; c < h->ncap && own + c < callee->nregs; c++)
          c_regs[own + c] = h->caps[c];
        for (int i = own + h->ncap; i < callee->nregs; i++)
          c_regs[i] = vm_uninit();

        frame->ip = ip + 1;
        enlng_trace_set_line(lines[ip]);
        enlng_trace_push(callee->shown ? callee->shown : callee->name, callee->line);
        vm->fp++;
        VMFrame *nf = &vm->frames[vm->fp];
        nf->fn_id = callee_id;
        nf->base = new_base;
        nf->ret_reg = code[ip].a;
        nf->ip = 0;
        nf->sorted_ptr = NULL;
        nf->sorted_sp = 0;
        nf->ncap = h->ncap;
        nf->global_mask = 0;
        nf->defer_base = vm->defer_sp;
        nf->defer_mode = 0;
        nf->defer_ret = vm_uninit();
        vm->sp = need_sp;

        frame = nf;
        fn = callee;
        code = fn->code;
        lines = fn->lines;
        regs = c_regs;
        ip = 0;
        DISPATCH_CUR();
      }
      if (cd->bi_id < 0)
        VM_FAIL_FMT("'%s' is %s, not a function, so it cannot be called.", cd->name, enlng_kind(fv));
    }
    if (cd->bi_id < 0) {
      VM_FAIL_FMT("I don't know a function called '%s'. Check the spelling, or define it with: action %s(...):",
                  cd->name, cd->name);
    }
    int need = vm_bi_arity[cd->bi_id];
    if (cd->argc != need)
      VM_FAIL_FMT("'%s' needs %d input%s but was given %d.", cd->name, need, need == 1 ? "" : "s", cd->argc);
    VM_SAVE_IP();
    regs[code[ip].a] = vm_call_builtin_id(cd->bi_id, cd->argc > 0 ? &regs[cd->arg_base] : NULL);
    DISPATCH_NEXT();
  }

  TARGET(OP_RETURN) {
    EnlngVal rv = regs[code[ip].a];
    if (vm->defer_sp > frame->defer_base) {
      frame->defer_mode = 1;
      frame->defer_ret = rv;
      ip = vm->defer_stack[--vm->defer_sp].handler_ip;
      DISPATCH_CUR();
    }
    if (vm->fp <= entry_fp) {
      vm->ret = rv;
      vm->sp = frame->base;
      enlng_try_stack.eg_depth = jb_idx;
      vm->try_base = saved_try_base;
      return;
    }
    int ret_reg = frame->ret_reg;
    enlng_trace_pop();
    vm->fp--;
    VM_RELOAD_FRAME();
    vm->sp = frame->base + fn->nregs;
    regs[ret_reg] = rv;
    DISPATCH_CUR();
  }

  TARGET(OP_RETURN_NULL) {
    EnlngVal rv = enlng_make_null();
    if (vm->defer_sp > frame->defer_base) {
      frame->defer_mode = 1;
      frame->defer_ret = rv;
      ip = vm->defer_stack[--vm->defer_sp].handler_ip;
      DISPATCH_CUR();
    }
    if (vm->fp <= entry_fp) {
      vm->ret = rv;
      vm->sp = frame->base;
      enlng_try_stack.eg_depth = jb_idx;
      vm->try_base = saved_try_base;
      return;
    }
    int ret_reg = frame->ret_reg;
    enlng_trace_pop();
    vm->fp--;
    VM_RELOAD_FRAME();
    vm->sp = frame->base + fn->nregs;
    regs[ret_reg] = rv;
    DISPATCH_CUR();
  }

  TARGET(OP_DEFER_PUSH) {
    if (vm->defer_sp >= vm->defer_cap) {
      int ncap = vm->defer_cap ? vm->defer_cap * 2 : 32;
      vm->defer_stack = (VMDeferEntry *)realloc(
          vm->defer_stack, sizeof(VMDeferEntry) * (size_t)ncap);
      vm->defer_cap = ncap;
    }
    vm->defer_stack[vm->defer_sp].fp = vm->fp;
    vm->defer_stack[vm->defer_sp].handler_ip = code[ip].u.imm;
    vm->defer_sp++;
    DISPATCH_NEXT();
  }

  TARGET(OP_DEFER_END) {
    if (frame->defer_mode == 1) {
      if (vm->defer_sp > frame->defer_base) {
        ip = vm->defer_stack[--vm->defer_sp].handler_ip;
        DISPATCH_CUR();
      }
      frame->defer_mode = 0;
      if (vm->fp == 0 && frame->fn_id == 0) {
        frame->defer_ret = vm_uninit();
        enlng_try_stack.eg_depth = jb_idx;
        vm->try_base = saved_try_base;
        return;
      }
      EnlngVal rv = frame->defer_ret;
      frame->defer_ret = vm_uninit();
      if (vm->fp <= entry_fp) {
        vm->ret = rv;
        vm->sp = frame->base;
        enlng_try_stack.eg_depth = jb_idx;
        vm->try_base = saved_try_base;
        return;
      }
      int ret_reg = frame->ret_reg;
      enlng_trace_pop();
      vm->fp--;
      VM_RELOAD_FRAME();
      vm->sp = frame->base + fn->nregs;
      regs[ret_reg] = rv;
      DISPATCH_CUR();
    }
    if (vm->unwind_sp > 0 &&
        vm->unwind_stack[vm->unwind_sp - 1].active_fp == vm->fp) {
      VMUnwindEntry *uw = &vm->unwind_stack[vm->unwind_sp - 1];
      if (vm->defer_sp > uw->te.defer_sp) {
        VMDeferEntry de = vm->defer_stack[--vm->defer_sp];
        while (vm->fp > de.fp) {
          vm->frames[vm->fp].defer_mode = 0;
          vm->frames[vm->fp].defer_ret = vm_uninit();
          vm->fp--;
          enlng_trace_pop();
        }
        uw->active_fp = de.fp;
        VM_RELOAD_FRAME();
        vm->sp = frame->base + fn->nregs;
        ip = de.handler_ip;
        DISPATCH_CUR();
      }
      VMUnwindEntry done = vm->unwind_stack[--vm->unwind_sp];
      vm_finish_try_unwind(vm, done.te, done.msg);
      VM_RELOAD_FRAME();
      DISPATCH_CUR();
    }
    DISPATCH_NEXT();
  }

  TARGET(OP_LIST_MAKE) {
    EnlngList *l = enlng_list_create();
    uint16_t b = code[ip].u.r.b;
    uint16_t cnt = code[ip].u.r.c;
    for (uint16_t i = 0; i < cnt; i++)
      enlng_list_push(l, regs[b + i]);
    regs[code[ip].a] = enlng_make_list(l);
    DISPATCH_NEXT();
  }

  TARGET(OP_LIST_EMPTY)
    regs[code[ip].a] = enlng_make_list(enlng_list_create());
    DISPATCH_NEXT();

  TARGET(OP_LIST_PUSH)
    enlng_list_push(regs[code[ip].a].as.l, regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_LIST_SWAP) {
    VM_SAVE_IP();
    int64_t idx_a = regs[code[ip].u.r.b].type == ENLNG_VAL_INT
                        ? regs[code[ip].u.r.b].as.i
                        : enlng_val_to_int(regs[code[ip].u.r.b]);
    int64_t idx_b = regs[code[ip].u.r.c].type == ENLNG_VAL_INT
                        ? regs[code[ip].u.r.c].as.i
                        : enlng_val_to_int(regs[code[ip].u.r.c]);
    enlng_list_swap(regs[code[ip].a], idx_a, idx_b);
    DISPATCH_NEXT();
  }

  TARGET(OP_LIST_SORT)
    VM_SAVE_IP();
    enlng_list_sort(regs[code[ip].a], code[ip].u.r.b != 0);
    DISPATCH_NEXT();

  TARGET(OP_LIST_GET_RAW)
    regs[code[ip].a] = enlng_list_get(regs[code[ip].u.r.b], regs[code[ip].u.r.c].as.i);
    DISPATCH_NEXT();

  TARGET(OP_MAP_EMPTY)
    regs[code[ip].a] = enlng_make_map(enlng_map_create());
    DISPATCH_NEXT();

  TARGET(OP_MAP_SET_KEY) {
    VM_SAVE_IP();
    const char *ks = consts[code[ip].u.r.b].as.s;
    enlng_map_set_len(regs[code[ip].a], ks, enlng_str_len(ks), regs[code[ip].u.r.c]);
    DISPATCH_NEXT();
  }

  TARGET(OP_MAP_GET_STR) {
    const char *ks = consts[code[ip].u.r.c].as.s;
    regs[code[ip].a] = enlng_map_get_len(regs[code[ip].u.r.b], ks, enlng_str_len(ks));
    DISPATCH_NEXT();
  }

  TARGET(OP_INDEX_GET) {
    EnlngVal c = regs[code[ip].u.r.b];
    EnlngVal k = regs[code[ip].u.r.c];
    if (__builtin_expect(c.type == ENLNG_VAL_LIST && c.as.l && k.type == ENLNG_VAL_INT, 1)) {
      int64_t idx = k.as.i;
      if (idx < 0)
        idx += c.as.l->count;
      regs[code[ip].a] = (idx >= 0 && idx < c.as.l->count) ? c.as.l->items[idx] : enlng_make_null();
      DISPATCH_NEXT();
    }
    if (__builtin_expect(c.type == ENLNG_VAL_MAP && k.type == ENLNG_VAL_STRING && k.as.s, 0)) {
      regs[code[ip].a] = enlng_map_get_len(c, k.as.s, enlng_str_len(k.as.s));
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    regs[code[ip].a] = enlng_container_get(c, k);
    DISPATCH_NEXT();
  }

  TARGET(OP_INDEX_SET) {
    EnlngVal c = regs[code[ip].a];
    EnlngVal k = regs[code[ip].u.r.b];
    EnlngVal v = regs[code[ip].u.r.c];
    if (__builtin_expect(c.type == ENLNG_VAL_LIST && c.as.l && !c.as.l->frozen && k.type == ENLNG_VAL_INT, 1)) {
      int64_t idx = k.as.i;
      if (idx < 0)
        idx += c.as.l->count;
      if (__builtin_expect(idx >= 0 && idx < c.as.l->count, 1)) {
        enlng_str_mark_shared(v);
        c.as.l->items[idx] = v;
        DISPATCH_NEXT();
      }
    }
    if (__builtin_expect(c.type == ENLNG_VAL_MAP && k.type == ENLNG_VAL_STRING && k.as.s, 0)) {
      VM_SAVE_IP();
      enlng_map_set_len(c, k.as.s, enlng_str_len(k.as.s), v);
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    enlng_container_set(c, k, v);
    DISPATCH_NEXT();
  }

  TARGET(OP_EACH_INIT)
    regs[code[ip].a] = enlng_each_source(regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_EACH_NEXT) {
    EnlngVal c = regs[code[ip].u.r.b];
    int64_t idx = regs[code[ip].u.r.c].as.i;
    if (__builtin_expect(c.type == ENLNG_VAL_LIST && c.as.l, 1)) {
      if (idx < c.as.l->count) {
        regs[code[ip].u.r.c].as.i = idx + 1;
        regs[code[ip].a] = enlng_make_bool(true);
        regs[code[ip].a + 1] = c.as.l->items[idx];
      } else {
        regs[code[ip].a] = enlng_make_bool(false);
        regs[code[ip].a + 1] = enlng_make_null();
      }
      DISPATCH_NEXT();
    }
    VM_SAVE_IP();
    EnlngVal item = enlng_make_null();
    bool ok = enlng_iter_next(c, &idx, &item);
    VM_RELOAD_FRAME();
    regs[code[ip].u.r.c].as.i = idx;
    regs[code[ip].a] = enlng_make_bool(ok);
    regs[code[ip].a + 1] = item;
    DISPATCH_NEXT();
  }

  TARGET(OP_COUNT_OF)
    regs[code[ip].a] = enlng_make_int(enlng_count_of(regs[code[ip].u.r.b]));
    DISPATCH_NEXT();

  TARGET(OP_COUNT_IN)
    regs[code[ip].a] = enlng_make_int(enlng_count_in(regs[code[ip].u.r.b], regs[code[ip].u.r.c]));
    DISPATCH_NEXT();

  TARGET(OP_SPLIT)
    regs[code[ip].a] = enlng_builtin_split(regs[code[ip].u.r.b], regs[code[ip].u.r.c]);
    DISPATCH_NEXT();

  TARGET(OP_JOIN)
    regs[code[ip].a] = enlng_builtin_join(regs[code[ip].u.r.b], regs[code[ip].u.r.c]);
    DISPATCH_NEXT();

  TARGET(OP_FIND)
    regs[code[ip].a] = enlng_builtin_find(regs[code[ip].u.r.b], regs[code[ip].u.r.c]);
    DISPATCH_NEXT();

  TARGET(OP_REPLACE) {
    uint16_t b = code[ip].u.r.b;
    regs[code[ip].a] = enlng_phrase_replace(regs[b], regs[b + 1], regs[b + 2]);
    DISPATCH_NEXT();
  }

  TARGET(OP_TRIM)
    regs[code[ip].a] = enlng_builtin_trim(regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_TO_UPPER)
    regs[code[ip].a] = enlng_builtin_to_upper(regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_TO_LOWER)
    regs[code[ip].a] = enlng_builtin_to_lower(regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_SUM)
    regs[code[ip].a] = enlng_builtin_sum(regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_AVG)
    regs[code[ip].a] = enlng_builtin_avg(regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_MAX)
    regs[code[ip].a] = enlng_builtin_list_max(regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_MIN)
    regs[code[ip].a] = enlng_builtin_list_min(regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_REVERSE_VAL)
    regs[code[ip].a] = enlng_val_reverse(regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_ARRANGE_VAL)
    VM_SAVE_IP();
    regs[code[ip].a] = enlng_val_arrange(regs[code[ip].a], regs[code[ip].u.r.b]);
    DISPATCH_NEXT();

  TARGET(OP_SWAP_PAIR) {
    VMPairDesc *pd = &vm->pair_descs[code[ip].u.imm];
    if (regs[pd->slot_i].type == ENLNG_VAL_UNINIT || regs[pd->slot_left].type == ENLNG_VAL_UNINIT) {
      VM_FAIL_FMT("'swap pair' only works inside: for each pair in <list>:");
    }
    VM_SAVE_IP();
    enlng_list_swap(regs[pd->slot_list], regs[pd->slot_i].as.i, regs[pd->slot_i].as.i + 1);
    if (frame->sorted_ptr)
      *frame->sorted_ptr = false;
    DISPATCH_NEXT();
  }

  TARGET(OP_PRINT)
    enlng_print_val(regs[code[ip].a]);
    if (code[ip].u.r.b)
      printf(" ");
    DISPATCH_NEXT();

  TARGET(OP_PRINT_NL)
    printf("\n");
    DISPATCH_NEXT();

  TARGET(OP_ASK)
    VM_SAVE_IP();
    regs[code[ip].a] = enlng_ask(consts[code[ip].u.imm].as.s);
    DISPATCH_NEXT();

  TARGET(OP_TRY_PUSH) {
    if (vm->try_sp >= ENLNG_MAX_TRY) {
      VM_FAIL_FMT("Too many 'try' blocks inside each other.");
    }
    int td_id = code[ip].u.imm;
    VMTryDesc *td = &vm->try_descs[td_id];
    VMTryEntry *te = &vm->try_stack[vm->try_sp++];
    te->fp = vm->fp;
    te->sp = vm->sp;
    te->handler_ip = td->handler_ip;
    te->err_reg = td->err_reg;
    te->clear_from = td->clear_from;
    te->clear_count = td->clear_count;
    te->sorted_sp = td->sorted_sp;
    te->try_desc_id = td_id;
    te->defer_sp = vm->defer_sp;
    te->trace_depth = enlng_trace_depth();
    DISPATCH_NEXT();
  }

  TARGET(OP_TRY_POP) {
    int32_t cnt = code[ip].u.imm;
    if (vm->try_sp - cnt >= vm->try_base)
      vm->try_sp -= cnt;
    else
      vm->try_sp = vm->try_base;
    DISPATCH_NEXT();
  }

  TARGET(OP_FAIL) {
    EnlngVal fv = regs[code[ip].a];
    if (fv.type == ENLNG_VAL_MAP && fv.as.m && fv.as.m->is_instance) {
      VM_SAVE_IP();
      enlng_throw_val(fv);
    }
    char buf[64];
    VM_FAIL_FMT("%s", enlng_val_to_str_buf(fv, buf, sizeof(buf)));
  }

  TARGET(OP_FAIL_MSG)
    VM_FAIL_FMT("%s", consts[code[ip].u.imm].as.s);

  TARGET(OP_FAIL_UNDEF) {
    const char *nm = consts[code[ip].u.imm].as.s;
    VM_FAIL_FMT("I don't know a name '%s' here. Define it first, for example: remember %s as 0", nm, nm);
  }

  TARGET(OP_FAIL_NOFUNC) {
    const char *nm = consts[code[ip].u.imm].as.s;
    VM_FAIL_FMT("I don't know a function called '%s'. Check the spelling, or define it with: action %s(...):", nm, nm);
  }

  TARGET(OP_FAIL_ARITY) {
    VMArityDesc *ad = &vm->arity_descs[code[ip].u.imm];
    if (ad->exact)
      VM_FAIL_FMT("'%s' needs %d input%s but was given %d.", ad->name, ad->lo, ad->lo == 1 ? "" : "s", ad->got);
    else
      VM_FAIL_FMT("'%s' needs %d to %d inputs but was given %d.", ad->name, ad->lo, ad->hi, ad->got);
  }

#if !VM_USE_COMPUTED_GOTO
    }
  }
#endif

#undef VM_RELOAD_FRAME
#undef VM_SAVE_IP
#undef VM_FAIL_FMT
#undef DISPATCH_CUR
#undef DISPATCH_NEXT
#undef TARGET
}

/* --- Hook Support (`serve` and `run together:`) --- */
static ENLNG_TLS VM *g_hook_vm = NULL;
static VM *g_main_vm = NULL;

static EnlngVal vm_call_value(VM *vm, EnlngFunc *h, EnlngVal *args, int argc, int line) {
  if (!h) {
    vm_set_err(vm, line, "I don't know that function.");
    return enlng_make_null();
  }
  if (h->builtin) {
    int bid = vm_find_builtin(h->name);
    int need = bid >= 0 ? vm_bi_arity[bid] : enlng_builtin_arity(h->name);
    if (argc != need) {
      vm_set_err(vm, line, "'%s' needs %d input%s but was given %d.",
                 h->name, need, need == 1 ? "" : "s", argc);
      return enlng_make_null();
    }
    return bid >= 0 ? vm_call_builtin_id(bid, args) : enlng_call_builtin(h->name, args);
  }
  int callee_id = vm_find_func(vm, h->name);
  if (callee_id < 1) {
    vm_set_err(vm, line, "I don't know a function called '%s'.", h->shown);
    return enlng_make_null();
  }
  VMFunc *callee = &vm->funcs[callee_id];
  int own = callee->own_count;
  int va = callee->vararg_idx;
  int kwa = callee->kwarg_idx;
  int fixed = (va >= 0 && va < own) ? va : ((kwa >= 0 && kwa < own) ? kwa : own);
  int lo = callee->has_defaults ? callee->min_count : fixed;
  if (lo > fixed) lo = fixed;
  if (va >= 0) {
    if (argc < lo) {
      snprintf(enlng_try_stack.eg_type, sizeof(enlng_try_stack.eg_type), "RuntimeError");
      vm_set_err(vm, line, "'%s' needs at least %d input%s but was given %d.",
                 h->shown, lo, lo == 1 ? "" : "s", argc);
      return enlng_make_null();
    }
  } else if (argc < lo || argc > fixed) {
    snprintf(enlng_try_stack.eg_type, sizeof(enlng_try_stack.eg_type), "RuntimeError");
    if (lo == fixed)
      vm_set_err(vm, line, "'%s' needs %d input%s but was given %d.",
                 h->shown, fixed, fixed == 1 ? "" : "s", argc);
    else
      vm_set_err(vm, line, "'%s' needs %d to %d inputs but was given %d.",
                 h->shown, lo, fixed, argc);
    return enlng_make_null();
  }
  if (callee->is_ffi) {
    vm->cur_line = line;
    return enlng_ffi_call(callee->ffi_lib, callee->ffi_sym, argc,
                          callee->ffi_arg_types, callee->ffi_ret_type, args);
  }
  if (vm->fp + 1 >= INTERP_MAX_DEPTH) {
    snprintf(enlng_try_stack.eg_type, sizeof(enlng_try_stack.eg_type), "RuntimeError");
    vm_set_err(vm, line,
               "'%s' called itself too many times (over %d levels deep). Check that it has a way to stop.",
               h->shown, INTERP_MAX_DEPTH);
    return enlng_make_null();
  }
  int entry_fp = vm->fp + 1;
  int new_base = vm->sp;
  int need_sp = new_base + callee->nregs;
  vm_ensure_stack(vm, need_sp);
  EnlngVal *c_regs = vm->stack + new_base;
  for (int i = 0; i < own; i++) {
    if (i == va) {
      EnlngList *vl = enlng_list_create();
      for (int vi = va; vi < argc; vi++)
        enlng_list_push(vl, args[vi]);
      c_regs[i] = enlng_make_list(vl);
    } else if (i == kwa) {
      c_regs[i] = (i < argc && args[i].type == ENLNG_VAL_MAP)
                      ? args[i]
                      : enlng_make_map(enlng_map_create());
    } else {
      c_regs[i] = i < argc ? args[i] : enlng_make_null();
    }
  }
  for (int c = 0; c < h->ncap && own + c < callee->nregs; c++)
    c_regs[own + c] = h->caps[c];
  for (int i = own + h->ncap; i < callee->nregs; i++)
    c_regs[i] = vm_uninit();

  vm->fp = entry_fp;
  VMFrame *nf = &vm->frames[entry_fp];
  nf->fn_id = callee_id;
  nf->base = new_base;
  nf->ret_reg = 0;
  nf->ip = 0;
  nf->sorted_ptr = NULL;
  nf->sorted_sp = 0;
  nf->ncap = h->ncap;
  nf->global_mask = 0;
  nf->defer_base = vm->defer_sp;
  nf->defer_mode = 0;
  nf->defer_ret = vm_uninit();

  int saved_sp = vm->sp;
  int saved_trace = enlng_trace_depth();
  enlng_trace_set_line(line);
  enlng_trace_push(callee->shown ? callee->shown : callee->name, callee->line);
  vm->sp = need_sp;
  vm->cur_line = line;
  vm->ret = enlng_make_null();
  vm_exec(vm, entry_fp);
  enlng_trace_restore(saved_trace);
  EnlngVal r = vm->ret;
  vm->fp = entry_fp - 1;
  vm->sp = saved_sp;
  return r;
}

static EnlngVal vm_thread_call_hook(EnlngVal f, char *err, size_t errsz, int *failed) {
  VM *m = g_main_vm;
  VM *t = (VM *)calloc(1, sizeof(VM));
  t->prog = m->prog;
  t->file = m->file;
  t->source = m->source;
  t->funcs = m->funcs;
  t->nfuncs = m->nfuncs;
  t->func_ht_idx = m->func_ht_idx;
  t->func_ht_cap = m->func_ht_cap;
  t->consts = m->consts;
  t->nconsts = m->nconsts;
  t->lambdas = m->lambdas;
  t->nlambdas = m->nlambdas;
  t->var_descs = m->var_descs;
  t->nvar_descs = m->nvar_descs;
  t->call_descs = m->call_descs;
  t->ncall_descs = m->ncall_descs;
  t->maybe_gls = m->maybe_gls;
  t->nmaybe_gls = m->nmaybe_gls;
  t->gl_muts = m->gl_muts;
  t->ngl_muts = m->ngl_muts;
  t->pair_descs = m->pair_descs;
  t->npair_descs = m->npair_descs;
  t->arity_descs = m->arity_descs;
  t->narity_descs = m->narity_descs;
  t->try_descs = m->try_descs;
  t->ntry_descs = m->ntry_descs;
  t->globals = m->globals;
  t->global_names = m->global_names;
  t->nglobals = m->nglobals;
  t->owns_globals = false;
  t->stack_cap = VM_THREAD_INIT_STACK;
  t->stack = (EnlngVal *)malloc(sizeof(EnlngVal) * (size_t)t->stack_cap);
  t->fp = -1;
  t->sp = 0;
  t->cur_line = m->cur_line;
  t->ret = enlng_make_null();
  t->tmp = f;

  VM *prev_hook = g_hook_vm;
  g_hook_vm = t;
  EnlngThread *th = enlng_thread_register(vm_mark_thread_roots, t);

  int saved_eg = enlng_try_stack.eg_depth;
  int saved_trace = enlng_trace_depth();
  EnlngRootFrame * volatile saved_roots = enlng_native_roots;
  enlng_trace_restore(0);
  EnlngVal r = enlng_make_null();
  if (saved_eg >= ENLNG_MAX_TRY) {
    vm_set_err(t, t->cur_line, "Too many 'try' blocks inside each other.");
  } else {
    enlng_try_stack.eg_depth = saved_eg + 1;
    if (setjmp(enlng_try_stack.eg_jb[saved_eg]) == 0) {
      r = vm_call_value(t, f.as.fn, NULL, 0, t->cur_line);
    } else {
      enlng_native_roots = saved_roots;
      vm_set_err(t, t->cur_line, "%s", enlng_try_stack.eg_msg);
    }
    enlng_try_stack.eg_depth = saved_eg;
  }
  enlng_native_roots = saved_roots;
  enlng_trace_restore(saved_trace);

  if (t->failed) {
    *failed = 1;
    snprintf(err, errsz, "%s", t->err);
    r = enlng_make_null();
  }
  t->ret = r;
  enlng_thread_publish_ret(r);
  enlng_thread_unregister(th);
  g_hook_vm = prev_hook;
  free(t->defer_stack);
  free(t->stack);
  free(t);
  return r;
}

static EnlngVal vm_call_hook(EnlngVal f, int argc, EnlngVal *a) {
  VM *vm = g_hook_vm;
  if (!vm) {
    enlng_throw("Callback called outside an active VM.");
    return enlng_make_null();
  }
  int saved_fp = vm->fp;
  int saved_sp = vm->sp;
  int saved_try_sp = vm->try_sp;
  int saved_try_base = vm->try_base;
  int saved_defer_sp = vm->defer_sp;
  int saved_unwind_sp = vm->unwind_sp;
  int saved_line = vm->cur_line;
  int saved_trace = enlng_trace_depth();
  EnlngRootFrame * volatile saved_roots = enlng_native_roots;
  int base = enlng_try_stack.eg_depth;
  if (base < ENLNG_MAX_TRY) {
    enlng_try_stack.eg_depth = base + 1;
    if (setjmp(enlng_try_stack.eg_jb[base]) == 0) {
      EnlngVal r = vm_call_value(vm, f.as.fn, a, argc, vm->cur_line);
      enlng_try_stack.eg_depth = base;
      if (vm->failed) {
        char msg[512];
        snprintf(msg, sizeof(msg), "%s", vm->err);
        vm->failed = false;
        vm->fp = saved_fp;
        vm->sp = saved_sp;
        vm->try_sp = saved_try_sp;
        vm->try_base = saved_try_base;
        vm->defer_sp = saved_defer_sp;
        vm->unwind_sp = saved_unwind_sp;
        vm->cur_line = saved_line;
        enlng_native_roots = saved_roots;
        enlng_trace_restore(saved_trace);
        enlng_rethrow_typed(enlng_try_stack.eg_type[0] ? enlng_try_stack.eg_type : "RuntimeError", msg);
      }
      return r;
    }
    enlng_try_stack.eg_depth = base;
    vm->failed = false;
    vm->fp = saved_fp;
    vm->sp = saved_sp;
    vm->try_sp = saved_try_sp;
    vm->try_base = saved_try_base;
    vm->defer_sp = saved_defer_sp;
    vm->unwind_sp = saved_unwind_sp;
    vm->cur_line = saved_line;
    enlng_native_roots = saved_roots;
    enlng_trace_restore(saved_trace);
    enlng_throw(enlng_try_stack.eg_msg);
  }
  EnlngVal r = vm_call_value(vm, f.as.fn, a, argc, vm->cur_line);
  if (vm->failed) {
    fflush(stdout);
    exit(1);
  }
  return r;
}

static void vm_free(VM *vm) {
  for (int i = 0; i < vm->nfuncs; i++) {
    free(vm->funcs[i].code);
    free(vm->funcs[i].lines);
  }
  free(vm->funcs);
  free(vm->func_ht_idx);
  free(vm->consts);
  free(vm->lambdas);
  free(vm->var_descs);
  free(vm->call_descs);
  free(vm->maybe_gls);
  free(vm->gl_muts);
  free(vm->pair_descs);
  free(vm->arity_descs);
  free(vm->try_descs);
  free(vm->globals);
  free((void *)vm->global_names);
  free(vm->global_read_by_func);
  free(vm->defer_stack);
  free(vm->stack);
  free(vm);
}

int enlng_vm_run(ASTNode *prog, const char *file, const char *source) {
  enlng_console_utf8();
  (void)enlng_gc_due();
  enlng_trace_restore(0);
  enlng_trace_push("<main>", 1);

  VM *vm = (VM *)calloc(1, sizeof(VM));
  vm->file = file;
  vm->source = source;
  vm->owns_globals = true;
  vm->ret = enlng_make_null();
  vm->tmp = enlng_make_null();

  vm_compile_program(vm, prog);

  vm->stack_cap = VM_INIT_STACK;
  vm->stack = (EnlngVal *)malloc(sizeof(EnlngVal) * (size_t)vm->stack_cap);
  int entry_regs = vm->funcs[0].nregs;
  if (entry_regs > vm->stack_cap)
    vm_ensure_stack(vm, entry_regs);
  for (int i = 0; i < entry_regs; i++)
    vm->stack[i] = vm_uninit();

  vm->fp = 0;
  vm->frames[0].fn_id = 0;
  vm->frames[0].base = 0;
  vm->frames[0].ret_reg = 0;
  vm->frames[0].ip = 0;
  vm->frames[0].sorted_ptr = NULL;
  vm->frames[0].sorted_sp = 0;
  vm->frames[0].ncap = 0;
  vm->frames[0].global_mask = 0;
  vm->frames[0].defer_base = 0;
  vm->frames[0].defer_mode = 0;
  vm->frames[0].defer_ret = vm_uninit();
  vm->sp = entry_regs;

  g_hook_vm = vm;
  g_main_vm = vm;
  EnlngThread *th = enlng_thread_register(vm_mark_thread_roots, vm);
  enlng_call_hook = vm_call_hook;
  enlng_thread_call_hook = vm_thread_call_hook;

  vm_exec(vm, 0);

  enlng_thread_unregister(th);
  g_hook_vm = NULL;
  g_main_vm = NULL;
  enlng_try_stack.eg_depth = 0;
  enlng_trace_restore(0);
  fflush(stdout);

  int rc = 0;
  if (vm->failed) {
    vm_report(vm);
    rc = 1;
  }
  vm_free(vm);
  return rc;
}
