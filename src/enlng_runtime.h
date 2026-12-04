/*
 * =====================================================================
 *   ENLANG SOVEREIGN PROGRAMMING LANGUAGE COMPILER (Pure C99 Native)
 *   src/enlng_runtime.h - Universal Embedded Zero-Dependency Native C99 Runtime
 *   Turing-Complete Foundation: Polymorphic Types, HashMaps, Lists,
 *   File I/O, OS/System, Math & Standard Library Built-ins.
 * =====================================================================
 */

#ifndef ENLNG_RUNTIME_H
#define ENLNG_RUNTIME_H

#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE 1
#endif
#ifndef _GNU_SOURCE
#define _GNU_SOURCE 1
#endif

#ifndef __USE_MINGW_ANSI_STDIO
#define __USE_MINGW_ANSI_STDIO 1
#endif

#include <ctype.h>
#include <errno.h>
#include <math.h>
#include <setjmp.h>
#if defined(__MINGW32__) && (defined(__x86_64__) || defined(_M_X64))
#undef setjmp
#define setjmp(BUF) _setjmp((BUF), NULL)
#endif
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#if defined(__AVX2__)
#include <immintrin.h>
#elif defined(__ARM_NEON)
#include <arm_neon.h>
#endif

#ifdef _WIN32
#include <io.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#ifndef __EMSCRIPTEN__
#ifdef __linux__
#include <sys/syscall.h>
#include <sys/epoll.h>
#endif
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__NetBSD__) ||       \
    defined(__OpenBSD__) || defined(__DragonFly__)
#include <sys/types.h>
#include <sys/event.h>
#endif
#include <poll.h>
#include <pthread.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <arpa/inet.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#if !defined(ENLNG_NO_DLOPEN)
#include <dlfcn.h>
#endif
#endif
#endif

/* Forward declarations */
typedef struct EnlngVal EnlngVal;
typedef struct EnlngList EnlngList;
typedef struct EnlngMap EnlngMap;
typedef struct EnlngMapEntry EnlngMapEntry;
typedef struct EnlngFunc EnlngFunc;

/* --- Console: text is UTF-8, so the Windows console must show UTF-8 while
   the program runs; the code page it had is put back when the program ends. */
#ifdef _WIN32
static UINT enlng_saved_cp = 0;
static void enlng_restore_console(void) {
  if (enlng_saved_cp)
    SetConsoleOutputCP(enlng_saved_cp);
}
static inline void enlng_console_utf8(void) {
  enlng_saved_cp = GetConsoleOutputCP();
  if (enlng_saved_cp && enlng_saved_cp != 65001) {
    SetConsoleOutputCP(65001);
    atexit(enlng_restore_console);
  }
}
#else
static inline void enlng_console_utf8(void) {}
#endif

/* --- Heap objects ---------------------------------------------------------
   Every text, list and map the program makes starts with this header and is
   linked into one list. The built-in interpreter uses it to find and free the
   ones the program can no longer reach (enlng_gc_* below); a program built
   with --native never collects, and the header only costs a few bytes. */
#define ENLNG_GC_MAGIC 0xE61C
enum { ENLNG_OBJ_STRING = 1, ENLNG_OBJ_LIST, ENLNG_OBJ_MAP, ENLNG_OBJ_FUNC, ENLNG_OBJ_BYTES, ENLNG_OBJ_CELL, ENLNG_OBJ_GEN, ENLNG_OBJ_TENSOR };

typedef struct EnlngObj {
  struct EnlngObj *next;
  unsigned short magic;
  unsigned char kind;
  unsigned char mark;
} EnlngObj;

#define ENLNG_BYTES_MAX_CAP ((size_t)256u * 1024u * 1024u)

typedef struct EnlngBytes {
  EnlngObj gc;
  uint8_t *data;
  size_t len, cap;
  bool frozen;
} EnlngBytes;

static EnlngObj *enlng_gc_all = NULL;  /* every live object */
static size_t enlng_gc_count = 0;      /* how many there are */
static size_t enlng_gc_new = 0;        /* made since the last collection */
static size_t enlng_gc_live = 0;       /* still in use after the last collection */
/* Bytes of text made since the last collection, and still in use after it.
   Counting objects alone is not enough: a loop that adds to a long text makes
   few objects but many bytes, and would run out of memory before a
   collection by count. */
static size_t enlng_gc_bytes_new = 0;
static size_t enlng_gc_bytes_live = 0;

static void enlng_out_of_memory(size_t want) {
  fprintf(stderr,
          "\n-- Enlang RuntimeError --------------------------------------------------\n"
          "What: Out of memory: could not get %lu more bytes.\n"
          "------------------------------------------------------------------------\n",
          (unsigned long)want);
  exit(1);
}

static volatile int enlng_mt_active = 0;

static void enlng_heap_lock(void);
static void enlng_heap_unlock(void);

static inline void enlng_gc_link_bytes(EnlngObj *o, int kind, size_t bytes) {
  o->magic = ENLNG_GC_MAGIC;
  o->kind = (unsigned char)kind;
  o->mark = 0;
  if (!enlng_mt_active) {
    o->next = enlng_gc_all;
    enlng_gc_all = o;
    enlng_gc_count++;
    enlng_gc_new++;
    enlng_gc_bytes_new += bytes;
    return;
  }
  enlng_heap_lock();
  o->next = enlng_gc_all;
  enlng_gc_all = o;
  enlng_gc_count++;
  enlng_gc_new++;
  enlng_gc_bytes_new += bytes;
  enlng_heap_unlock();
}

static inline void enlng_gc_link(EnlngObj *o, int kind) {
  enlng_gc_link_bytes(o, kind, 0);
}

/* --- Value Types --- */
typedef enum {
  ENLNG_VAL_INT,
  ENLNG_VAL_FLOAT,
  ENLNG_VAL_STRING,
  ENLNG_VAL_BOOL,
  ENLNG_VAL_LIST,
  ENLNG_VAL_MAP,
  ENLNG_VAL_NULL,
  ENLNG_VAL_FUNC, /* a function used as a value; as.fn says which */
  ENLNG_VAL_BIG,  /* a whole number too big for 64 bits; as.s holds its digits */
  ENLNG_VAL_BYTES,/* a compact GC-managed binary byte buffer */
  ENLNG_VAL_CELL, /* mutable heap cell for shared closure upvalues */
  ENLNG_VAL_GEN,  /* lazy generator iterator state */
  ENLNG_VAL_TENSOR/* contiguous 32B-aligned SIMD numeric tensor (f64/f32) */
} EnlngValType;

typedef struct EnlngCell EnlngCell;
typedef struct EnlngGen EnlngGen;
typedef struct EnlngTensor EnlngTensor;

struct EnlngVal {
  EnlngValType type;
  union {
    int64_t i;
    double f;
    char *s;
    bool b;
    EnlngList *l;
    EnlngMap *m;
    EnlngFunc *fn;
    EnlngBytes *bytes;
    EnlngCell *cell;
    EnlngGen *gen;
    EnlngTensor *t;
  } as;
};

#define ENLNG_TENSOR_MAX_DIMS 8
enum { ENLNG_TENSOR_F64 = 0, ENLNG_TENSOR_F32 = 1 };

struct EnlngTensor {
  EnlngObj gc;
  int dtype;
  int ndim;
  int shape[ENLNG_TENSOR_MAX_DIMS];
  int strides[ENLNG_TENSOR_MAX_DIMS];
  size_t size;
  void *data;
  void *raw_alloc;
  bool frozen;
};

#ifndef ENLNG_FFI_TYPES_DEFINED
#define ENLNG_FFI_TYPES_DEFINED
typedef enum {
  ENLNG_FFI_VOID = 0,
  ENLNG_FFI_I64  = 1,
  ENLNG_FFI_I32  = 2,
  ENLNG_FFI_F64  = 3,
  ENLNG_FFI_CSTR = 4,
  ENLNG_FFI_PTR  = 5,
  ENLNG_FFI_F32  = 6,
  ENLNG_FFI_U64  = 7,
  ENLNG_FFI_BOOL = 8
} EnlngFfiType;
#endif

/* A function used as a value. An inner function or `function with x: ...`
   keeps the values its outer names had when it was made (caps); they are
   handed to it after the caller's inputs. */
struct EnlngFunc {
  EnlngObj gc;
  const char *name;  /* the function that runs, or the built-in (not owned) */
  const char *shown; /* the name `show` prints (not owned) */
  bool builtin;
  int ncap;
  EnlngVal *caps;
};

struct EnlngList {
  EnlngObj gc;
  EnlngVal *items;
  int count;
  int capacity;
  bool frozen; /* set by `freeze`: no change allowed, wherever it is held */
};

#define ENLNG_MAP_EMPTY     0
#define ENLNG_MAP_OCCUPIED  1
#define ENLNG_MAP_TOMBSTONE 2
#define ENLNG_MAP_SSO_LEN   23

struct EnlngMapEntry {
  uint32_t hash;
  uint8_t state;
  uint8_t is_heap_key;
  uint16_t key_len;
  union {
    char sso[ENLNG_MAP_SSO_LEN + 1];
    char *heap;
  } k;
  EnlngVal val;
};

struct EnlngMap {
  EnlngObj gc;
  EnlngMapEntry *entries;
  int capacity; /* power of 2 */
  int count;    /* occupied entries */
  int used;     /* occupied + tombstones */
  bool frozen;
  uint8_t is_instance; /* set when "__class" key is stored */
};

struct EnlngCell {
  EnlngObj gc;
  EnlngVal value;
};

struct EnlngGen {
  EnlngObj gc;
  EnlngVal step_fn;
  EnlngVal state;
  bool done;
};

/* --- Constructors --- */
static inline EnlngVal enlng_make_int(int64_t v) {
  EnlngVal val;
  val.type = ENLNG_VAL_INT;
  val.as.i = v;
  return val;
}

static inline EnlngVal enlng_make_float(double v) {
  EnlngVal val;
  val.type = ENLNG_VAL_FLOAT;
  val.as.f = v;
  return val;
}

static inline EnlngVal enlng_make_bool(bool v) {
  EnlngVal val;
  val.type = ENLNG_VAL_BOOL;
  val.as.b = v;
  return val;
}

static inline EnlngVal enlng_make_null(void) {
  EnlngVal val;
  val.type = ENLNG_VAL_NULL;
  val.as.i = 0;
  return val;
}

enum {
  ENLNG_STR_ASCII = 1,
  ENLNG_STR_IMMORTAL = 2,
  ENLNG_STR_HASHED = 4
};

/* A new text of len bytes; the caller fills it (it is ended with '\0' here) */
typedef struct EnlngStrHdr {
  EnlngObj gc;
  uint32_t len;
  uint32_t cap;
  uint32_t hash;
  uint8_t shared;
  uint8_t flags;
} EnlngStrHdr;

static inline EnlngStrHdr *enlng_str_hdr(const char *s) {
  if (!s)
    return NULL;
  EnlngStrHdr *h = ((EnlngStrHdr *)s) - 1;
  return (h->gc.magic == ENLNG_GC_MAGIC && h->gc.kind == ENLNG_OBJ_STRING) ? h : NULL;
}

static inline size_t enlng_str_len(const char *s) {
  return s ? strlen(s) : 0;
}

static inline size_t enlng_str_val_len(EnlngVal v) {
  if (v.type != ENLNG_VAL_STRING || !v.as.s)
    return 0;
  EnlngStrHdr *h = enlng_str_hdr(v.as.s);
  return h ? (size_t)h->len : strlen(v.as.s);
}

static inline void enlng_str_mark_shared(EnlngVal v) {
  if (v.type == ENLNG_VAL_STRING && v.as.s) {
    EnlngStrHdr *h = enlng_str_hdr(v.as.s);
    if (h && !(h->flags & ENLNG_STR_IMMORTAL)) {
#if defined(__GNUC__) || defined(__clang__)
      __atomic_store_n(&h->shared, 1, __ATOMIC_RELAXED);
#else
      h->shared = 1;
#endif
    }
  }
}

static inline const char *enlng_i64_to_str(int64_t v, char *buf, size_t *out_len) {
  char *p = buf + 31;
  *p = '\0';
  uint64_t u = v < 0 ? (uint64_t)(-(v + 1)) + 1u : (uint64_t)v;
  do {
    *--p = (char)('0' + (u % 10u));
    u /= 10u;
  } while (u > 0);
  if (v < 0)
    *--p = '-';
  *out_len = (size_t)((buf + 31) - p);
  return p;
}

static inline EnlngVal enlng_alloc_string_cap(size_t len, size_t cap) {
  if (cap < len)
    cap = len;
  EnlngVal val;
  val.type = ENLNG_VAL_STRING;
  EnlngStrHdr *h = (EnlngStrHdr *)malloc(sizeof(EnlngStrHdr) + cap + 1);
  if (!h)
    enlng_out_of_memory(sizeof(EnlngStrHdr) + cap + 1);
  enlng_gc_link_bytes(&h->gc, ENLNG_OBJ_STRING, cap + 1);
  h->len = (uint32_t)len;
  h->cap = (uint32_t)cap;
  h->hash = 0;
  h->shared = 0;
  h->flags = 0;
  val.as.s = (char *)(h + 1);
  val.as.s[len] = '\0';
  return val;
}

static inline EnlngVal enlng_alloc_string(size_t len) {
  return enlng_alloc_string_cap(len, len);
}

static inline EnlngVal enlng_make_string_len(const char *s, size_t len) {
  EnlngVal val = enlng_alloc_string_cap(len, len);
  if (s && len > 0) {
    unsigned char acc = 0;
    for (size_t i = 0; i < len; i++)
      acc |= (unsigned char)s[i];
    memcpy(val.as.s, s, len);
    if ((acc & 0x80u) == 0)
      (((EnlngStrHdr *)val.as.s) - 1)->flags = ENLNG_STR_ASCII;
  } else {
    (((EnlngStrHdr *)val.as.s) - 1)->flags = ENLNG_STR_ASCII;
  }
  return val;
}

static inline EnlngVal enlng_immortal_str(const char *s) {
  EnlngVal v;
  v.type = ENLNG_VAL_STRING;
  v.as.s = (char *)s;
  return v;
}

static inline EnlngVal enlng_make_string(const char *s) {
  size_t len = s ? strlen(s) : 0;
  return enlng_make_string_len(s, len);
}

static inline EnlngVal enlng_make_closure(const char *name, const char *shown,
                                          bool builtin, int ncap,
                                          const EnlngVal *caps) {
  EnlngFunc *fn = (EnlngFunc *)malloc(sizeof(EnlngFunc));
  enlng_gc_link(&fn->gc, ENLNG_OBJ_FUNC);
  fn->name = name;
  fn->shown = shown;
  fn->builtin = builtin;
  fn->ncap = ncap;
  fn->caps = NULL;
  if (ncap > 0) {
    fn->caps = (EnlngVal *)malloc(sizeof(EnlngVal) * (size_t)ncap);
    for (int i = 0; i < ncap; i++) {
      enlng_str_mark_shared(caps[i]);
      fn->caps[i] = caps[i];
    }
  }
  EnlngVal val;
  val.type = ENLNG_VAL_FUNC;
  val.as.fn = fn;
  return val;
}

static inline EnlngVal enlng_make_func(const char *name) {
  return enlng_make_closure(name, name, false, 0, NULL);
}

static inline EnlngVal enlng_make_builtin_func(const char *name) {
  return enlng_make_closure(name, name, true, 0, NULL);
}

/* --- Text is UTF-8: positions and counts are in characters, not bytes --- */
static inline int enlng_u8_clen(unsigned char c) {
  if (c < 0x80)
    return 1;
  if ((c & 0xE0) == 0xC0)
    return 2;
  if ((c & 0xF0) == 0xE0)
    return 3;
  if ((c & 0xF8) == 0xF0)
    return 4;
  return 1; /* a stray byte counts as one character */
}

/* bytes of the character at s, never past the end of the text */
static inline int enlng_u8_step(const char *s) {
  int k = enlng_u8_clen((unsigned char)s[0]);
  for (int i = 1; i < k; i++)
    if (s[i] == '\0')
      return i;
  return k;
}

static inline int64_t enlng_u8_count(const char *s) {
  int64_t n = 0;
  while (*s) {
    s += enlng_u8_step(s);
    n++;
  }
  return n;
}

/* byte offset of character number idx (the end of the text if past it) */
static inline size_t enlng_u8_off(const char *s, int64_t idx) {
  const char *p = s;
  while (idx > 0 && *p) {
    p += enlng_u8_step(p);
    idx--;
  }
  return (size_t)(p - s);
}

#if defined(__GNUC__) || defined(__clang__)
static __attribute__((unused, noinline)) void enlng_throw(const char *msg);
#else
static inline void enlng_throw(const char *msg);
#endif
static inline int64_t enlng_val_to_int(EnlngVal v) {
  if (v.type == ENLNG_VAL_INT)
    return v.as.i;
  if (v.type == ENLNG_VAL_BIG) {
    char msg[300];
    snprintf(msg, sizeof(msg), "The number %.60s%s is too big to use here.", v.as.s,
             strlen(v.as.s) > 60 ? "..." : "");
    enlng_throw(msg);
  }
  if (v.type == ENLNG_VAL_FLOAT)
    return (int64_t)v.as.f;
  if (v.type == ENLNG_VAL_STRING && v.as.s)
    return (int64_t)atoll(v.as.s);
  return 0;
}

/* --- Dynamic List Operations --- */
static inline EnlngList *enlng_list_create(void) {
  EnlngList *list = (EnlngList *)malloc(sizeof(EnlngList));
  enlng_gc_link(&list->gc, ENLNG_OBJ_LIST);
  list->count = 0;
  list->frozen = false;
  list->capacity = 8;
  list->items = (EnlngVal *)malloc(sizeof(EnlngVal) * list->capacity);
  return list;
}

static inline void enlng_list_push(EnlngList *list, EnlngVal v) {
  enlng_str_mark_shared(v);
  if (list->count >= list->capacity) {
    list->capacity *= 2;
    list->items =
        (EnlngVal *)realloc(list->items, sizeof(EnlngVal) * list->capacity);
  }
  list->items[list->count++] = v;
}

static inline EnlngVal enlng_make_list(EnlngList *list) {
  EnlngVal val;
  val.type = ENLNG_VAL_LIST;
  val.as.l = list;
  return val;
}

/* --- Hash Map Operations (Open-Addressed Flat Table with Inline SSO Keys) --- */
static inline uint32_t enlng_hash_str_len(const char *str, size_t len) {
  uint32_t h = 2166136261u;
  for (size_t i = 0; i < len; i++) {
    h ^= (uint8_t)str[i];
    h *= 16777619u;
  }
  return h;
}

static inline uint32_t enlng_str_hash_hdr(EnlngStrHdr *h, const char *s, size_t len) {
  if (h) {
#if defined(__GNUC__) || defined(__clang__)
    uint8_t fl = __atomic_load_n(&h->flags, __ATOMIC_ACQUIRE);
#else
    uint8_t fl = h->flags;
#endif
    if (fl & ENLNG_STR_HASHED)
      return h->hash;
    uint32_t hv = enlng_hash_str_len(s, len);
    if (!(fl & ENLNG_STR_IMMORTAL) && (!enlng_mt_active || !h->shared)) {
      h->hash = hv;
#if defined(__GNUC__) || defined(__clang__)
      __atomic_store_n(&h->flags, (uint8_t)(fl | ENLNG_STR_HASHED), __ATOMIC_RELEASE);
#else
      h->flags = (uint8_t)(fl | ENLNG_STR_HASHED);
#endif
    }
    return hv;
  }
  return enlng_hash_str_len(s, len);
}

static inline uint32_t enlng_hash_str(const char *str) {
  uint32_t h = 2166136261u;
  for (const unsigned char *p = (const unsigned char *)str; *p; p++) {
    h ^= *p;
    h *= 16777619u;
  }
  return h;
}

static inline const char *enlng_entry_key(const EnlngMapEntry *e) {
  return e->is_heap_key ? e->k.heap : e->k.sso;
}

static inline EnlngMap *enlng_map_create(void) {
  EnlngMap *m = (EnlngMap *)malloc(sizeof(EnlngMap));
  enlng_gc_link(&m->gc, ENLNG_OBJ_MAP);
  m->capacity = 16;
  m->count = 0;
  m->used = 0;
  m->frozen = false;
  m->is_instance = 0;
  m->entries = (EnlngMapEntry *)calloc((size_t)m->capacity, sizeof(EnlngMapEntry));
  return m;
}

static inline EnlngVal enlng_make_map(EnlngMap *m) {
  EnlngVal val;
  val.type = ENLNG_VAL_MAP;
  val.as.m = m;
  return val;
}

static inline EnlngBytes *enlng_bytes_create(size_t len) {
  if (len > ENLNG_BYTES_MAX_CAP)
    enlng_throw("Byte buffer exceeds the 256 MB size limit.");
  EnlngBytes *b = (EnlngBytes *)malloc(sizeof(EnlngBytes));
  if (!b)
    enlng_out_of_memory(sizeof(EnlngBytes));
  b->data = NULL;
  if (len > 0) {
    b->data = (uint8_t *)calloc(len, 1);
    if (!b->data) {
      free(b);
      enlng_out_of_memory(len);
    }
  }
  b->len = len;
  b->cap = len;
  b->frozen = false;
  enlng_gc_link_bytes(&b->gc, ENLNG_OBJ_BYTES, b->cap);
  return b;
}

static inline EnlngVal enlng_make_bytes(EnlngBytes *b) {
  EnlngVal val;
  val.type = ENLNG_VAL_BYTES;
  val.as.bytes = b;
  return val;
}

/* --- freeze: a frozen list, map, or bytes refuses every change --- */
static inline bool enlng_is_frozen(EnlngVal v) {
  if (v.type == ENLNG_VAL_LIST && v.as.l)
    return v.as.l->frozen;
  if (v.type == ENLNG_VAL_MAP && v.as.m)
    return v.as.m->frozen;
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes)
    return v.as.bytes->frozen;
  if (v.type == ENLNG_VAL_TENSOR && v.as.t)
    return v.as.t->frozen;
  return false;
}

/* --- try / on error: a thrown error jumps to the innermost open `try`,
   or stops the program with a message when there is none --- */
#define ENLNG_MAX_TRY 256
#if defined(__GNUC__) || defined(__clang__)
#define ENLNG_TLS __thread /* one for each thread (run together) */
#else
#define ENLNG_TLS
#endif
static ENLNG_TLS struct {
  jmp_buf eg_jb[ENLNG_MAX_TRY];
  int eg_depth; /* how many `try` blocks are open right now */
  char eg_msg[512];
  char eg_type[64];
}
#if defined(__GNUC__) || defined(__clang__)
__attribute__((aligned(16)))
#endif
enlng_try_stack;

typedef struct {
  const char *func;
  int line;
} EnlngTraceFrame;

#define ENLNG_MAX_TRACE 256
static ENLNG_TLS struct {
  EnlngTraceFrame frames[ENLNG_MAX_TRACE];
  int depth;
} enlng_trace_stack;

static ENLNG_TLS char enlng_last_trace[2048];

static inline void enlng_trace_push(const char *func, int line) {
  if (enlng_trace_stack.depth < ENLNG_MAX_TRACE) {
    enlng_trace_stack.frames[enlng_trace_stack.depth].func =
        func ? func : "<unknown>";
    enlng_trace_stack.frames[enlng_trace_stack.depth].line = line;
  }
  enlng_trace_stack.depth++;
}

static inline void enlng_trace_pop(void) {
  if (enlng_trace_stack.depth > 0)
    enlng_trace_stack.depth--;
}

static inline int enlng_trace_depth(void) {
  return enlng_trace_stack.depth;
}

static inline void enlng_trace_restore(int d) {
  if (d < 0)
    d = 0;
  enlng_trace_stack.depth = d;
}

static inline void enlng_trace_set_line(int line) {
  if (enlng_trace_stack.depth > 0 &&
      enlng_trace_stack.depth <= ENLNG_MAX_TRACE) {
    enlng_trace_stack.frames[enlng_trace_stack.depth - 1].line = line;
  }
}

static inline void enlng_trace_format(char *out, size_t sz) {
  if (!out || sz == 0)
    return;
  out[0] = '\0';
  int n = enlng_trace_stack.depth;
  if (n > ENLNG_MAX_TRACE)
    n = ENLNG_MAX_TRACE;
  size_t off = 0;
  for (int i = n - 1; i >= 0; i--) {
    const char *fn = enlng_trace_stack.frames[i].func
                         ? enlng_trace_stack.frames[i].func
                         : "<unknown>";
    int ln = enlng_trace_stack.frames[i].line;
    int wrote = snprintf(out + off, sz - off, "  at %s (line %d)\n", fn, ln);
    if (wrote < 0)
      break;
    if ((size_t)wrote >= sz - off) {
      off = sz - 1u;
      break;
    }
    off += (size_t)wrote;
  }
  out[off] = '\0';
}

#if defined(__GNUC__) || defined(__clang__)
static __attribute__((unused, noinline)) void enlng_throw_typed_ex(const char *err_type, const char *msg, bool keep_trace) {
#else
static inline void enlng_throw_typed_ex(const char *err_type, const char *msg, bool keep_trace) {
#endif
  if (!msg)
    msg = "error";
  if (!err_type || !err_type[0])
    err_type = "RuntimeError";
  bool is_rethrow = (msg >= enlng_try_stack.eg_msg &&
                     msg < enlng_try_stack.eg_msg + sizeof(enlng_try_stack.eg_msg));
  if (!keep_trace && (!is_rethrow || enlng_last_trace[0] == '\0')) {
    if (enlng_trace_stack.depth > 0)
      enlng_trace_format(enlng_last_trace, sizeof(enlng_last_trace));
    else if (!is_rethrow)
      enlng_last_trace[0] = '\0';
  }
  if (!is_rethrow || keep_trace) {
    snprintf(enlng_try_stack.eg_type, sizeof(enlng_try_stack.eg_type), "%s", err_type);
  } else if (enlng_try_stack.eg_type[0] == '\0') {
    snprintf(enlng_try_stack.eg_type, sizeof(enlng_try_stack.eg_type), "RuntimeError");
  }
  if (enlng_try_stack.eg_depth > 0) {
    if (!is_rethrow) {
      snprintf(enlng_try_stack.eg_msg, sizeof(enlng_try_stack.eg_msg), "%s", msg);
    }
    longjmp(enlng_try_stack.eg_jb[enlng_try_stack.eg_depth - 1], 1);
  }
  const char *banner = enlng_try_stack.eg_type[0] ? enlng_try_stack.eg_type : "RuntimeError";
  fflush(stdout);
  fprintf(stderr,
          "\n-- Enlang %s --------------------------------------------------\n"
          "What: %s\n",
          banner, msg);
  if (enlng_last_trace[0] != '\0')
    fprintf(stderr, "Trace:\n%s", enlng_last_trace);
  fprintf(stderr,
          "------------------------------------------------------------------------\n\n");
  exit(1);
}

#if defined(__GNUC__) || defined(__clang__)
static __attribute__((unused, noinline)) void enlng_throw_typed(const char *err_type, const char *msg) {
#else
static inline void enlng_throw_typed(const char *err_type, const char *msg) {
#endif
  enlng_throw_typed_ex(err_type, msg, false);
}

#if defined(__GNUC__) || defined(__clang__)
static __attribute__((unused, noinline)) void enlng_rethrow_typed(const char *err_type, const char *msg) {
#else
static inline void enlng_rethrow_typed(const char *err_type, const char *msg) {
#endif
  enlng_throw_typed_ex(err_type, msg, true);
}

#if defined(__GNUC__) || defined(__clang__)
static __attribute__((unused, noinline)) void enlng_throw(const char *msg) {
#else
static inline void enlng_throw(const char *msg) {
#endif
  enlng_throw_typed_ex("RuntimeError", msg, false);
}

/* Forward-declared runtime call hook (set by VM, Interpreter, Native main). */
static EnlngVal (*enlng_call_hook)(EnlngVal f, int argc, EnlngVal *a) = NULL;

/* --- Big whole numbers ---------------------------------------------------
   A whole number too big for 64 bits stays exact. It is kept as its digits
   (ENLNG_VAL_BIG, as.s, a text object) and worked on in pieces of nine
   digits. A result that fits in 64 bits is an ordinary whole number again,
   so a big number is always outside the 64-bit range. */
#define ENLNG_BIG_BASE 1000000000u
#define ENLNG_BIG_MAX_DIGITS 1000000

typedef struct {
  bool neg;
  int n;       /* pieces in use; 0 for zero */
  uint32_t *d; /* lowest piece first */
} EnlngBigN;

static inline EnlngBigN enlng_bn_new(int cap) {
  EnlngBigN r;
  r.neg = false;
  r.n = 0;
  r.d = (uint32_t *)calloc((size_t)(cap > 0 ? cap : 1), sizeof(uint32_t));
  return r;
}

static inline void enlng_bn_trim(EnlngBigN *a) {
  while (a->n > 0 && a->d[a->n - 1] == 0)
    a->n--;
  if (a->n == 0)
    a->neg = false;
}

static inline EnlngBigN enlng_bn_from_i64(int64_t v) {
  EnlngBigN r = enlng_bn_new(3);
  uint64_t u = v < 0 ? (uint64_t)0 - (uint64_t)v : (uint64_t)v;
  r.neg = v < 0;
  while (u) {
    r.d[r.n++] = (uint32_t)(u % ENLNG_BIG_BASE);
    u /= ENLNG_BIG_BASE;
  }
  return r;
}

/* s is an optional sign and then only digits */
static inline EnlngBigN enlng_bn_from_digits(const char *s) {
  bool neg = false;
  if (*s == '-' || *s == '+')
    neg = *s++ == '-';
  size_t len = strlen(s);
  EnlngBigN r = enlng_bn_new((int)(len / 9 + 1));
  for (size_t end = len; end > 0;) {
    size_t start = end >= 9 ? end - 9 : 0;
    uint32_t piece = 0;
    for (size_t i = start; i < end; i++)
      piece = piece * 10 + (uint32_t)(s[i] - '0');
    r.d[r.n++] = piece;
    end = start;
  }
  r.neg = neg;
  enlng_bn_trim(&r);
  return r;
}

static inline EnlngBigN enlng_bn_of(EnlngVal v) {
  return v.type == ENLNG_VAL_BIG ? enlng_bn_from_digits(v.as.s) : enlng_bn_from_i64(v.as.i);
}

static inline char *enlng_bn_digits(const EnlngBigN *a) {
  char *s = (char *)malloc((size_t)a->n * 9 + 3);
  if (a->n == 0) {
    strcpy(s, "0");
    return s;
  }
  char *p = s;
  if (a->neg)
    *p++ = '-';
  p += sprintf(p, "%u", (unsigned)a->d[a->n - 1]);
  for (int i = a->n - 2; i >= 0; i--)
    p += sprintf(p, "%09u", (unsigned)a->d[i]);
  return s;
}

/* Makes the value and frees a's pieces. */
static inline EnlngVal enlng_bn_val(EnlngBigN *a) {
  enlng_bn_trim(a);
  if (a->n <= 3) {
    uint64_t u = 0;
    bool fits = true;
    for (int i = a->n - 1; i >= 0 && fits; i--) {
      if (u > (UINT64_MAX - a->d[i]) / ENLNG_BIG_BASE)
        fits = false;
      else
        u = u * ENLNG_BIG_BASE + a->d[i];
    }
    if (fits && u <= (uint64_t)INT64_MAX + (a->neg ? 1u : 0u)) {
      int64_t v = a->neg ? (u == (uint64_t)INT64_MAX + 1u ? INT64_MIN : -(int64_t)u)
                         : (int64_t)u;
      free(a->d);
      return enlng_make_int(v);
    }
  }
  char *s = enlng_bn_digits(a);
  free(a->d);
  EnlngVal r = enlng_make_string(s);
  free(s);
  r.type = ENLNG_VAL_BIG;
  return r;
}

static inline int enlng_bn_cmp_abs(const EnlngBigN *a, const EnlngBigN *b) {
  if (a->n != b->n)
    return a->n < b->n ? -1 : 1;
  for (int i = a->n - 1; i >= 0; i--)
    if (a->d[i] != b->d[i])
      return a->d[i] < b->d[i] ? -1 : 1;
  return 0;
}

static inline EnlngBigN enlng_bn_add_abs(const EnlngBigN *a, const EnlngBigN *b) {
  int n = (a->n > b->n ? a->n : b->n) + 1;
  EnlngBigN r = enlng_bn_new(n + 1);
  uint64_t carry = 0;
  for (int i = 0; i < n; i++) {
    uint64_t s = carry + (i < a->n ? a->d[i] : 0) + (i < b->n ? b->d[i] : 0);
    r.d[i] = (uint32_t)(s % ENLNG_BIG_BASE);
    carry = s / ENLNG_BIG_BASE;
  }
  r.n = n;
  enlng_bn_trim(&r);
  return r;
}

/* |a| - |b|, when |a| >= |b| */
static inline EnlngBigN enlng_bn_sub_abs(const EnlngBigN *a, const EnlngBigN *b) {
  EnlngBigN r = enlng_bn_new(a->n + 2);
  int64_t borrow = 0;
  for (int i = 0; i < a->n; i++) {
    int64_t s = (int64_t)a->d[i] - borrow - (i < b->n ? (int64_t)b->d[i] : 0);
    borrow = s < 0;
    if (s < 0)
      s += ENLNG_BIG_BASE;
    r.d[i] = (uint32_t)s;
  }
  r.n = a->n;
  enlng_bn_trim(&r);
  return r;
}

static inline EnlngBigN enlng_bn_add(const EnlngBigN *a, const EnlngBigN *b) {
  EnlngBigN r;
  if (a->neg == b->neg) {
    r = enlng_bn_add_abs(a, b);
    r.neg = a->neg;
  } else if (enlng_bn_cmp_abs(a, b) >= 0) {
    r = enlng_bn_sub_abs(a, b);
    r.neg = a->neg;
  } else {
    r = enlng_bn_sub_abs(b, a);
    r.neg = b->neg;
  }
  enlng_bn_trim(&r);
  return r;
}

static inline EnlngBigN enlng_bn_mul(const EnlngBigN *a, const EnlngBigN *b) {
  EnlngBigN r = enlng_bn_new(a->n + b->n + 1);
  for (int i = 0; i < a->n; i++) {
    uint64_t carry = 0;
    for (int j = 0; j < b->n; j++) {
      uint64_t cur = r.d[i + j] + (uint64_t)a->d[i] * b->d[j] + carry;
      r.d[i + j] = (uint32_t)(cur % ENLNG_BIG_BASE);
      carry = cur / ENLNG_BIG_BASE;
    }
    for (int k = i + b->n; carry; k++) {
      uint64_t cur = r.d[k] + carry;
      r.d[k] = (uint32_t)(cur % ENLNG_BIG_BASE);
      carry = cur / ENLNG_BIG_BASE;
    }
  }
  r.n = a->n + b->n + 1;
  r.neg = a->neg != b->neg;
  enlng_bn_trim(&r);
  return r;
}

static inline EnlngBigN enlng_bn_mul_small(const EnlngBigN *a, uint32_t m) {
  EnlngBigN r = enlng_bn_new(a->n + 1);
  uint64_t carry = 0;
  for (int i = 0; i < a->n; i++) {
    uint64_t cur = (uint64_t)a->d[i] * m + carry;
    r.d[i] = (uint32_t)(cur % ENLNG_BIG_BASE);
    carry = cur / ENLNG_BIG_BASE;
  }
  r.d[a->n] = (uint32_t)carry;
  r.n = a->n + 1;
  enlng_bn_trim(&r);
  return r;
}

/* Whole-number division as Enlng does it for 64-bit numbers: the quotient
   drops what is after the point, and the rest has the sign of a. b is not
   zero. */
static inline void enlng_bn_divmod(const EnlngBigN *a, const EnlngBigN *b, EnlngBigN *q,
                                   EnlngBigN *rest) {
  EnlngBigN Q = enlng_bn_new(a->n + 1);
  EnlngBigN R = enlng_bn_new(b->n + 3);
  EnlngBigN bb = *b;
  bb.neg = false;
  for (int i = a->n - 1; i >= 0; i--) {
    memmove(R.d + 1, R.d, sizeof(uint32_t) * (size_t)R.n);
    R.d[0] = a->d[i];
    R.n++;
    enlng_bn_trim(&R);
    uint32_t lo = 0, hi = ENLNG_BIG_BASE - 1;
    if (enlng_bn_cmp_abs(&bb, &R) > 0)
      hi = 0;
    while (lo < hi) {
      uint32_t mid = lo + (hi - lo + 1) / 2;
      EnlngBigN t = enlng_bn_mul_small(&bb, mid);
      int c = enlng_bn_cmp_abs(&t, &R);
      free(t.d);
      if (c <= 0)
        lo = mid;
      else
        hi = mid - 1;
    }
    if (lo) {
      EnlngBigN t = enlng_bn_mul_small(&bb, lo);
      EnlngBigN nr = enlng_bn_sub_abs(&R, &t);
      free(t.d);
      free(R.d);
      R = nr;
    }
    Q.d[i] = lo;
  }
  Q.n = a->n;
  Q.neg = a->neg != b->neg;
  enlng_bn_trim(&Q);
  R.neg = a->neg;
  enlng_bn_trim(&R);
  *q = Q;
  *rest = R;
}

/* a and b are whole numbers (64-bit or big); op is + - * / or % */
static inline EnlngVal enlng_big_op(char op, EnlngVal a, EnlngVal b) {
  EnlngBigN x = enlng_bn_of(a), y = enlng_bn_of(b), r, rest;
  switch (op) {
  case '+':
    r = enlng_bn_add(&x, &y);
    break;
  case '-':
    if (y.n)
      y.neg = !y.neg;
    r = enlng_bn_add(&x, &y);
    break;
  case '*':
    r = enlng_bn_mul(&x, &y);
    break;
  default:
    enlng_bn_divmod(&x, &y, &r, &rest);
    if (op == '%') {
      free(r.d);
      r = rest;
    } else {
      free(rest.d);
    }
  }
  free(x.d);
  free(y.d);
  return enlng_bn_val(&r);
}

static inline int enlng_big_cmp(EnlngVal a, EnlngVal b) {
  EnlngBigN x = enlng_bn_of(a), y = enlng_bn_of(b);
  int c;
  if (x.neg != y.neg)
    c = x.neg ? -1 : 1;
  else
    c = x.neg ? -enlng_bn_cmp_abs(&x, &y) : enlng_bn_cmp_abs(&x, &y);
  free(x.d);
  free(y.d);
  return c;
}

/* a to the power of e (e >= 0), exact */
static inline EnlngVal enlng_big_power(EnlngVal a, int64_t e) {
  EnlngBigN base = enlng_bn_of(a);
  double digits = 0;
  if (base.n > 0) {
    char *s = enlng_bn_digits(&base);
    digits = (double)e * log10(fabs(strtod(s, NULL)));
    free(s);
  }
  if (digits > ENLNG_BIG_MAX_DIGITS) {
    free(base.d);
    enlng_throw("This power would have more than a million digits, which is too big to work out.");
  }
  EnlngBigN r = enlng_bn_from_i64(1);
  while (e > 0) {
    if (e & 1) {
      EnlngBigN t = enlng_bn_mul(&r, &base);
      free(r.d);
      r = t;
    }
    e >>= 1;
    if (e > 0) {
      EnlngBigN t = enlng_bn_mul(&base, &base);
      free(base.d);
      base = t;
    }
  }
  free(base.d);
  return enlng_bn_val(&r);
}

static inline bool enlng_is_whole(EnlngVal v) {
  return v.type == ENLNG_VAL_INT || v.type == ENLNG_VAL_BIG;
}

static inline void enlng_frozen_refuse(void) {
  enlng_throw("This list or map was made with 'freeze', so it cannot be changed, "
              "not even inside a function. Use 'remember' if it needs to change.");
}

#define ENLNG_NOT_FROZEN(v)\
  do {\
    if (enlng_is_frozen(v))\
      enlng_frozen_refuse();\
  } while (0)

static inline void enlng_map_rehash(EnlngMap *m, int ncap) {
  EnlngMapEntry *ne = (EnlngMapEntry *)calloc((size_t)ncap, sizeof(EnlngMapEntry));
  uint32_t mask = (uint32_t)(ncap - 1);
  for (int i = 0; i < m->capacity; i++) {
    EnlngMapEntry *src = &m->entries[i];
    if (src->state != ENLNG_MAP_OCCUPIED)
      continue;
    uint32_t idx = src->hash & mask;
    while (ne[idx].state == ENLNG_MAP_OCCUPIED)
      idx = (idx + 1u) & mask;
    ne[idx] = *src;
  }
  free(m->entries);
  m->entries = ne;
  m->capacity = ncap;
  m->used = m->count;
}

static inline EnlngVal enlng_map_get_hashed(EnlngVal v, const char *key,
                                             size_t klen, uint32_t h) {
  if (v.type != ENLNG_VAL_MAP || !v.as.m || !key)
    return enlng_make_null();
  EnlngMap *m = v.as.m;
  uint32_t mask = (uint32_t)(m->capacity - 1);
  uint32_t idx = h & mask;
  for (;;) {
    EnlngMapEntry *e = &m->entries[idx];
    if (e->state == ENLNG_MAP_EMPTY)
      return enlng_make_null();
    if (e->state == ENLNG_MAP_OCCUPIED && e->hash == h && e->key_len == klen &&
        memcmp(enlng_entry_key(e), key, klen) == 0)
      return e->val;
    idx = (idx + 1u) & mask;
  }
}

static inline EnlngVal enlng_map_get_len(EnlngVal v, const char *key, size_t klen) {
  return enlng_map_get_hashed(v, key, klen, enlng_hash_str_len(key, klen));
}

static inline EnlngVal enlng_map_get(EnlngVal v, const char *key) {
  if (!key)
    return enlng_make_null();
  return enlng_map_get_len(v, key, strlen(key));
}

static inline void enlng_map_set_hashed(EnlngVal v, const char *key, size_t klen,
                                        uint32_t h, EnlngVal item) {
  if (v.type != ENLNG_VAL_MAP || !v.as.m || !key)
    return;
  ENLNG_NOT_FROZEN(v);
  enlng_str_mark_shared(item);
  EnlngMap *m = v.as.m;
  if (klen == 7 && memcmp(key, "__class", 7) == 0)
    m->is_instance = 1;
  if ((m->used + 1) * 4 > m->capacity * 3) {
    int ncap = (m->count * 2 >= m->capacity) ? m->capacity * 2 : m->capacity;
    enlng_map_rehash(m, ncap);
  }
  uint32_t mask = (uint32_t)(m->capacity - 1);
  uint32_t idx = h & mask;
  int first_tomb = -1;
  for (;;) {
    EnlngMapEntry *e = &m->entries[idx];
    if (e->state == ENLNG_MAP_EMPTY) {
      EnlngMapEntry *dst = (first_tomb >= 0) ? &m->entries[first_tomb] : e;
      if (first_tomb < 0)
        m->used++;
      dst->hash = h;
      dst->state = ENLNG_MAP_OCCUPIED;
      dst->key_len = (uint16_t)klen;
      if (klen <= ENLNG_MAP_SSO_LEN) {
        dst->is_heap_key = 0;
        memcpy(dst->k.sso, key, klen);
        dst->k.sso[klen] = '\0';
      } else {
        dst->is_heap_key = 1;
        dst->k.heap = (char *)malloc(klen + 1);
        memcpy(dst->k.heap, key, klen);
        dst->k.heap[klen] = '\0';
      }
      dst->val = item;
      m->count++;
      return;
    }
    if (e->state == ENLNG_MAP_TOMBSTONE) {
      if (first_tomb < 0)
        first_tomb = (int)idx;
    } else if (e->hash == h && e->key_len == klen &&
               memcmp(enlng_entry_key(e), key, klen) == 0) {
      e->val = item;
      return;
    }
    idx = (idx + 1u) & mask;
  }
}

static inline void enlng_map_set_len(EnlngVal v, const char *key, size_t klen, EnlngVal item) {
  enlng_map_set_hashed(v, key, klen, enlng_hash_str_len(key, klen), item);
}

static inline void enlng_map_set(EnlngVal v, const char *key, EnlngVal item) {
  if (!key)
    return;
  enlng_map_set_len(v, key, strlen(key), item);
}

static inline bool enlng_map_has_hashed(EnlngVal v, const char *key, size_t klen, uint32_t h) {
  if (v.type != ENLNG_VAL_MAP || !v.as.m || !key)
    return false;
  EnlngMap *m = v.as.m;
  uint32_t mask = (uint32_t)(m->capacity - 1);
  uint32_t idx = h & mask;
  for (;;) {
    EnlngMapEntry *e = &m->entries[idx];
    if (e->state == ENLNG_MAP_EMPTY)
      return false;
    if (e->state == ENLNG_MAP_OCCUPIED && e->hash == h && e->key_len == klen &&
        memcmp(enlng_entry_key(e), key, klen) == 0)
      return true;
    idx = (idx + 1u) & mask;
  }
}

static inline bool enlng_map_has_len(EnlngVal v, const char *key, size_t klen) {
  return enlng_map_has_hashed(v, key, klen, enlng_hash_str_len(key, klen));
}

static inline bool enlng_map_has(EnlngVal v, const char *key) {
  if (!key)
    return false;
  return enlng_map_has_len(v, key, strlen(key));
}

static inline EnlngVal enlng_map_get_val(EnlngVal m, EnlngVal kv) {
  if (kv.type != ENLNG_VAL_STRING || !kv.as.s)
    return enlng_make_null();
  EnlngStrHdr *kh = enlng_str_hdr(kv.as.s);
  size_t kl = kh ? (size_t)kh->len : strlen(kv.as.s);
  uint32_t h = kh ? enlng_str_hash_hdr(kh, kv.as.s, kl) : enlng_hash_str_len(kv.as.s, kl);
  return enlng_map_get_hashed(m, kv.as.s, kl, h);
}

static inline void enlng_map_set_val(EnlngVal m, EnlngVal kv, EnlngVal item) {
  if (kv.type != ENLNG_VAL_STRING || !kv.as.s)
    return;
  EnlngStrHdr *kh = enlng_str_hdr(kv.as.s);
  size_t kl = kh ? (size_t)kh->len : strlen(kv.as.s);
  uint32_t h = kh ? enlng_str_hash_hdr(kh, kv.as.s, kl) : enlng_hash_str_len(kv.as.s, kl);
  enlng_map_set_hashed(m, kv.as.s, kl, h, item);
}

static inline bool enlng_map_has_val(EnlngVal m, EnlngVal kv) {
  if (kv.type != ENLNG_VAL_STRING || !kv.as.s)
    return false;
  EnlngStrHdr *kh = enlng_str_hdr(kv.as.s);
  size_t kl = kh ? (size_t)kh->len : strlen(kv.as.s);
  uint32_t h = kh ? enlng_str_hash_hdr(kh, kv.as.s, kl) : enlng_hash_str_len(kv.as.s, kl);
  return enlng_map_has_hashed(m, kv.as.s, kl, h);
}

static inline EnlngVal enlng_map_keys(EnlngVal v) {
  EnlngList *l = enlng_list_create();
  if (v.type == ENLNG_VAL_MAP && v.as.m) {
    EnlngMap *m = v.as.m;
    for (int i = 0; i < m->capacity; i++) {
      EnlngMapEntry *e = &m->entries[i];
      if (e->state == ENLNG_MAP_OCCUPIED)
        enlng_list_push(l, enlng_make_string_len(enlng_entry_key(e), e->key_len));
    }
  }
  return enlng_make_list(l);
}

static inline EnlngVal enlng_map_values(EnlngVal v) {
  EnlngList *l = enlng_list_create();
  if (v.type == ENLNG_VAL_MAP && v.as.m) {
    EnlngMap *m = v.as.m;
    for (int i = 0; i < m->capacity; i++) {
      EnlngMapEntry *e = &m->entries[i];
      if (e->state == ENLNG_MAP_OCCUPIED)
        enlng_list_push(l, e->val);
    }
  }
  return enlng_make_list(l);
}

/* `freeze x as <value>`: a shallow copy, marked frozen, so freezing never
   locks a list that some other name still uses. */
static inline EnlngVal enlng_freeze_val(EnlngVal v) {
  if (v.type == ENLNG_VAL_LIST && v.as.l) {
    EnlngList *c = enlng_list_create();
    for (int i = 0; i < v.as.l->count; i++)
      enlng_list_push(c, v.as.l->items[i]);
    c->frozen = true;
    return enlng_make_list(c);
  }
  if (v.type == ENLNG_VAL_MAP && v.as.m) {
    EnlngMap *src = v.as.m;
    EnlngVal out = enlng_make_map(enlng_map_create());
    for (int b = 0; b < src->capacity; b++) {
      EnlngMapEntry *e = &src->entries[b];
      if (e->state == ENLNG_MAP_OCCUPIED)
        enlng_map_set_len(out, enlng_entry_key(e), e->key_len, e->val);
    }
    out.as.m->frozen = true;
    return out;
  }
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes) {
    EnlngBytes *src = v.as.bytes;
    EnlngBytes *c = enlng_bytes_create(src->len);
    if (src->len > 0 && src->data)
      memcpy(c->data, src->data, src->len);
    c->frozen = true;
    return enlng_make_bytes(c);
  }
  if (v.type == ENLNG_VAL_TENSOR && v.as.t) {
    EnlngTensor *src = v.as.t;
    size_t esz = src->dtype == ENLNG_TENSOR_F32 ? sizeof(float) : sizeof(double);
    size_t bytes = src->size * esz;
    EnlngTensor *c = (EnlngTensor *)calloc(1, sizeof(EnlngTensor));
    if (!c) enlng_out_of_memory(sizeof(EnlngTensor));
    c->raw_alloc = calloc(1, bytes + 64u);
    if (!c->raw_alloc) { free(c); enlng_out_of_memory(bytes + 64u); }
    c->data = (void *)(((uintptr_t)c->raw_alloc + 31u) & ~(uintptr_t)31u);
    c->dtype = src->dtype;
    c->ndim = src->ndim;
    memcpy(c->shape, src->shape, sizeof(src->shape));
    memcpy(c->strides, src->strides, sizeof(src->strides));
    c->size = src->size;
    if (bytes > 0) memcpy(c->data, src->data, bytes);
    c->frozen = true;
    enlng_gc_link_bytes(&c->gc, ENLNG_OBJ_TENSOR, bytes);
    EnlngVal tv; tv.type = ENLNG_VAL_TENSOR; tv.as.t = c;
    return tv;
  }
  return v;
}

/* `for each k in m`: a map is walked by its keys, a list or text item by item */
static inline EnlngVal enlng_builtin_split(EnlngVal str, EnlngVal sep);
static inline EnlngVal enlng_each_source(EnlngVal v) {
  if (v.type == ENLNG_VAL_GEN)
    return v;
  if (v.type == ENLNG_VAL_MAP)
    return enlng_map_keys(v);
  if (v.type == ENLNG_VAL_STRING) /* characters, found in one pass */
    return enlng_builtin_split(v, enlng_make_string(""));
  return v;
}

static inline EnlngVal enlng_builtin_next(EnlngVal g);

/* --- Native C-codegen shadow-root GC API --- */
typedef struct EnlngRootFrame {
  struct EnlngRootFrame *prev;
  EnlngVal **slots;
  int count;
} EnlngRootFrame;
static ENLNG_TLS EnlngRootFrame *enlng_native_roots = NULL;
static EnlngVal **enlng_native_globals = NULL;
static int enlng_native_global_count = 0;

static inline bool enlng_is_truthy(EnlngVal v);

static inline bool enlng_gen_step(EnlngVal gen, EnlngVal *out) {
  if (gen.type != ENLNG_VAL_GEN || !gen.as.gen)
    return false;
  EnlngGen *g = gen.as.gen;
  if (g->done)
    return false;
  if (!enlng_call_hook)
    enlng_throw("Cannot resume generator without an active execution engine.");
  EnlngVal *_rslots[1] = { &gen };
  EnlngRootFrame _rf = { enlng_native_roots, _rslots, 1 };
  enlng_native_roots = &_rf;
  EnlngVal res = enlng_call_hook(g->step_fn, 1, &g->state);
  enlng_native_roots = _rf.prev;
  if (res.type == ENLNG_VAL_LIST && res.as.l && res.as.l->count >= 2 &&
      enlng_is_truthy(res.as.l->items[0])) {
    *out = res.as.l->items[1];
    return true;
  }
  g->done = true;
  return false;
}

static inline bool enlng_iter_next(EnlngVal coll, int64_t *idx, EnlngVal *out) {
  if (coll.type == ENLNG_VAL_LIST && coll.as.l) {
    if (*idx < coll.as.l->count) {
      *out = coll.as.l->items[(*idx)++];
      return true;
    }
    return false;
  }
  if (coll.type == ENLNG_VAL_GEN)
    return enlng_gen_step(coll, out);
  return false;
}

/* `for i from a to b by s`: a positive step counts up to b, a negative one
   counts down to b, and a step of 0 would never end. */
static inline void enlng_check_step(int64_t step) {
  if (step == 0)
    enlng_throw("This loop would never end because the step is 0. Use a "
                "step such as 1, or -1 to count down.");
}

/* --- Collector (used by the built-in interpreter) ---
   enlng_gc_mark_val() marks what a root value reaches, with an explicit stack
   so deep nesting cannot overflow the C stack; enlng_gc_sweep() frees every
   object left unmarked. Set ENLNG_GC_STRESS=1 to collect at every chance and
   fill freed memory with junk, which makes a missing root show up at once. */
static EnlngObj **enlng_gc_stack = NULL;
static size_t enlng_gc_sp = 0, enlng_gc_cap = 0;
static int enlng_gc_stress = -1;

static inline EnlngObj *enlng_gc_obj_of(EnlngVal v) {
  if ((v.type == ENLNG_VAL_STRING || v.type == ENLNG_VAL_BIG) && v.as.s) {
    EnlngStrHdr *h = ((EnlngStrHdr *)v.as.s) - 1;
    if (h->gc.magic == ENLNG_GC_MAGIC && h->gc.kind == ENLNG_OBJ_STRING)
      return (h->flags & ENLNG_STR_IMMORTAL) ? NULL : &h->gc;
    return NULL;
  }
  if (v.type == ENLNG_VAL_LIST && v.as.l)
    return &v.as.l->gc;
  if (v.type == ENLNG_VAL_MAP && v.as.m)
    return &v.as.m->gc;
  if (v.type == ENLNG_VAL_FUNC && v.as.fn)
    return &v.as.fn->gc;
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes)
    return &v.as.bytes->gc;
  if (v.type == ENLNG_VAL_CELL && v.as.cell)
    return &v.as.cell->gc;
  if (v.type == ENLNG_VAL_GEN && v.as.gen)
    return &v.as.gen->gc;
  if (v.type == ENLNG_VAL_TENSOR && v.as.t)
    return &v.as.t->gc;
  return NULL;
}

static inline void enlng_gc_push(EnlngVal v) {
  EnlngObj *o = enlng_gc_obj_of(v);
  if (!o || o->mark)
    return;
  o->mark = 1;
  if (o->kind == ENLNG_OBJ_STRING || o->kind == ENLNG_OBJ_BYTES ||
      o->kind == ENLNG_OBJ_TENSOR)
    return;
  if (enlng_gc_sp >= enlng_gc_cap) {
    enlng_gc_cap = enlng_gc_cap ? enlng_gc_cap * 2 : 256;
    enlng_gc_stack = (EnlngObj **)realloc(enlng_gc_stack, sizeof(EnlngObj *) * enlng_gc_cap);
  }
  enlng_gc_stack[enlng_gc_sp++] = o;
}

static inline void enlng_gc_mark_val(EnlngVal v) {
  enlng_gc_push(v);
  while (enlng_gc_sp > 0) {
    EnlngObj *o = enlng_gc_stack[--enlng_gc_sp];
    if (o->kind == ENLNG_OBJ_LIST) {
      EnlngList *l = (EnlngList *)o;
      for (int i = 0; i < l->count; i++)
        enlng_gc_push(l->items[i]);
    } else if (o->kind == ENLNG_OBJ_MAP) {
      EnlngMap *m = (EnlngMap *)o;
      for (int b = 0; b < m->capacity; b++)
        if (m->entries[b].state == ENLNG_MAP_OCCUPIED)
          enlng_gc_push(m->entries[b].val);
    } else if (o->kind == ENLNG_OBJ_FUNC) {
      EnlngFunc *fn = (EnlngFunc *)o;
      for (int i = 0; i < fn->ncap; i++)
        enlng_gc_push(fn->caps[i]);
    } else if (o->kind == ENLNG_OBJ_CELL) {
      enlng_gc_push(((EnlngCell *)o)->value);
    } else if (o->kind == ENLNG_OBJ_GEN) {
      EnlngGen *g = (EnlngGen *)o;
      enlng_gc_push(g->step_fn);
      enlng_gc_push(g->state);
    }
  }
}

static inline void enlng_gc_free_obj(EnlngObj *o) {
  bool junk = enlng_gc_stress > 0;
  if (o->kind == ENLNG_OBJ_LIST) {
    EnlngList *l = (EnlngList *)o;
    if (junk)
      memset(l->items, 0xDD, sizeof(EnlngVal) * (size_t)l->capacity);
    free(l->items);
  } else if (o->kind == ENLNG_OBJ_MAP) {
    EnlngMap *m = (EnlngMap *)o;
    for (int b = 0; b < m->capacity; b++) {
      EnlngMapEntry *e = &m->entries[b];
      if (e->state == ENLNG_MAP_OCCUPIED && e->is_heap_key)
        free(e->k.heap);
    }
    free(m->entries);
  } else if (o->kind == ENLNG_OBJ_FUNC) {
    free(((EnlngFunc *)o)->caps);
  } else if (o->kind == ENLNG_OBJ_BYTES) {
    EnlngBytes *b = (EnlngBytes *)o;
    if (junk && b->data && b->cap > 0)
      memset(b->data, 0xDD, b->cap);
    free(b->data);
  } else if (o->kind == ENLNG_OBJ_TENSOR) {
    EnlngTensor *t = (EnlngTensor *)o;
    if (junk && t->raw_alloc)
      memset(t->data, 0xDD, t->size * (t->dtype == ENLNG_TENSOR_F32 ? sizeof(float) : sizeof(double)));
    free(t->raw_alloc);
  } else if (junk && o->kind == ENLNG_OBJ_STRING) {
    EnlngStrHdr *h = (EnlngStrHdr *)o;
    memset((char *)(h + 1), 0xDD, (size_t)h->len);
  }
  if (junk)
    o->magic = 0;
  free(o);
}

static inline void enlng_gc_sweep(void) {
  EnlngObj **link = &enlng_gc_all;
  size_t alive = 0;
  size_t alive_bytes = 0;
  while (*link) {
    EnlngObj *o = *link;
    if (o->mark) {
      o->mark = 0;
      alive++;
      if (o->kind == ENLNG_OBJ_STRING)
        alive_bytes += (size_t)((EnlngStrHdr *)o)->cap + 1;
      else if (o->kind == ENLNG_OBJ_BYTES)
        alive_bytes += ((EnlngBytes *)o)->cap;
      else if (o->kind == ENLNG_OBJ_TENSOR) {
        EnlngTensor *t = (EnlngTensor *)o;
        alive_bytes += t->size * (t->dtype == ENLNG_TENSOR_F32 ? sizeof(float) : sizeof(double));
      }
      link = &o->next;
    } else {
      *link = o->next;
      enlng_gc_free_obj(o);
    }
  }
  enlng_gc_count = alive;
  enlng_gc_live = alive;
  enlng_gc_new = 0;
  enlng_gc_bytes_live = alive_bytes;
  enlng_gc_bytes_new = 0;
}

/* Time to collect: many objects, or many bytes of text, were made since the
   last time, relative to how much was still in use then. */
static ENLNG_TLS int enlng_gc_hold = 0; /* per-thread GC hold around multi-alloc maps */
static inline bool enlng_gc_due(void) {
  if (enlng_gc_hold > 0)
    return false;
  if (enlng_gc_stress < 0) {
    const char *e = getenv("ENLNG_GC_STRESS");
    enlng_gc_stress = (e && e[0] == '1') ? 1 : 0;
  }
  if (enlng_gc_stress)
    return true;
#if defined(__GNUC__) || defined(__clang__)
  size_t gnew = __atomic_load_n(&enlng_gc_new, __ATOMIC_RELAXED);
  size_t glive = __atomic_load_n(&enlng_gc_live, __ATOMIC_RELAXED);
  size_t bnew = __atomic_load_n(&enlng_gc_bytes_new, __ATOMIC_RELAXED);
  size_t blive = __atomic_load_n(&enlng_gc_bytes_live, __ATOMIC_RELAXED);
#else
  size_t gnew = enlng_gc_new;
  size_t glive = enlng_gc_live;
  size_t bnew = enlng_gc_bytes_new;
  size_t blive = enlng_gc_bytes_live;
#endif
  if (gnew > 100000 && gnew > glive)
    return true;
  return bnew > ((size_t)64 << 20) && bnew > blive;
}

/* Values the collector must keep while run together waits for its threads */
static EnlngVal enlng_gc_extra[256];
static int enlng_gc_nextra = 0;

static volatile sig_atomic_t enlng_sig_pending_mask = 0;
static inline int enlng_sig_dispatch_pending(void);
static inline void enlng_gc_mark_runtime_roots(void);
static inline void enlng_gc_safepoint(void);
static void enlng_gc_collect_stw(void);

static inline void enlng_gc_collect_native(void) {
  if (__builtin_expect(enlng_sig_pending_mask != 0, 0))
    enlng_sig_dispatch_pending();
  enlng_gc_safepoint();
  if (enlng_gc_due())
    enlng_gc_collect_stw();
}

static inline void enlng_gc_tick(uint32_t *tick) {
  if (__builtin_expect(enlng_gc_stress != 0, 0) ||
      __builtin_expect((((*tick)++) & 1023u) == 0u, 0))
    enlng_gc_collect_native();
}

/* --- Container Length --- */
static inline int64_t enlng_count_of(EnlngVal v) {
  if (v.type == ENLNG_VAL_LIST && v.as.l)
    return v.as.l->count;
  if (v.type == ENLNG_VAL_STRING && v.as.s) {
    EnlngStrHdr *h = enlng_str_hdr(v.as.s);
    if (h && (h->flags & ENLNG_STR_ASCII))
      return (int64_t)h->len;
    return enlng_u8_count(v.as.s);
  }
  if (v.type == ENLNG_VAL_MAP && v.as.m)
    return (int64_t)v.as.m->count;
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes)
    return (int64_t)v.as.bytes->len;
  if (v.type == ENLNG_VAL_TENSOR && v.as.t)
    return v.as.t->ndim > 0 ? (int64_t)v.as.t->shape[0] : (int64_t)v.as.t->size;
  return 0;
}

/* --- List Get & Set --- */
static inline EnlngVal enlng_list_get(EnlngVal v, int64_t idx) {
  if (v.type == ENLNG_VAL_LIST && v.as.l) {
    if (idx < 0 || idx >= v.as.l->count)
      return enlng_make_null();
    return v.as.l->items[idx];
  }
  if (v.type == ENLNG_VAL_STRING && v.as.s) {
    if (idx < 0)
      return enlng_make_null();
    const char *p = v.as.s + enlng_u8_off(v.as.s, idx);
    if (*p == '\0')
      return enlng_make_null();
    char buf[8];
    int k = enlng_u8_step(p);
    memcpy(buf, p, (size_t)k);
    buf[k] = '\0';
    return enlng_make_string(buf);
  }
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes) {
    if (idx < 0 || (uint64_t)idx >= (uint64_t)v.as.bytes->len)
      return enlng_make_null();
    return enlng_make_int((int64_t)v.as.bytes->data[idx]);
  }
  return enlng_make_null();
}

static inline void enlng_list_set(EnlngVal v, int64_t idx, EnlngVal item) {
  if (v.type == ENLNG_VAL_LIST && v.as.l && idx >= 0) {
    ENLNG_NOT_FROZEN(v);
    enlng_str_mark_shared(item);
    while (v.as.l->count <= idx) {
      enlng_list_push(v.as.l, enlng_make_null());
    }
    v.as.l->items[idx] = item;
  }
}

static inline bool enlng_list_get_i64_fast(EnlngVal v, int64_t idx, int64_t *out) {
  if (__builtin_expect(v.type == ENLNG_VAL_LIST && v.as.l != NULL, 1)) {
    EnlngList *l = v.as.l;
    if (idx < 0)
      idx += l->count;
    if ((uint64_t)idx < (uint64_t)l->count) {
      EnlngVal it = l->items[idx];
      if (it.type == ENLNG_VAL_INT) {
        *out = it.as.i;
        return true;
      }
      if (it.type == ENLNG_VAL_BOOL) {
        *out = it.as.b ? 1 : 0;
        return true;
      }
    }
  }
  return false;
}

static inline bool enlng_list_set_i64_fast(EnlngVal v, int64_t idx, int64_t val) {
  if (__builtin_expect(v.type == ENLNG_VAL_LIST && v.as.l != NULL && !v.as.l->frozen, 1)) {
    EnlngList *l = v.as.l;
    if (idx < 0)
      idx += l->count;
    if ((uint64_t)idx < (uint64_t)l->count) {
      l->items[idx] = enlng_make_int(val);
      return true;
    }
  }
  return false;
}

/* --- Universal Container Get & Set (Handles Lists, Strings, and Maps) --- */
static inline EnlngVal enlng_container_get(EnlngVal c, EnlngVal key) {
  if (c.type == ENLNG_VAL_MAP) {
    if (key.type == ENLNG_VAL_STRING)
      return key.as.s ? enlng_map_get_val(c, key) : enlng_make_null();
    char buf[32];
    size_t kl;
    const char *ks = enlng_i64_to_str(enlng_val_to_int(key), buf, &kl);
    return enlng_map_get_len(c, ks, kl);
  }
  if (c.type == ENLNG_VAL_LIST || c.type == ENLNG_VAL_STRING || c.type == ENLNG_VAL_BYTES) {
    if (key.type == ENLNG_VAL_STRING && key.as.s) {
      if (strcmp(key.as.s, "at_last") == 0) {
        int64_t cnt = enlng_count_of(c);
        return enlng_list_get(c, cnt > 0 ? cnt - 1 : 0);
      }
      if (strcmp(key.as.s, "at_first") == 0) {
        return enlng_list_get(c, 0);
      }
    }
    int64_t idx = enlng_val_to_int(key);
    int64_t cnt = enlng_count_of(c);
    if (idx < 0)
      idx += cnt;
    return enlng_list_get(c, idx);
  }
  return enlng_make_null();
}

static inline void enlng_container_set(EnlngVal c, EnlngVal key, EnlngVal val) {
  if (c.type == ENLNG_VAL_MAP) {
    if (key.type == ENLNG_VAL_STRING) {
      if (key.as.s)
        enlng_map_set_val(c, key, val);
    } else {
      char buf[32];
      size_t kl;
      const char *ks = enlng_i64_to_str(enlng_val_to_int(key), buf, &kl);
      enlng_map_set_len(c, ks, kl, val);
    }
    return;
  }
  if (c.type == ENLNG_VAL_LIST) {
    int64_t idx = enlng_val_to_int(key);
    int64_t cnt = enlng_count_of(c);
    if (idx < 0)
      idx += cnt;
    enlng_list_set(c, idx, val);
    return;
  }
  if (c.type == ENLNG_VAL_BYTES && c.as.bytes) {
    ENLNG_NOT_FROZEN(c);
    int64_t idx = enlng_val_to_int(key);
    int64_t cnt = (int64_t)c.as.bytes->len;
    if (idx < 0)
      idx += cnt;
    if (idx < 0 || idx >= cnt)
      enlng_throw("Byte index out of range.");
    if (val.type != ENLNG_VAL_INT || val.as.i < 0 || val.as.i > 255)
      enlng_throw("Byte value must be a whole number from 0 to 255.");
    c.as.bytes->data[idx] = (uint8_t)val.as.i;
    return;
  }
}

/* In-place list swap */
static inline void enlng_list_swap(EnlngVal v, int64_t i, int64_t j) {
  if (v.type == ENLNG_VAL_LIST && v.as.l) {
    ENLNG_NOT_FROZEN(v);
    if (i >= 0 && i < v.as.l->count && j >= 0 && j < v.as.l->count) {
      EnlngVal temp = v.as.l->items[i];
      v.as.l->items[i] = v.as.l->items[j];
      v.as.l->items[j] = temp;
    }
  }
}

/* In-place list reverse */
static inline void enlng_list_reverse(EnlngVal v) {
  if (v.type == ENLNG_VAL_LIST && v.as.l) {
    int left = 0;
    int right = v.as.l->count - 1;
    while (left < right) {
      EnlngVal temp = v.as.l->items[left];
      v.as.l->items[left] = v.as.l->items[right];
      v.as.l->items[right] = temp;
      left++;
      right--;
    }
  }
}

/* Reversal expression */
static inline EnlngVal enlng_val_reverse(EnlngVal v) {
  if (v.type == ENLNG_VAL_STRING && v.as.s) {
    size_t len = strlen(v.as.s);
    char *rev = (char *)malloc(len + 1);
    size_t at = len;
    for (const char *p = v.as.s; *p;) {
      int k = enlng_u8_step(p);
      at -= (size_t)k;
      memcpy(rev + at, p, (size_t)k);
      p += k;
    }
    rev[len] = '\0';
    EnlngVal res = enlng_make_string(rev);
    free(rev);
    return res;
  }
  if (v.type == ENLNG_VAL_LIST && v.as.l) {
    EnlngList *copy = enlng_list_create();
    for (int i = v.as.l->count - 1; i >= 0; i--) {
      enlng_list_push(copy, v.as.l->items[i]);
    }
    return enlng_make_list(copy);
  }
  return v;
}

/* Permutation / arrangement expression */
static inline EnlngVal enlng_val_arrange(EnlngVal target, EnlngVal indices) {
  if (target.type == ENLNG_VAL_STRING && target.as.s) {
    int64_t n = enlng_u8_count(target.as.s);
    int count = 0;
    EnlngVal *picks = NULL;
    if (indices.type == ENLNG_VAL_LIST && indices.as.l) {
      count = indices.as.l->count;
      picks = indices.as.l->items;
    } else if (indices.type == ENLNG_VAL_INT) {
      count = 1;
      picks = &indices;
    }
    if (picks) {
      char *buf = (char *)malloc((size_t)count * 4 + 1);
      size_t out_len = 0;
      for (int i = 0; i < count; i++) {
        int64_t idx = enlng_val_to_int(picks[i]);
        if (idx < 0) idx = n + idx;
        if (idx >= 0 && idx < n) {
          const char *p = target.as.s + enlng_u8_off(target.as.s, idx);
          int k = enlng_u8_step(p);
          memcpy(buf + out_len, p, (size_t)k);
          out_len += (size_t)k;
        }
      }
      buf[out_len] = '\0';
      EnlngVal res = enlng_make_string(buf);
      free(buf);
      return res;
    }
  }
  if (target.type == ENLNG_VAL_LIST && target.as.l) {
    int n = target.as.l->count;
    if (indices.type == ENLNG_VAL_LIST && indices.as.l) {
      EnlngList *copy = enlng_list_create();
      int count = indices.as.l->count;
      for (int i = 0; i < count; i++) {
        int64_t idx = enlng_val_to_int(indices.as.l->items[i]);
        if (idx < 0) idx = n + idx;
        if (idx >= 0 && idx < n) {
          enlng_list_push(copy, target.as.l->items[idx]);
        }
      }
      return enlng_make_list(copy);
    }
    if (indices.type == ENLNG_VAL_INT) {
      EnlngList *copy = enlng_list_create();
      int64_t idx = indices.as.i;
      if (idx < 0) idx = n + idx;
      if (idx >= 0 && idx < n) {
        enlng_list_push(copy, target.as.l->items[idx]);
      }
      return enlng_make_list(copy);
    }
  }
  return target;
}

/* --- Truthiness & Comparison --- */
static inline bool enlng_is_truthy(EnlngVal v) {
  if (v.type == ENLNG_VAL_BOOL)
    return v.as.b;
  if (v.type == ENLNG_VAL_INT)
    return v.as.i != 0;
  if (v.type == ENLNG_VAL_BIG)
    return true;
  if (v.type == ENLNG_VAL_FLOAT)
    return v.as.f != 0.0;
  if (v.type == ENLNG_VAL_STRING)
    return v.as.s && v.as.s[0] != '\0';
  if (v.type == ENLNG_VAL_LIST)
    return v.as.l && v.as.l->count > 0;
  if (v.type == ENLNG_VAL_MAP)
    return v.as.m && v.as.m->count > 0;
  if (v.type == ENLNG_VAL_BYTES)
    return v.as.bytes && v.as.bytes->len > 0;
  if (v.type == ENLNG_VAL_FUNC || v.type == ENLNG_VAL_CELL || v.type == ENLNG_VAL_GEN)
    return true;
  return false;
}

/* --- OOP Operator Overloading Registry --- */
#define ENLNG_MAX_OOP_OPS 512
typedef struct {
  char cls[64];
  char op[24];
  EnlngVal fn;
} EnlngOopOpEntry;

static EnlngOopOpEntry enlng_oop_ops[ENLNG_MAX_OOP_OPS];
static int enlng_oop_op_count = 0;
static ENLNG_TLS int enlng_op_depth = 0;

static inline void enlng_gc_mark_oop_roots(void) {
  for (int i = 0; i < enlng_oop_op_count; i++)
    enlng_gc_mark_val(enlng_oop_ops[i].fn);
}

static inline bool enlng_oop_find_op(EnlngVal obj, const char *op, EnlngVal *out_fn) {
  if (enlng_oop_op_count == 0 || obj.type != ENLNG_VAL_MAP || !obj.as.m ||
      !obj.as.m->is_instance)
    return false;
  EnlngVal cv = enlng_map_get_len(obj, "__class", 7);
  if (cv.type != ENLNG_VAL_STRING || !cv.as.s)
    return false;
  const char *cname = cv.as.s;
  for (int i = enlng_oop_op_count - 1; i >= 0; i--) {
    if (strcmp(enlng_oop_ops[i].op, op) == 0 &&
        strcmp(enlng_oop_ops[i].cls, cname) == 0) {
      *out_fn = enlng_oop_ops[i].fn;
      return true;
    }
  }
  return false;
}

static inline bool enlng_oop_call_op(EnlngVal obj, const char *op, int extra_argc,
                                     EnlngVal arg1, EnlngVal *out_res) {
  EnlngVal fn;
  if (!enlng_oop_find_op(obj, op, &fn))
    return false;
  if (!enlng_call_hook)
    enlng_throw("Cannot invoke operator method without an active execution engine.");
  if (enlng_op_depth >= 32) {
    enlng_op_depth = 0;
    enlng_throw("Operator overload recursion limit exceeded.");
  }
  int saved = enlng_op_depth;
  enlng_op_depth = saved + 1;
  EnlngVal args[2];
  args[0] = obj;
  args[1] = arg1;
  EnlngVal *_rslots[2] = { &args[0], &args[1] };
  EnlngRootFrame _rf = { enlng_native_roots, _rslots, 2 };
  enlng_native_roots = &_rf;
  EnlngVal r = enlng_call_hook(fn, 1 + extra_argc, args);
  enlng_native_roots = _rf.prev;
  enlng_op_depth = saved;
  *out_res = r;
  return true;
}

static inline EnlngVal enlng_builtin___oop_reg_op(EnlngVal cls, EnlngVal op, EnlngVal fn) {
  if (cls.type != ENLNG_VAL_STRING || !cls.as.s ||
      op.type != ENLNG_VAL_STRING || !op.as.s ||
      fn.type != ENLNG_VAL_FUNC)
    return enlng_make_null();
  enlng_heap_lock();
  for (int i = 0; i < enlng_oop_op_count; i++) {
    if (strcmp(enlng_oop_ops[i].cls, cls.as.s) == 0 &&
        strcmp(enlng_oop_ops[i].op, op.as.s) == 0) {
      enlng_oop_ops[i].fn = fn;
      enlng_heap_unlock();
      return enlng_make_null();
    }
  }
  if (enlng_oop_op_count < ENLNG_MAX_OOP_OPS) {
    EnlngOopOpEntry *e = &enlng_oop_ops[enlng_oop_op_count++];
    snprintf(e->cls, sizeof(e->cls), "%s", cls.as.s);
    snprintf(e->op, sizeof(e->op), "%s", op.as.s);
    e->fn = fn;
  }
  enlng_heap_unlock();
  return enlng_make_null();
}

static inline double enlng_num_d(EnlngVal v);
static inline bool enlng_is_num(EnlngVal v);
static inline bool enlng_vals_equal(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_INT)
    return a.as.i == b.as.i;
  if (a.type == ENLNG_VAL_BIG || b.type == ENLNG_VAL_BIG) {
    if (enlng_is_whole(a) && enlng_is_whole(b))
      return enlng_big_cmp(a, b) == 0;
    return enlng_is_num(a) && enlng_is_num(b) && enlng_num_d(a) == enlng_num_d(b);
  }
  if (a.type == ENLNG_VAL_FLOAT && b.type == ENLNG_VAL_FLOAT)
    return a.as.f == b.as.f;
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_FLOAT)
    return (double)a.as.i == b.as.f;
  if (a.type == ENLNG_VAL_FLOAT && b.type == ENLNG_VAL_INT)
    return a.as.f == (double)b.as.i;
  if (a.type == ENLNG_VAL_BOOL && b.type == ENLNG_VAL_BOOL)
    return a.as.b == b.as.b;
  if (a.type == ENLNG_VAL_STRING && b.type == ENLNG_VAL_STRING) {
    if (!a.as.s && !b.as.s)
      return true;
    if (!a.as.s || !b.as.s)
      return false;
    return strcmp(a.as.s, b.as.s) == 0;
  }
  if (a.type == ENLNG_VAL_NULL && b.type == ENLNG_VAL_NULL)
    return true;
  if (a.type == ENLNG_VAL_FUNC && b.type == ENLNG_VAL_FUNC)
    return a.as.fn == b.as.fn ||
           (a.as.fn->ncap == 0 && b.as.fn->ncap == 0 &&
            strcmp(a.as.fn->name, b.as.fn->name) == 0);
  /* Lists and maps are equal when they hold equal items. */
  if (a.type == ENLNG_VAL_LIST && b.type == ENLNG_VAL_LIST) {
    if (a.as.l == b.as.l)
      return true;
    if (!a.as.l || !b.as.l || a.as.l->count != b.as.l->count)
      return false;
    for (int i = 0; i < a.as.l->count; i++)
      if (!enlng_vals_equal(a.as.l->items[i], b.as.l->items[i]))
        return false;
    return true;
  }
  if (a.type == ENLNG_VAL_MAP && b.type == ENLNG_VAL_MAP) {
    if (a.as.m == b.as.m)
      return true;
    EnlngVal op_res;
    if (a.as.m && a.as.m->is_instance &&
        enlng_oop_call_op(a, "__eq__", 1, b, &op_res))
      return enlng_is_truthy(op_res);
    if (!a.as.m || !b.as.m || a.as.m->count != b.as.m->count)
      return false;
    for (int i = 0; i < a.as.m->capacity; i++) {
      EnlngMapEntry *e = &a.as.m->entries[i];
      if (e->state == ENLNG_MAP_OCCUPIED) {
        const char *ek = enlng_entry_key(e);
        if (!enlng_map_has_len(b, ek, e->key_len) ||
            !enlng_vals_equal(e->val, enlng_map_get_len(b, ek, e->key_len)))
          return false;
      }
    }
    return true;
  }
  if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance &&
      b.type != ENLNG_VAL_NULL) {
    EnlngVal op_res;
    if (enlng_oop_call_op(a, "__eq__", 1, b, &op_res))
      return enlng_is_truthy(op_res);
  }
  if (a.type == ENLNG_VAL_BYTES && b.type == ENLNG_VAL_BYTES) {
    if (a.as.bytes == b.as.bytes)
      return true;
    if (!a.as.bytes || !b.as.bytes || a.as.bytes->len != b.as.bytes->len)
      return false;
    if (a.as.bytes->len == 0)
      return true;
    return memcmp(a.as.bytes->data, b.as.bytes->data, a.as.bytes->len) == 0;
  }
  if (a.type == ENLNG_VAL_CELL && b.type == ENLNG_VAL_CELL)
    return a.as.cell == b.as.cell;
  if (a.type == ENLNG_VAL_TENSOR && b.type == ENLNG_VAL_TENSOR) {
    EnlngTensor *ta = a.as.t, *tb = b.as.t;
    if (ta == tb) return true;
    if (!ta || !tb || ta->dtype != tb->dtype || ta->ndim != tb->ndim || ta->size != tb->size)
      return false;
    for (int d = 0; d < ta->ndim; d++)
      if (ta->shape[d] != tb->shape[d]) return false;
    if (ta->dtype == ENLNG_TENSOR_F32) {
      const float *pa = (const float *)ta->data, *pb = (const float *)tb->data;
      for (size_t i = 0; i < ta->size; i++) if (pa[i] != pb[i]) return false;
    } else {
      const double *pa = (const double *)ta->data, *pb = (const double *)tb->data;
      for (size_t i = 0; i < ta->size; i++) if (pa[i] != pb[i]) return false;
    }
    return true;
  }
  if (a.type == ENLNG_VAL_GEN && b.type == ENLNG_VAL_GEN)
    return a.as.gen == b.as.gen;
  return false;
}

static inline bool enlng_vals_gt(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_INT)
    return a.as.i > b.as.i;
  if (a.type == ENLNG_VAL_BIG || b.type == ENLNG_VAL_BIG) {
    if (enlng_is_whole(a) && enlng_is_whole(b))
      return enlng_big_cmp(a, b) > 0;
    return enlng_is_num(a) && enlng_is_num(b) && enlng_num_d(a) > enlng_num_d(b);
  }
  if (a.type == ENLNG_VAL_FLOAT && b.type == ENLNG_VAL_FLOAT)
    return a.as.f > b.as.f;
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_FLOAT)
    return (double)a.as.i > b.as.f;
  if (a.type == ENLNG_VAL_FLOAT && b.type == ENLNG_VAL_INT)
    return a.as.f > (double)b.as.i;
  if (a.type == ENLNG_VAL_STRING && b.type == ENLNG_VAL_STRING)
    return strcmp(a.as.s, b.as.s) > 0;
  if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance) {
    EnlngVal op_res;
    if (enlng_oop_call_op(a, "__gt__", 1, b, &op_res))
      return enlng_is_truthy(op_res);
    if (enlng_oop_find_op(a, "__lt__", &op_res)) {
      if (enlng_oop_call_op(b, "__lt__", 1, a, &op_res))
        return enlng_is_truthy(op_res);
    }
  }
  return false;
}

static inline bool enlng_vals_lt(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_INT)
    return a.as.i < b.as.i;
  if (a.type == ENLNG_VAL_BIG || b.type == ENLNG_VAL_BIG) {
    if (enlng_is_whole(a) && enlng_is_whole(b))
      return enlng_big_cmp(a, b) < 0;
    return enlng_is_num(a) && enlng_is_num(b) && enlng_num_d(a) < enlng_num_d(b);
  }
  if (a.type == ENLNG_VAL_FLOAT && b.type == ENLNG_VAL_FLOAT)
    return a.as.f < b.as.f;
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_FLOAT)
    return (double)a.as.i < b.as.f;
  if (a.type == ENLNG_VAL_FLOAT && b.type == ENLNG_VAL_INT)
    return a.as.f < (double)b.as.i;
  if (a.type == ENLNG_VAL_STRING && b.type == ENLNG_VAL_STRING)
    return strcmp(a.as.s, b.as.s) < 0;
  if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance) {
    EnlngVal op_res;
    if (enlng_oop_call_op(a, "__lt__", 1, b, &op_res))
      return enlng_is_truthy(op_res);
  }
  return false;
}

static inline bool enlng_vals_gte(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance) {
    EnlngVal op_res;
    if (enlng_oop_call_op(a, "__ge__", 1, b, &op_res))
      return enlng_is_truthy(op_res);
  }
  return enlng_vals_gt(a, b) || enlng_vals_equal(a, b);
}

static inline bool enlng_vals_lte(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance) {
    EnlngVal op_res;
    if (enlng_oop_call_op(a, "__le__", 1, b, &op_res))
      return enlng_is_truthy(op_res);
  }
  return enlng_vals_lt(a, b) || enlng_vals_equal(a, b);
}

/* In-place list sort: a stable merge sort, so equal items keep their order */
static inline void enlng_merge_sort(EnlngVal *a, EnlngVal *tmp, int n,
                                    bool descending) {
  if (n < 2)
    return;
  int mid = n / 2;
  enlng_merge_sort(a, tmp, mid, descending);
  enlng_merge_sort(a + mid, tmp, n - mid, descending);
  int i = 0, j = mid, k = 0;
  while (i < mid && j < n) {
    /* take from the right half only when it must come first */
    bool right_first = descending ? enlng_vals_lt(a[i], a[j])
                                  : enlng_vals_gt(a[i], a[j]);
    tmp[k++] = right_first ? a[j++] : a[i++];
  }
  while (i < mid)
    tmp[k++] = a[i++];
  while (j < n)
    tmp[k++] = a[j++];
  memcpy(a, tmp, sizeof(EnlngVal) * (size_t)n);
}

static inline void enlng_list_sort(EnlngVal v, bool descending) {
  if (v.type == ENLNG_VAL_LIST && v.as.l) {
    ENLNG_NOT_FROZEN(v);
    int n = v.as.l->count;
    if (n < 2)
      return;
    EnlngVal *tmp = (EnlngVal *)malloc(sizeof(EnlngVal) * (size_t)n);
    enlng_merge_sort(v.as.l->items, tmp, n, descending);
    free(tmp);
  }
}

static inline const char *enlng_val_to_str_buf(EnlngVal v, char *buf,
                                               size_t sz) {
  if ((v.type == ENLNG_VAL_STRING || v.type == ENLNG_VAL_BIG) && v.as.s)
    return v.as.s;
  if (v.type == ENLNG_VAL_INT) {
    snprintf(buf, sz, "%lld", (long long)v.as.i);
    return buf;
  }
  if (v.type == ENLNG_VAL_FLOAT) {
    snprintf(buf, sz, "%g", v.as.f);
    return buf;
  }
  if (v.type == ENLNG_VAL_BOOL) {
    return v.as.b ? "true" : "false";
  }
  if (v.type == ENLNG_VAL_FUNC) {
    snprintf(buf, sz, "<function %s>", v.as.fn->shown);
    return buf;
  }
  if (v.type == ENLNG_VAL_BYTES) {
    snprintf(buf, sz, "<bytes len=%lu>",
             (unsigned long)(v.as.bytes ? v.as.bytes->len : 0));
    return buf;
  }
  return "";
}


/* --- run together ---------------------------------------------------------
   Each line of `run together:` is a function that runs in its own thread.
   Only one thread runs Enlng code at a time (it holds enlng_gil); a thread
   lets the others run while it waits for the clock, the network, a web page,
   a command or typed input (enlng_wait_begin/end). Nothing made by the
   program is touched while waiting, and the collector does not run then. */
static void enlng_thread_park(void);
static void enlng_thread_unpark(void);

static int enlng_threads_on = 0; /* legacy compatibility flag (no-GIL STW GC) */
static inline void enlng_gil_lock(void) {}
static inline void enlng_gil_unlock(void) {}

static inline void enlng_wait_begin(void) { enlng_thread_park(); }
static inline void enlng_wait_end(void) { enlng_thread_unpark(); }

/* --- Arithmetic --- */
static inline bool enlng_is_num(EnlngVal v) {
  return v.type == ENLNG_VAL_INT || v.type == ENLNG_VAL_FLOAT || v.type == ENLNG_VAL_BIG;
}

static inline double enlng_num_d(EnlngVal v) {
  if (v.type == ENLNG_VAL_BIG)
    return strtod(v.as.s, NULL);
  return v.type == ENLNG_VAL_FLOAT ? v.as.f : (double)v.as.i;
}

static inline const char *enlng_kind(EnlngVal v) {
  switch (v.type) {
  case ENLNG_VAL_INT:
  case ENLNG_VAL_BIG:
  case ENLNG_VAL_FLOAT: return "a number";
  case ENLNG_VAL_STRING: return "text";
  case ENLNG_VAL_BOOL: return "true/false";
  case ENLNG_VAL_LIST: return "a list";
  case ENLNG_VAL_MAP: return "a map";
  case ENLNG_VAL_FUNC: return "a function";
  case ENLNG_VAL_BYTES: return "bytes";
  case ENLNG_VAL_CELL: return "a cell";
  case ENLNG_VAL_GEN: return "a generator";
  case ENLNG_VAL_TENSOR: return "a tensor";
  default: return "null";
  }
}

/* An operator was given values it cannot work on, such as "a" minus 1. */
static inline void enlng_bad_operands(const char *op, EnlngVal a, EnlngVal b) {
  char msg[300];
  snprintf(msg, sizeof(msg), "'%s' needs two numbers, but got %s and %s.%s", op,
           enlng_kind(a), enlng_kind(b),
           (a.type == ENLNG_VAL_NULL || b.type == ENLNG_VAL_NULL)
               ? " A missing key or position gives null; check it with has_key "
                 "or 'is null' first."
               : "");
  enlng_throw(msg);
}

/* A built-in such as sqrt was given something that is not a number. */
static inline double enlng_need_num(const char *fn, EnlngVal v) {
  if (!enlng_is_num(v)) {
    char msg[200];
    snprintf(msg, sizeof(msg), "'%s' needs a number, but got %s.", fn, enlng_kind(v));
    enlng_throw(msg);
  }
  return enlng_num_d(v);
}

/* A whole number result that does not fit in 64 bits is an error, never a
   silently wrapped value. */
static inline void enlng_int_overflow(const char *op, int64_t a, int64_t b) {
  char msg[300];
  snprintf(msg, sizeof(msg),
           "The result of %lld %s %lld is too big for a whole number (the "
           "largest is 9223372036854775807). Write one of the numbers as a "
           "decimal, such as %lld.0, if an approximate answer is enough.",
           (long long)a, op, (long long)b, (long long)a);
  enlng_throw(msg);
}

static inline EnlngVal enlng_tensor_bin_op(char op, EnlngVal a, EnlngVal b);
static inline EnlngVal enlng_tensor_neg_op(EnlngVal v);

static inline EnlngVal enlng_val_add(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_INT) {
    int64_t r;
    if (__builtin_add_overflow(a.as.i, b.as.i, &r))
      return enlng_big_op('+', a, b);
    return enlng_make_int(r);
  }
  if (enlng_is_whole(a) && enlng_is_whole(b))
    return enlng_big_op('+', a, b);
  if (enlng_is_num(a) && enlng_is_num(b))
    return enlng_make_float(enlng_num_d(a) + enlng_num_d(b));
  if ((a.type == ENLNG_VAL_TENSOR || b.type == ENLNG_VAL_TENSOR) &&
      a.type != ENLNG_VAL_STRING && b.type != ENLNG_VAL_STRING)
    return enlng_tensor_bin_op('+', a, b);
  if ((a.type == ENLNG_VAL_STRING || b.type == ENLNG_VAL_STRING)) {
    if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance) {
      EnlngVal tmp_res;
      if (enlng_oop_call_op(a, "__text__", 0, enlng_make_null(), &tmp_res))
        a = tmp_res;
    }
    if (b.type == ENLNG_VAL_MAP && b.as.m && b.as.m->is_instance) {
      EnlngVal tmp_res;
      if (enlng_oop_call_op(b, "__text__", 0, enlng_make_null(), &tmp_res))
        b = tmp_res;
    }
  }
  if ((a.type == ENLNG_VAL_STRING || b.type == ENLNG_VAL_STRING) &&
      a.type != ENLNG_VAL_LIST && a.type != ENLNG_VAL_MAP &&
      b.type != ENLNG_VAL_LIST && b.type != ENLNG_VAL_MAP) {
    char buf_a[128], buf_b[128];
    const char *sa, *sb;
    size_t la, lb;
    if (a.type == ENLNG_VAL_STRING && a.as.s) {
      sa = a.as.s;
      la = enlng_str_val_len(a);
    } else if (a.type == ENLNG_VAL_INT) {
      sa = enlng_i64_to_str(a.as.i, buf_a, &la);
    } else {
      sa = enlng_val_to_str_buf(a, buf_a, sizeof(buf_a));
      la = strlen(sa);
    }
    if (b.type == ENLNG_VAL_STRING && b.as.s) {
      sb = b.as.s;
      lb = enlng_str_val_len(b);
    } else if (b.type == ENLNG_VAL_INT) {
      sb = enlng_i64_to_str(b.as.i, buf_b, &lb);
    } else {
      sb = enlng_val_to_str_buf(b, buf_b, sizeof(buf_b));
      lb = strlen(sb);
    }
    EnlngVal res = enlng_alloc_string(la + lb); /* built in place: no copy in between */
    if (la > 0) memcpy(res.as.s, sa, la);
    if (lb > 0) memcpy(res.as.s + la, sb, lb);
    return res;
  }
  {
    EnlngVal op_res;
    if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance &&
        enlng_oop_call_op(a, "__add__", 1, b, &op_res))
      return op_res;
    if (b.type == ENLNG_VAL_MAP && b.as.m && b.as.m->is_instance &&
        enlng_oop_call_op(b, "__add__", 1, a, &op_res))
      return op_res;
  }
  enlng_bad_operands("plus", a, b);
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_to_text(EnlngVal v);

static inline EnlngVal enlng_str_concat_parts(int n, const EnlngVal *parts,
                                              unsigned int to_text_mask) {
  if (n <= 0)
    return enlng_make_string_len("", 0);
  const char *sptrs[16];
  size_t slens[16];
  char ibufs[16][32];
  EnlngVal held[16];
  const char **ptrs = sptrs;
  size_t *lens = slens;
  EnlngVal *owned = held;
  bool dyn = (n > 16);
  if (dyn) {
    ptrs = (const char **)malloc(sizeof(char *) * (size_t)n);
    lens = (size_t *)malloc(sizeof(size_t) * (size_t)n);
    owned = (EnlngVal *)malloc(sizeof(EnlngVal) * (size_t)n);
  }
  EnlngVal *rslots[32];
  for (int i = 0; i < n && i < 16; i++) {
    held[i] = parts[i];
    rslots[i] = &held[i];
  }
  EnlngRootFrame rf = { enlng_native_roots, rslots, n <= 16 ? n : 16 };
  if (!dyn)
    enlng_native_roots = &rf;
  size_t total = 0;
  bool all_ascii = true;
  for (int i = 0; i < n; i++) {
    EnlngVal v = dyn ? parts[i] : held[i];
    bool is_explicit_text = (i < 32) && ((to_text_mask & (1u << (unsigned)i)) != 0);
    if (!is_explicit_text && v.type == ENLNG_VAL_MAP && v.as.m &&
        v.as.m->is_instance) {
      EnlngVal tmp_res;
      if (enlng_oop_call_op(v, "__text__", 0, enlng_make_null(), &tmp_res))
        v = tmp_res;
    }
    if (!is_explicit_text &&
        (v.type == ENLNG_VAL_LIST || v.type == ENLNG_VAL_MAP)) {
      if (!dyn)
        enlng_native_roots = rf.prev;
      else {
        for (int j = 0; j < i; j++) {
          if (parts[j].type == ENLNG_VAL_INT)
            free((void *)ptrs[j]);
        }
        free(ptrs);
        free(lens);
        free(owned);
      }
      EnlngVal dummy_str = enlng_make_string_len("", 0);
      if (i == 0)
        enlng_bad_operands("plus", v, dummy_str);
      else
        enlng_bad_operands("plus", dummy_str, v);
      return enlng_make_null();
    }
    if (v.type == ENLNG_VAL_STRING && v.as.s) {
      EnlngStrHdr *h = enlng_str_hdr(v.as.s);
      size_t l = h ? (size_t)h->len : strlen(v.as.s);
      ptrs[i] = v.as.s;
      lens[i] = l;
      if (!h || !(h->flags & ENLNG_STR_ASCII))
        all_ascii = false;
    } else if (v.type == ENLNG_VAL_INT) {
      ptrs[i] = enlng_i64_to_str(v.as.i, dyn ? (char *)malloc(32) : ibufs[i], &lens[i]);
    } else if (v.type == ENLNG_VAL_BOOL) {
      ptrs[i] = v.as.b ? "true" : "false";
      lens[i] = v.as.b ? 4u : 5u;
    } else if (v.type == ENLNG_VAL_NULL) {
      if (is_explicit_text) {
        ptrs[i] = "null";
        lens[i] = 4u;
      } else {
        ptrs[i] = "";
        lens[i] = 0u;
      }
    } else {
      EnlngVal tv = enlng_builtin_to_text(v);
      owned[i] = tv;
      EnlngStrHdr *h = enlng_str_hdr(tv.as.s);
      ptrs[i] = tv.as.s ? tv.as.s : "";
      lens[i] = h ? (size_t)h->len : strlen(ptrs[i]);
      if (!h || !(h->flags & ENLNG_STR_ASCII))
        all_ascii = false;
    }
    total += lens[i];
  }
  EnlngVal res = enlng_alloc_string(total);
  char *w = res.as.s;
  for (int i = 0; i < n; i++) {
    if (lens[i] > 0) {
      memcpy(w, ptrs[i], lens[i]);
      w += lens[i];
    }
    if (dyn && parts[i].type == ENLNG_VAL_INT)
      free((void *)ptrs[i]);
  }
  if (all_ascii)
    (((EnlngStrHdr *)res.as.s) - 1)->flags = ENLNG_STR_ASCII;
  if (!dyn)
    enlng_native_roots = rf.prev;
  else {
    free(ptrs);
    free(lens);
    free(owned);
  }
  return res;
}

static inline EnlngVal enlng_val_add_self(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_STRING && a.as.s &&
      b.type == ENLNG_VAL_MAP && b.as.m && b.as.m->is_instance) {
    EnlngVal tmp_res;
    if (enlng_oop_call_op(b, "__text__", 0, enlng_make_null(), &tmp_res))
      b = tmp_res;
  }
  if (a.type == ENLNG_VAL_STRING && a.as.s &&
      b.type != ENLNG_VAL_LIST && b.type != ENLNG_VAL_MAP) {
    char buf_b[128];
    const char *sb;
    size_t la = enlng_str_val_len(a), lb;
    if (b.type == ENLNG_VAL_STRING && b.as.s) {
      sb = b.as.s;
      lb = enlng_str_val_len(b);
    } else if (b.type == ENLNG_VAL_INT) {
      sb = enlng_i64_to_str(b.as.i, buf_b, &lb);
    } else {
      sb = enlng_val_to_str_buf(b, buf_b, sizeof(buf_b));
      lb = strlen(sb);
    }
    EnlngStrHdr *h = enlng_str_hdr(a.as.s);
#if defined(__GNUC__) || defined(__clang__)
    bool is_shared = h ? (__atomic_load_n(&h->shared, __ATOMIC_RELAXED) != 0) : false;
#else
    bool is_shared = h ? (h->shared != 0) : false;
#endif
    if (h && !is_shared && a.as.s != sb) {
      if (la + lb <= (size_t)h->cap) {
        if (lb > 0) memcpy(a.as.s + la, sb, lb);
        h->len = (uint32_t)(la + lb);
        a.as.s[la + lb] = '\0';
        return a;
      }
      size_t ncap = h->cap ? (size_t)h->cap * 2 : 64;
      if (ncap < la + lb) ncap = la + lb;
      if (ncap < 64) ncap = 64;
      EnlngVal res = enlng_alloc_string_cap(la + lb, ncap);
      if (la > 0) memcpy(res.as.s, a.as.s, la);
      if (lb > 0) memcpy(res.as.s + la, sb, lb);
      return res;
    }
    size_t ncap = (la + lb >= 64) ? (la + lb) * 2 : (la + lb);
    EnlngVal res = enlng_alloc_string_cap(la + lb, ncap);
    if (la > 0) memcpy(res.as.s, a.as.s, la);
    if (lb > 0) memcpy(res.as.s + la, sb, lb);
    return res;
  }
  return enlng_val_add(a, b);
}

static inline EnlngVal enlng_val_sub(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_INT) {
    int64_t r;
    if (__builtin_sub_overflow(a.as.i, b.as.i, &r))
      return enlng_big_op('-', a, b);
    return enlng_make_int(r);
  }
  if (enlng_is_whole(a) && enlng_is_whole(b))
    return enlng_big_op('-', a, b);
  if (a.type == ENLNG_VAL_TENSOR || b.type == ENLNG_VAL_TENSOR)
    return enlng_tensor_bin_op('-', a, b);
  if (!enlng_is_num(a) || !enlng_is_num(b)) {
    EnlngVal op_res;
    if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance &&
        enlng_oop_call_op(a, "__sub__", 1, b, &op_res))
      return op_res;
    enlng_bad_operands("minus", a, b);
    return enlng_make_null();
  }
  return enlng_make_float(enlng_num_d(a) - enlng_num_d(b));
}

static inline EnlngVal enlng_val_neg(EnlngVal v) {
  if (v.type == ENLNG_VAL_TENSOR)
    return enlng_tensor_neg_op(v);
  if (v.type == ENLNG_VAL_MAP && v.as.m && v.as.m->is_instance) {
    EnlngVal op_res;
    if (enlng_oop_call_op(v, "__neg__", 0, enlng_make_null(), &op_res))
      return op_res;
  }
  return enlng_val_sub(enlng_make_int(0), v);
}

static inline EnlngVal enlng_val_mul(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_INT) {
    int64_t r;
    if (__builtin_mul_overflow(a.as.i, b.as.i, &r))
      return enlng_big_op('*', a, b);
    return enlng_make_int(r);
  }
  if (enlng_is_whole(a) && enlng_is_whole(b))
    return enlng_big_op('*', a, b);
  if (a.type == ENLNG_VAL_TENSOR || b.type == ENLNG_VAL_TENSOR)
    return enlng_tensor_bin_op('*', a, b);
  /* text times a whole number repeats the text */
  if ((a.type == ENLNG_VAL_STRING && b.type == ENLNG_VAL_INT) ||
      (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_STRING)) {
    const char *str = (a.type == ENLNG_VAL_STRING) ? (a.as.s ? a.as.s : "") : (b.as.s ? b.as.s : "");
    int64_t count = (a.type == ENLNG_VAL_STRING) ? enlng_val_to_int(b) : enlng_val_to_int(a);
    if (count <= 0)
      return enlng_make_string("");
    size_t slen = strlen(str);
    size_t total_len = slen * (size_t)count;
    char *buf = (char *)malloc(total_len + 1);
    if (!buf) return enlng_make_string("");
    for (int64_t i = 0; i < count; i++) {
      memcpy(buf + (i * slen), str, slen);
    }
    buf[total_len] = '\0';
    EnlngVal res = enlng_make_string(buf);
    free(buf);
    return res;
  }
  if (!enlng_is_num(a) || !enlng_is_num(b)) {
    EnlngVal op_res;
    if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance &&
        enlng_oop_call_op(a, "__mul__", 1, b, &op_res))
      return op_res;
    if (b.type == ENLNG_VAL_MAP && b.as.m && b.as.m->is_instance &&
        enlng_oop_call_op(b, "__mul__", 1, a, &op_res))
      return op_res;
    enlng_bad_operands("times", a, b);
    return enlng_make_null();
  }
  return enlng_make_float(enlng_num_d(a) * enlng_num_d(b));
}

static inline void enlng_zero_divisor(EnlngVal a, EnlngVal b, const char *op) {
  if (enlng_is_num(b) && enlng_num_d(b) == 0.0) {
    char buf[64], msg[200];
    snprintf(msg, sizeof(msg), "Cannot divide by zero: %s %s 0.",
             enlng_val_to_str_buf(a, buf, sizeof(buf)), op);
    enlng_throw(msg);
  }
}

static inline EnlngVal enlng_val_div(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_TENSOR || b.type == ENLNG_VAL_TENSOR)
    return enlng_tensor_bin_op('/', a, b);
  if (!enlng_is_num(a) || !enlng_is_num(b)) {
    EnlngVal op_res;
    if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance &&
        enlng_oop_call_op(a, "__div__", 1, b, &op_res))
      return op_res;
    enlng_bad_operands("divided by", a, b);
    return enlng_make_null();
  }
  enlng_zero_divisor(a, b, "divided by");
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_INT &&
      !(b.as.i == -1 && a.as.i == INT64_MIN))
    return enlng_make_int(a.as.i / b.as.i);
  if (enlng_is_whole(a) && enlng_is_whole(b))
    return enlng_big_op('/', a, b);
  return enlng_make_float(enlng_num_d(a) / enlng_num_d(b));
}

static inline EnlngVal enlng_val_mod(EnlngVal a, EnlngVal b) {
  if (!enlng_is_num(a) || !enlng_is_num(b)) {
    EnlngVal op_res;
    if (a.type == ENLNG_VAL_MAP && a.as.m && a.as.m->is_instance &&
        enlng_oop_call_op(a, "__mod__", 1, b, &op_res))
      return op_res;
    enlng_bad_operands("mod", a, b);
    return enlng_make_null();
  }
  enlng_zero_divisor(a, b, "mod");
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_INT)
    return enlng_make_int(b.as.i == -1 ? 0 : a.as.i % b.as.i);
  if (enlng_is_whole(a) && enlng_is_whole(b))
    return enlng_big_op('%', a, b);
  return enlng_make_float(fmod(enlng_num_d(a), enlng_num_d(b)));
}

/* --- Stream Printing --- */
static inline void enlng_print_val(EnlngVal v) {
  switch (v.type) {
  case ENLNG_VAL_INT:
    printf("%lld", (long long)v.as.i);
    break;
  case ENLNG_VAL_BIG:
    printf("%s", v.as.s);
    break;
  case ENLNG_VAL_FLOAT:
    printf("%.6g", v.as.f);
    break;
  case ENLNG_VAL_STRING:
    printf("%s", v.as.s ? v.as.s : "");
    break;
  case ENLNG_VAL_BOOL:
    printf("%s", v.as.b ? "true" : "false");
    break;
  case ENLNG_VAL_LIST:
    printf("[");
    if (v.as.l) {
      for (int i = 0; i < v.as.l->count; i++) {
        enlng_print_val(v.as.l->items[i]);
        if (i < v.as.l->count - 1)
          printf(", ");
      }
    }
    printf("]");
    break;
  case ENLNG_VAL_MAP: {
    if (v.as.m && v.as.m->is_instance) {
      EnlngVal op_res;
      if (enlng_oop_call_op(v, "__text__", 0, enlng_make_null(), &op_res)) {
        enlng_print_val(op_res);
        break;
      }
    }
    printf("{");
    if (v.as.m) {
      int shown = 0;
      for (int i = 0; i < v.as.m->capacity; i++) {
        EnlngMapEntry *e = &v.as.m->entries[i];
        if (e->state == ENLNG_MAP_OCCUPIED) {
          if (shown > 0)
            printf(", ");
          printf("\"%s\": ", enlng_entry_key(e));
          enlng_print_val(e->val);
          shown++;
        }
      }
    }
    printf("}");
    break;
  }
  case ENLNG_VAL_NULL:
    printf("null");
    break;
  case ENLNG_VAL_FUNC:
    printf("<function %s>", v.as.fn->shown);
    break;
  case ENLNG_VAL_BYTES:
    printf("<bytes len=%lu>",
           (unsigned long)(v.as.bytes ? v.as.bytes->len : 0));
    break;
  case ENLNG_VAL_GEN:
    printf("<generator>");
    break;
  case ENLNG_VAL_TENSOR: {
    EnlngTensor *t = v.as.t;
    if (!t) { printf("null"); break; }
    printf("tensor(%s, shape=[", t->dtype == ENLNG_TENSOR_F32 ? "f32" : "f64");
    for (int d = 0; d < t->ndim; d++)
      printf("%d%s", t->shape[d], d < t->ndim - 1 ? ", " : "");
    printf("])");
    break;
  }
  case ENLNG_VAL_CELL:
    if (v.as.cell)
      enlng_print_val(v.as.cell->value);
    else
      printf("null");
    break;
  }
}

/* Calling a value that holds a function: the errors both modes give. */
static inline void enlng_not_a_function(const char *name, EnlngVal v) {
  char msg[300];
  snprintf(msg, sizeof(msg), "'%s' is %s, not a function, so it cannot be called.",
           name, enlng_kind(v));
  enlng_throw(msg);
}

static inline void enlng_wrong_arity(const char *name, int need, int got) {
  char msg[300];
  snprintf(msg, sizeof(msg), "'%s' needs %d input%s but was given %d.", name, need,
           need == 1 ? "" : "s", got);
  enlng_throw(msg);
}

/* A call gave too few or too many inputs to a function with defaults. */
static inline void enlng_wrong_arity_range(const char *name, int lo, int hi, int got) {
  if (lo == hi) {
    enlng_wrong_arity(name, lo, got);
    return;
  }
  char msg[300];
  snprintf(msg, sizeof(msg), "'%s' needs %d to %d inputs but was given %d.", name, lo, hi, got);
  enlng_throw(msg);
}

/* --- Input --- */
static inline EnlngVal enlng_ask(const char *prompt) {
  if (prompt && prompt[0] != '\0') {
    printf("%s", prompt);
    fflush(stdout);
  }
  char buffer[1024];
  enlng_wait_begin();
  char *got = fgets(buffer, sizeof(buffer), stdin);
  enlng_wait_end();
  if (!got) {
    return enlng_make_string("");
  }
  size_t len = strlen(buffer);
  if (len > 0 && (buffer[len - 1] == '\n' || buffer[len - 1] == '\r')) {
    buffer[len - 1] = '\0';
    if (len > 1 && buffer[len - 2] == '\r')
      buffer[len - 2] = '\0';
  }
  return enlng_make_string(buffer);
}

/* ===================================================================== */
/*   NATIVE BUILT-IN STANDARD LIBRARY FUNCTIONS                          */
/* ===================================================================== */

/* --- Math Built-ins --- */
static inline EnlngVal enlng_builtin_sqrt(EnlngVal v) {
  double d = enlng_need_num("sqrt", v);
  return enlng_make_float(sqrt(d));
}

static inline EnlngVal enlng_builtin_pow(EnlngVal base, EnlngVal exp) {
  double b = enlng_need_num("pow", base);
  double e = enlng_need_num("pow", exp);
  return enlng_make_float(pow(b, e));
}

static inline EnlngVal enlng_builtin_abs(EnlngVal v) {
  if (v.type == ENLNG_VAL_INT && v.as.i != INT64_MIN)
    return enlng_make_int(v.as.i < 0 ? -v.as.i : v.as.i);
  if (enlng_is_whole(v))
    return enlng_vals_lt(v, enlng_make_int(0)) ? enlng_val_sub(enlng_make_int(0), v) : v;
  return enlng_make_float(fabs(enlng_need_num("abs", v)));
}

static inline EnlngVal enlng_builtin_floor(EnlngVal v) {
  if (v.type == ENLNG_VAL_BIG)
    return v;
  double d = enlng_need_num("floor", v);
  return enlng_make_int((int64_t)floor(d));
}

static inline EnlngVal enlng_builtin_ceil(EnlngVal v) {
  if (v.type == ENLNG_VAL_BIG)
    return v;
  double d = enlng_need_num("ceil", v);
  return enlng_make_int((int64_t)ceil(d));
}

static inline EnlngVal enlng_builtin_round(EnlngVal v) {
  if (v.type == ENLNG_VAL_BIG)
    return v;
  double d = enlng_need_num("round", v);
  return enlng_make_int((int64_t)round(d));
}

static inline EnlngVal enlng_builtin_min(EnlngVal a, EnlngVal b) {
  return enlng_vals_lt(a, b) ? a : b;
}

static inline EnlngVal enlng_builtin_max(EnlngVal a, EnlngVal b) {
  return enlng_vals_gt(a, b) ? a : b;
}

static inline void enlng_seed_once(void);
static inline EnlngVal enlng_builtin_random_number(EnlngVal low,
                                                   EnlngVal high) {
  enlng_seed_once();
  int64_t l = enlng_val_to_int(low);
  int64_t h = enlng_val_to_int(high);
  if (h < l) {
    int64_t t = l;
    l = h;
    h = t;
  }
  int64_t diff = h - l + 1;
  if (diff <= 0)
    return enlng_make_int(l);
  return enlng_make_int(l + (rand() % diff));
}

/* --- File I/O Built-ins --- */
static inline EnlngVal enlng_builtin_read_file(EnlngVal path) {
  if (path.type != ENLNG_VAL_STRING || !path.as.s)
    return enlng_make_string("");
  FILE *f = fopen(path.as.s, "rb");
  if (!f)
    return enlng_make_string("");
  fseek(f, 0, SEEK_END);
  long len = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *buf = (char *)malloc(len + 1);
  if (buf) {
    fread(buf, 1, len, f);
    buf[len] = '\0';
  }
  fclose(f);
  EnlngVal res = enlng_make_string(buf ? buf : "");
  if (buf)
    free(buf);
  return res;
}

static inline EnlngVal enlng_builtin_write_file(EnlngVal path,
                                                EnlngVal content) {
  if (path.type != ENLNG_VAL_STRING || !path.as.s)
    return enlng_make_bool(false);
  FILE *f = fopen(path.as.s, "wb");
  if (!f)
    return enlng_make_bool(false);
  const char *data =
      (content.type == ENLNG_VAL_STRING && content.as.s) ? content.as.s : "";
  fwrite(data, 1, strlen(data), f);
  fclose(f);
  return enlng_make_bool(true);
}

static inline EnlngVal enlng_builtin_append_file(EnlngVal path,
                                                 EnlngVal content) {
  if (path.type != ENLNG_VAL_STRING || !path.as.s)
    return enlng_make_bool(false);
  FILE *f = fopen(path.as.s, "ab");
  if (!f)
    return enlng_make_bool(false);
  const char *data =
      (content.type == ENLNG_VAL_STRING && content.as.s) ? content.as.s : "";
  fwrite(data, 1, strlen(data), f);
  fclose(f);
  return enlng_make_bool(true);
}

static inline EnlngVal enlng_builtin_file_exists(EnlngVal path) {
  if (path.type != ENLNG_VAL_STRING || !path.as.s)
    return enlng_make_bool(false);
  FILE *f = fopen(path.as.s, "r");
  if (f) {
    fclose(f);
    return enlng_make_bool(true);
  }
  return enlng_make_bool(false);
}

/* --- System & OS Built-ins --- */
static inline EnlngVal enlng_builtin_time_now(void) {
  return enlng_make_int((int64_t)time(NULL));
}

static inline EnlngVal enlng_builtin_sleep(EnlngVal sec) {
  int64_t ms = (int64_t)(enlng_val_to_int(sec) * 1000);
  enlng_wait_begin();
#ifdef _WIN32
  Sleep((DWORD)ms);
#else
  usleep((unsigned int)(ms * 1000));
#endif
  enlng_wait_end();
  return enlng_make_null();
}

/* --- Container Operations Built-ins --- */
static inline EnlngVal enlng_builtin_append(EnlngVal list, EnlngVal item) {
  if (list.type == ENLNG_VAL_LIST && list.as.l) {
    ENLNG_NOT_FROZEN(list);
    enlng_list_push(list.as.l, item);
  }
  return list;
}

static inline EnlngVal enlng_builtin_pop(EnlngVal list) {
  if (list.type == ENLNG_VAL_LIST && list.as.l && list.as.l->count > 0) {
    ENLNG_NOT_FROZEN(list);
    EnlngVal last = list.as.l->items[list.as.l->count - 1];
    list.as.l->count--;
    return last;
  }
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_keys(EnlngVal map) {
  return enlng_map_keys(map);
}

static inline EnlngVal enlng_builtin_values(EnlngVal map) {
  return enlng_map_values(map);
}

static inline EnlngVal enlng_builtin_has_key(EnlngVal map, EnlngVal key) {
  const char *k = (key.type == ENLNG_VAL_STRING && key.as.s) ? key.as.s : "";
  return enlng_make_bool(enlng_map_has(map, k));
}

/* --- to_text / to_number --- */
typedef struct {
  char *s;
  size_t n, cap;
} EnlngBuf;

static inline void enlng_buf_add(EnlngBuf *b, const char *t) {
  size_t k = strlen(t);
  if (b->n + k + 1 > b->cap) {
    b->cap = (b->n + k + 1) * 2;
    b->s = (char *)realloc(b->s, b->cap);
  }
  memcpy(b->s + b->n, t, k + 1);
  b->n += k;
}

/* The text `show` would print for v. */
static inline void enlng_buf_val(EnlngBuf *b, EnlngVal v) {
  char tmp[64];
  switch (v.type) {
  case ENLNG_VAL_INT:
    snprintf(tmp, sizeof(tmp), "%lld", (long long)v.as.i);
    enlng_buf_add(b, tmp);
    break;
  case ENLNG_VAL_FLOAT:
    snprintf(tmp, sizeof(tmp), "%.6g", v.as.f);
    enlng_buf_add(b, tmp);
    break;
  case ENLNG_VAL_STRING:
  case ENLNG_VAL_BIG:
    enlng_buf_add(b, v.as.s ? v.as.s : "");
    break;
  case ENLNG_VAL_BOOL:
    enlng_buf_add(b, v.as.b ? "true" : "false");
    break;
  case ENLNG_VAL_LIST:
    enlng_buf_add(b, "[");
    for (int i = 0; v.as.l && i < v.as.l->count; i++) {
      if (i > 0)
        enlng_buf_add(b, ", ");
      enlng_buf_val(b, v.as.l->items[i]);
    }
    enlng_buf_add(b, "]");
    break;
  case ENLNG_VAL_MAP: {
    if (v.as.m && v.as.m->is_instance) {
      EnlngVal op_res;
      if (enlng_oop_call_op(v, "__text__", 0, enlng_make_null(), &op_res)) {
        enlng_buf_val(b, op_res);
        break;
      }
    }
    enlng_buf_add(b, "{");
    int shown = 0;
    for (int i = 0; v.as.m && i < v.as.m->capacity; i++) {
      EnlngMapEntry *e = &v.as.m->entries[i];
      if (e->state == ENLNG_MAP_OCCUPIED) {
        if (shown++ > 0)
          enlng_buf_add(b, ", ");
        enlng_buf_add(b, "\"");
        enlng_buf_add(b, enlng_entry_key(e));
        enlng_buf_add(b, "\": ");
        enlng_buf_val(b, e->val);
      }
    }
    enlng_buf_add(b, "}");
    break;
  }
  case ENLNG_VAL_FUNC:
    snprintf(tmp, sizeof(tmp), "<function %.40s>", v.as.fn->shown);
    enlng_buf_add(b, tmp);
    break;
  case ENLNG_VAL_BYTES:
    snprintf(tmp, sizeof(tmp), "<bytes len=%lu>",
             (unsigned long)(v.as.bytes ? v.as.bytes->len : 0));
    enlng_buf_add(b, tmp);
    break;
  case ENLNG_VAL_GEN:
    enlng_buf_add(b, "<generator>");
    break;
  case ENLNG_VAL_TENSOR: {
    EnlngTensor *t = v.as.t;
    if (!t) { enlng_buf_add(b, "null"); break; }
    snprintf(tmp, sizeof(tmp), "tensor(%s, shape=[",
             t->dtype == ENLNG_TENSOR_F32 ? "f32" : "f64");
    enlng_buf_add(b, tmp);
    for (int d = 0; d < t->ndim; d++) {
      snprintf(tmp, sizeof(tmp), "%d%s", t->shape[d], d < t->ndim - 1 ? ", " : "");
      enlng_buf_add(b, tmp);
    }
    enlng_buf_add(b, "])");
    break;
  }
  case ENLNG_VAL_CELL:
    if (v.as.cell)
      enlng_buf_val(b, v.as.cell->value);
    else
      enlng_buf_add(b, "null");
    break;
  default:
    enlng_buf_add(b, "null");
  }
}

static inline EnlngVal enlng_builtin_to_text(EnlngVal v) {
  if (v.type == ENLNG_VAL_STRING)
    return v;
  if (v.type == ENLNG_VAL_INT) {
    char ibuf[32];
    size_t ilen = 0;
    const char *p = enlng_i64_to_str(v.as.i, ibuf, &ilen);
    EnlngVal r = enlng_alloc_string(ilen);
    memcpy(r.as.s, p, ilen);
    (((EnlngStrHdr *)r.as.s) - 1)->flags = ENLNG_STR_ASCII;
    return r;
  }
  if (v.type == ENLNG_VAL_BOOL)
    return enlng_make_string_len(v.as.b ? "true" : "false", v.as.b ? 4u : 5u);
  if (v.type == ENLNG_VAL_NULL)
    return enlng_make_string_len("null", 4u);
  if (v.type == ENLNG_VAL_MAP && v.as.m && v.as.m->is_instance) {
    EnlngVal op_res;
    if (enlng_oop_call_op(v, "__text__", 0, enlng_make_null(), &op_res)) {
      if (op_res.type == ENLNG_VAL_STRING)
        return op_res;
      v = op_res;
    }
  }
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");
  enlng_buf_val(&b, v);
  EnlngVal r = enlng_make_string(b.s);
  free(b.s);
  return r;
}

/* "42" -> 42, " 3.5 " -> 3.5; text that is not a number is an error. */
static inline EnlngVal enlng_builtin_to_number(EnlngVal v) {
  if (enlng_is_num(v))
    return v;
  if (v.type == ENLNG_VAL_STRING && v.as.s) {
    const char *p = v.as.s;
    while (*p == ' ' || *p == '\t')
      p++;
    char *end = NULL;
    const char *dg = (*p == '-' || *p == '+') ? p + 1 : p;
    size_t nd = strspn(dg, "0123456789");
    if (nd > 18 && strspn(dg + nd, " \t\r\n") == strlen(dg + nd)) {
      char *digits = (char *)malloc((size_t)(dg - p) + nd + 1);
      memcpy(digits, p, (size_t)(dg - p) + nd);
      digits[(dg - p) + nd] = '\0';
      EnlngBigN n = enlng_bn_from_digits(digits);
      free(digits);
      return enlng_bn_val(&n);
    }
    if (*p) {
      long long iv = strtoll(p, &end, 10);
      const char *q = end;
      while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')
        q++;
      if (end != p && *q == '\0')
        return enlng_make_int((int64_t)iv);
      double dv = strtod(p, &end);
      q = end;
      while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n')
        q++;
      if (end != p && *q == '\0')
        return enlng_make_float(dv);
    }
    char msg[200];
    snprintf(msg, sizeof(msg), "'%.80s' is not a number.", v.as.s);
    enlng_throw(msg);
    return enlng_make_null();
  }
  char msg[200];
  snprintf(msg, sizeof(msg), "'to_number' needs text or a number, but got %s.",
           enlng_kind(v));
  enlng_throw(msg);
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_len(EnlngVal v) {
  return enlng_make_int(enlng_count_of(v));
}

/* items[a:b] and slc(items, a, b): the part from position a up to, not including, b. A null bound
 * means the start or the end; a negative one counts from the end. Bounds
 * outside the value are clamped, so a slice never fails. */
static inline int64_t enlng_slice_bound(EnlngVal b, int64_t len, int64_t dflt) {
  if (b.type == ENLNG_VAL_NULL)
    return dflt;
  int64_t i = enlng_val_to_int(b);
  if (i < 0)
    i += len;
  if (i < 0)
    i = 0;
  if (i > len)
    i = len;
  return i;
}

static inline EnlngVal enlng_builtin_slc(EnlngVal v, EnlngVal from, EnlngVal to) {
  int64_t len = enlng_count_of(v);
  int64_t a = enlng_slice_bound(from, len, 0);
  int64_t b = enlng_slice_bound(to, len, len);
  if (b < a)
    b = a;
  if (v.type == ENLNG_VAL_LIST && v.as.l) {
    EnlngList *res = enlng_list_create();
    for (int64_t i = a; i < b; i++)
      enlng_list_push(res, v.as.l->items[i]);
    return enlng_make_list(res);
  }
  if (v.type == ENLNG_VAL_STRING && v.as.s) {
    size_t ba = enlng_u8_off(v.as.s, a);
    size_t bb = ba + enlng_u8_off(v.as.s + ba, b - a);
    char *buf = (char *)malloc(bb - ba + 1);
    memcpy(buf, v.as.s + ba, bb - ba);
    buf[bb - ba] = '\0';
    EnlngVal res = enlng_make_string(buf);
    free(buf);
    return res;
  }
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes) {
    size_t n = (size_t)(b - a);
    EnlngBytes *res = enlng_bytes_create(n);
    if (n > 0 && v.as.bytes->data)
      memcpy(res->data, v.as.bytes->data + a, n);
    return enlng_make_bytes(res);
  }
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_split(EnlngVal str, EnlngVal sep) {
  EnlngList *res = enlng_list_create();
  if (str.type != ENLNG_VAL_STRING || !str.as.s)
    return enlng_make_list(res);
  const char *s = str.as.s;
  const char *d = (sep.type == ENLNG_VAL_STRING && sep.as.s) ? sep.as.s : " ";
  size_t dlen = strlen(d);
  if (dlen == 0) {
    /* Split into individual characters */
    while (*s) {
      char ch[8];
      int k = enlng_u8_step(s);
      memcpy(ch, s, (size_t)k);
      ch[k] = '\0';
      enlng_list_push(res, enlng_make_string(ch));
      s += k;
    }
    return enlng_make_list(res);
  }
  /* Split on the exact delimiter text. Empty pieces are kept, so
   * "a,,b" gives three items and "-a-" gives ["", "a", ""]. */
  if (s[0] == '\0')
    return enlng_make_list(res);
  const char *start = s;
  const char *hit;
  while ((hit = strstr(start, d)) != NULL) {
    size_t n = (size_t)(hit - start);
    char *piece = (char *)malloc(n + 1);
    memcpy(piece, start, n);
    piece[n] = '\0';
    enlng_list_push(res, enlng_make_string(piece));
    free(piece);
    start = hit + dlen;
  }
  enlng_list_push(res, enlng_make_string(start));
  return enlng_make_list(res);
}

static inline EnlngVal enlng_builtin_join(EnlngVal list, EnlngVal sep) {
  if (list.type != ENLNG_VAL_LIST || !list.as.l)
    return enlng_make_string("");
  const char *d = (sep.type == ENLNG_VAL_STRING && sep.as.s) ? sep.as.s : "";
  size_t dlen = strlen(d);
  size_t total_len = 0;
  for (int i = 0; i < list.as.l->count; i++) {
    EnlngVal item = list.as.l->items[i];
    if (item.type == ENLNG_VAL_STRING && item.as.s)
      total_len += strlen(item.as.s);
    if (i < list.as.l->count - 1)
      total_len += dlen;
  }
  char *buf = (char *)malloc(total_len + 1);
  buf[0] = '\0';
  for (int i = 0; i < list.as.l->count; i++) {
    EnlngVal item = list.as.l->items[i];
    if (item.type == ENLNG_VAL_STRING && item.as.s)
      strcat(buf, item.as.s);
    if (i < list.as.l->count - 1)
      strcat(buf, d);
  }
  EnlngVal res = enlng_make_string(buf);
  free(buf);
  return res;
}

static inline EnlngVal enlng_builtin_contains(EnlngVal coll, EnlngVal item) {
  if (coll.type == ENLNG_VAL_STRING && coll.as.s &&
      item.type == ENLNG_VAL_STRING && item.as.s) {
    return enlng_make_bool(strstr(coll.as.s, item.as.s) != NULL);
  }
  if (coll.type == ENLNG_VAL_LIST && coll.as.l) {
    for (int i = 0; i < coll.as.l->count; i++) {
      if (enlng_vals_equal(coll.as.l->items[i], item))
        return enlng_make_bool(true);
    }
    return enlng_make_bool(false);
  }
  if (coll.type == ENLNG_VAL_MAP && coll.as.m &&
      item.type == ENLNG_VAL_STRING && item.as.s) {
    return enlng_make_bool(enlng_map_has(coll, item.as.s));
  }
  return enlng_make_bool(false);
}

static inline int64_t enlng_count_in(EnlngVal target, EnlngVal container) {
  if (container.type == ENLNG_VAL_STRING && container.as.s) {
    if (target.type != ENLNG_VAL_STRING || !target.as.s) return 0;
    const char *s = container.as.s;
    const char *sub = target.as.s;
    size_t sub_len = strlen(sub);
    if (sub_len == 0) return 0;
    int64_t count = 0;
    const char *p = s;
    while ((p = strstr(p, sub)) != NULL) {
      count++;
      p += sub_len;
    }
    return count;
  }
  if (container.type == ENLNG_VAL_LIST && container.as.l) {
    int64_t count = 0;
    for (int i = 0; i < container.as.l->count; i++) {
      if (enlng_vals_equal(container.as.l->items[i], target)) {
        count++;
      }
    }
    return count;
  }
  return 0;
}

static inline EnlngVal enlng_phrase_replace(EnlngVal target, EnlngVal repl, EnlngVal container) {
  if (container.type != ENLNG_VAL_STRING || !container.as.s) return container;
  if (target.type != ENLNG_VAL_STRING || !target.as.s) return container;
  const char *s = container.as.s;
  const char *t = target.as.s;
  const char *r = (repl.type == ENLNG_VAL_STRING && repl.as.s) ? repl.as.s : "";
  size_t tlen = strlen(t);
  if (tlen == 0) return container;
  size_t rlen = strlen(r);

  int count = 0;
  const char *p = s;
  while ((p = strstr(p, t)) != NULL) { count++; p += tlen; }
  if (count == 0) return container;

  size_t new_len = strlen(s) + count * (rlen > tlen ? (rlen - tlen) : 0) + 1;
  char *buf = (char *)malloc(new_len + 64);
  buf[0] = '\0';
  p = s;
  const char *next;
  while ((next = strstr(p, t)) != NULL) {
    size_t chunk = (size_t)(next - p);
    strncat(buf, p, chunk);
    strcat(buf, r);
    p = next + tlen;
  }
  strcat(buf, p);
  EnlngVal res = enlng_make_string(buf);
  free(buf);
  return res;
}

static inline EnlngVal enlng_builtin_find(EnlngVal target, EnlngVal container) {
  if (container.type == ENLNG_VAL_STRING && container.as.s) {
    if (target.type != ENLNG_VAL_STRING || !target.as.s) return enlng_make_int(-1);
    const char *p = strstr(container.as.s, target.as.s);
    if (!p) return enlng_make_int(-1);
    int64_t chars = 0;
    for (const char *q = container.as.s; q < p; q += enlng_u8_step(q))
      chars++;
    return enlng_make_int(chars);
  }
  if (container.type == ENLNG_VAL_LIST && container.as.l) {
    for (int i = 0; i < container.as.l->count; i++) {
      if (enlng_vals_equal(container.as.l->items[i], target))
        return enlng_make_int(i);
    }
    return enlng_make_int(-1);
  }
  return enlng_make_int(-1);
}

static inline EnlngVal enlng_builtin_trim(EnlngVal v) {
  if (v.type != ENLNG_VAL_STRING || !v.as.s) return v;
  const char *s = v.as.s;
  while (*s && (*s == ' ' || *s == '\t' || *s == '\n' || *s == '\r')) s++;
  if (*s == '\0') return enlng_make_string("");
  const char *e = s + strlen(s) - 1;
  while (e > s && (*e == ' ' || *e == '\t' || *e == '\n' || *e == '\r')) e--;
  size_t len = (size_t)(e - s + 1);
  char *buf = (char *)malloc(len + 1);
  strncpy(buf, s, len);
  buf[len] = '\0';
  EnlngVal res = enlng_make_string(buf);
  free(buf);
  return res;
}

static inline EnlngVal enlng_builtin_to_upper(EnlngVal v) {
  if (v.type != ENLNG_VAL_STRING || !v.as.s) return v;
  char *buf = (char *)malloc(strlen(v.as.s) + 1);
  for (size_t i = 0; v.as.s[i]; i++) buf[i] = (char)toupper((unsigned char)v.as.s[i]);
  buf[strlen(v.as.s)] = '\0';
  EnlngVal res = enlng_make_string(buf);
  free(buf);
  return res;
}

static inline EnlngVal enlng_builtin_to_lower(EnlngVal v) {
  if (v.type != ENLNG_VAL_STRING || !v.as.s) return v;
  char *buf = (char *)malloc(strlen(v.as.s) + 1);
  for (size_t i = 0; v.as.s[i]; i++) buf[i] = (char)tolower((unsigned char)v.as.s[i]);
  buf[strlen(v.as.s)] = '\0';
  EnlngVal res = enlng_make_string(buf);
  free(buf);
  return res;
}

static inline EnlngVal enlng_builtin_sum(EnlngVal list) {
  if (list.type != ENLNG_VAL_LIST || !list.as.l) return enlng_make_int(0);
  EnlngVal total = enlng_make_int(0);
  for (int i = 0; i < list.as.l->count; i++) {
    EnlngVal v = list.as.l->items[i];
    if (enlng_is_num(v))
      total = enlng_val_add(total, v);
  }
  return total;
}

static inline EnlngVal enlng_builtin_avg(EnlngVal list) {
  if (list.type != ENLNG_VAL_LIST || !list.as.l || list.as.l->count == 0) return enlng_make_float(0.0);
  double total = 0;
  for (int i = 0; i < list.as.l->count; i++) {
    EnlngVal v = list.as.l->items[i];
    if (v.type == ENLNG_VAL_FLOAT) total += v.as.f;
    else if (v.type == ENLNG_VAL_INT) total += (double)v.as.i;
  }
  return enlng_make_float(total / list.as.l->count);
}

static inline EnlngVal enlng_builtin_list_max(EnlngVal list) {
  if (list.type != ENLNG_VAL_LIST || !list.as.l || list.as.l->count == 0) return enlng_make_null();
  EnlngVal m = list.as.l->items[0];
  for (int i = 1; i < list.as.l->count; i++) {
    if (enlng_vals_gt(list.as.l->items[i], m)) m = list.as.l->items[i];
  }
  return m;
}

static inline EnlngVal enlng_builtin_list_min(EnlngVal list) {
  if (list.type != ENLNG_VAL_LIST || !list.as.l || list.as.l->count == 0) return enlng_make_null();
  EnlngVal m = list.as.l->items[0];
  for (int i = 1; i < list.as.l->count; i++) {
    if (enlng_vals_lt(list.as.l->items[i], m)) m = list.as.l->items[i];
  }
  return m;
}

/* Native String Mutation Primitives: insert, remove, replace, set */
static inline int64_t enlng_parse_position(EnlngVal pos, int64_t slen, bool is_add) {
  if (pos.type == ENLNG_VAL_STRING && pos.as.s) {
    const char *p = pos.as.s;
    if (strcmp(p, "at_first") == 0)
      return 0;
    if (strcmp(p, "at_last") == 0)
      return is_add ? slen : (slen > 0 ? slen - 1 : 0);
    int64_t val = (int64_t)atoll(p);
    if (val < 0) {
      if (is_add)
        return 0; /* Add rule: "-1" prepends to beginning */
      val = slen + val;
      if (val < 0)
        val = 0;
      return val;
    }
    if (is_add && val >= slen) {
      return slen; /* Add rule: overflow appends to end */
    }
    if (!is_add && val >= slen) {
      return slen > 0 ? slen - 1 : 0;
    }
    return val;
  }
  if (pos.type == ENLNG_VAL_INT) {
    int64_t val = pos.as.i;
    if (val < 0) {
      if (is_add)
        return 0; /* Add rule: -1 prepends to beginning */
      val = slen + val;
      if (val < 0)
        val = 0;
      return val;
    }
    if (is_add && val >= slen) {
      return slen; /* Add rule: overflow appends to end */
    }
    if (!is_add && val >= slen) {
      return slen > 0 ? slen - 1 : 0;
    }
    return val;
  }
  return 0;
}

static inline EnlngVal enlng_builtin_string_add(EnlngVal arg1, EnlngVal arg2, EnlngVal pos) {
  EnlngVal item = arg1;
  EnlngVal target = arg2;

  if (arg1.type == ENLNG_VAL_STRING && arg2.type == ENLNG_VAL_STRING && arg1.as.s && arg2.as.s) {
    size_t l1 = (size_t)enlng_u8_count(arg1.as.s);
    size_t l2 = (size_t)enlng_u8_count(arg2.as.s);
    if (l1 == 1 && l2 > 1) {
      item = arg1;
      target = arg2;
    } else if (l1 > 1 && l2 == 1) {
      target = arg1;
      item = arg2;
    } else if (l1 > l2) {
      target = arg1;
      item = arg2;
    } else if (l1 < l2) {
      int64_t pval = (pos.type == ENLNG_VAL_INT) ? pos.as.i : (pos.type == ENLNG_VAL_STRING && pos.as.s ? atoll(pos.as.s) : 0);
      if (pval <= (int64_t)l1) {
        target = arg1;
        item = arg2;
      } else {
        item = arg1;
        target = arg2;
      }
    }
  }

  if (target.type != ENLNG_VAL_STRING || !target.as.s)
    return target;

  const char *s = target.as.s;
  size_t slen = strlen(s);

  char temp[64];
  const char *to_insert = "";
  if (item.type == ENLNG_VAL_STRING && item.as.s) {
    to_insert = item.as.s;
  } else if (item.type == ENLNG_VAL_INT) {
    snprintf(temp, sizeof(temp), "%lld", (long long)item.as.i);
    to_insert = temp;
  }
  size_t ilen = strlen(to_insert);

  int64_t idx = (int64_t)enlng_u8_off(
      s, enlng_parse_position(pos, enlng_u8_count(s), true));

  char *buf = (char *)malloc(slen + ilen + 1);
  memcpy(buf, s, (size_t)idx);
  memcpy(buf + idx, to_insert, ilen);
  strcpy(buf + idx + ilen, s + idx);

  EnlngVal res = enlng_make_string(buf);
  free(buf);
  return res;
}

static inline EnlngVal enlng_builtin_string_insert(EnlngVal arg1, EnlngVal arg2, EnlngVal pos) {
  return enlng_builtin_string_add(arg1, arg2, pos);
}

static inline EnlngVal enlng_builtin_string_remove_at(EnlngVal str, EnlngVal pos) {
  if (str.type != ENLNG_VAL_STRING || !str.as.s)
    return str;
  const char *s = str.as.s;
  size_t slen = strlen(s);
  if (slen == 0)
    return str;

  int64_t idx = (int64_t)enlng_u8_off(
      s, enlng_parse_position(pos, enlng_u8_count(s), false));
  int ck = s[idx] ? enlng_u8_step(s + idx) : 1;
  if (idx < 0 || idx >= (int64_t)slen)
    return str;

  char *buf = (char *)malloc(slen);
  memcpy(buf, s, (size_t)idx);
  strcpy(buf + idx, s + idx + ck);

  EnlngVal res = enlng_make_string(buf);
  free(buf);
  return res;
}

static inline EnlngVal enlng_builtin_string_remove(EnlngVal str, EnlngVal pos) {
  if (str.type != ENLNG_VAL_STRING || !str.as.s)
    return str;
  if (pos.type == ENLNG_VAL_INT) {
    return enlng_builtin_string_remove_at(str, pos);
  }
  if (pos.type == ENLNG_VAL_STRING && pos.as.s) {
    const char *p = pos.as.s;
    if (strcmp(p, "at_first") == 0 || strcmp(p, "at_last") == 0) {
      return enlng_builtin_string_remove_at(str, pos);
    }
    bool is_num = true;
    int i = 0;
    if (p[0] == '-' && p[1] != '\0') i = 1;
    if (p[i] == '\0') is_num = false;
    for (; p[i] != '\0'; i++) {
      if (p[i] < '0' || p[i] > '9') {
        is_num = false;
        break;
      }
    }
    if (is_num) {
      return enlng_builtin_string_remove_at(str, pos);
    }
    char *match_ptr = strstr(str.as.s, pos.as.s);
    if (!match_ptr)
      return str;
    size_t before_len = (size_t)(match_ptr - str.as.s);
    size_t t_len = strlen(pos.as.s);
    size_t after_len = strlen(match_ptr + t_len);
    char *buf = (char *)malloc(before_len + after_len + 1);
    memcpy(buf, str.as.s, before_len);
    strcpy(buf + before_len, match_ptr + t_len);
    EnlngVal res = enlng_make_string(buf);
    free(buf);
    return res;
  }
  return str;
}

static inline EnlngVal enlng_builtin_string_replace(EnlngVal arg1, EnlngVal arg2, EnlngVal pos) {
  EnlngVal new_val = arg1;
  EnlngVal target = arg2;

  if (arg1.type == ENLNG_VAL_STRING && arg2.type == ENLNG_VAL_STRING && arg1.as.s && arg2.as.s) {
    size_t l1 = (size_t)enlng_u8_count(arg1.as.s);
    size_t l2 = (size_t)enlng_u8_count(arg2.as.s);
    if (l1 == 1 && l2 > 1) {
      new_val = arg1;
      target = arg2;
    } else if (l1 > 1 && l2 == 1) {
      target = arg1;
      new_val = arg2;
    } else if (l1 > l2) {
      target = arg1;
      new_val = arg2;
    } else if (l1 < l2) {
      int64_t pval = (pos.type == ENLNG_VAL_INT) ? pos.as.i : (pos.type == ENLNG_VAL_STRING && pos.as.s ? atoll(pos.as.s) : 0);
      if (pval < (int64_t)l1) {
        target = arg1;
        new_val = arg2;
      } else {
        new_val = arg1;
        target = arg2;
      }
    }
  }

  if (target.type != ENLNG_VAL_STRING || !target.as.s)
    return target;

  const char *s = target.as.s;
  size_t slen = strlen(s);
  if (slen == 0)
    return target;

  char temp[64];
  const char *rep = "";
  if (new_val.type == ENLNG_VAL_STRING && new_val.as.s) {
    rep = new_val.as.s;
  } else if (new_val.type == ENLNG_VAL_INT) {
    snprintf(temp, sizeof(temp), "%lld", (long long)new_val.as.i);
    rep = temp;
  }
  size_t rlen = strlen(rep);

  int64_t idx = (int64_t)enlng_u8_off(
      s, enlng_parse_position(pos, enlng_u8_count(s), false));
  int ck = s[idx] ? enlng_u8_step(s + idx) : 1;

  char *buf = (char *)malloc(slen + rlen + 1);
  memcpy(buf, s, (size_t)idx);
  memcpy(buf + idx, rep, rlen);
  strcpy(buf + idx + rlen, s + idx + ck);

  EnlngVal res = enlng_make_string(buf);
  free(buf);
  return res;
}

static inline EnlngVal enlng_builtin_string_set_at(EnlngVal str, EnlngVal pos, EnlngVal new_char) {
  return enlng_builtin_string_replace(new_char, str, pos);
}

/* --- Inputs to built-ins: the errors when a value has the wrong kind --- */
static inline const char *enlng_need_text(const char *fn, EnlngVal v) {
  if (v.type == ENLNG_VAL_STRING && v.as.s)
    return v.as.s;
  char msg[200];
  snprintf(msg, sizeof(msg), "'%s' needs text, but got %s.", fn, enlng_kind(v));
  enlng_throw(msg);
  return "";
}

static inline EnlngList *enlng_need_list(const char *fn, EnlngVal v) {
  if (v.type == ENLNG_VAL_LIST && v.as.l)
    return v.as.l;
  char msg[200];
  snprintf(msg, sizeof(msg), "'%s' needs a list, but got %s.", fn, enlng_kind(v));
  enlng_throw(msg);
  return NULL;
}

static inline int64_t enlng_need_whole(const char *fn, EnlngVal v) {
  if (v.type == ENLNG_VAL_INT)
    return v.as.i;
  char msg[200];
  snprintf(msg, sizeof(msg), "'%s' needs a whole number, but got %s.", fn,
           enlng_kind(v));
  enlng_throw(msg);
  return 0;
}

/* --- The inputs a program was started with: enlng run app.enlng a b --- */
static int enlng_prog_argc = 0;
static char **enlng_prog_argv = NULL;

static inline void enlng_set_args(int argc, char **argv) {
  enlng_prog_argc = argc;
  enlng_prog_argv = argv;
}

static inline EnlngVal enlng_builtin_arguments(void) {
  EnlngList *l = enlng_list_create();
  for (int i = 0; i < enlng_prog_argc; i++)
    enlng_list_push(l, enlng_make_string(enlng_prog_argv[i]));
  return enlng_make_list(l);
}

static inline EnlngVal enlng_builtin_env(EnlngVal name) {
  const char *v = getenv(enlng_need_text("env", name));
  return v ? enlng_make_string(v) : enlng_make_null();
}

static inline EnlngVal enlng_builtin_type_of(EnlngVal v) {
  switch (v.type) {
  case ENLNG_VAL_INT:
  case ENLNG_VAL_BIG: return enlng_make_string("number");
  case ENLNG_VAL_FLOAT: return enlng_make_string("decimal");
  case ENLNG_VAL_STRING: return enlng_make_string("text");
  case ENLNG_VAL_BOOL: return enlng_make_string("true/false");
  case ENLNG_VAL_LIST: return enlng_make_string("list");
  case ENLNG_VAL_MAP: return enlng_make_string("map");
  case ENLNG_VAL_FUNC: return enlng_make_string("function");
  case ENLNG_VAL_BYTES: return enlng_make_string("bytes");
  case ENLNG_VAL_GEN: return enlng_make_string("generator");
  case ENLNG_VAL_TENSOR: return enlng_make_string("tensor");
  default: return enlng_make_string("null");
  }
}

/* --- Characters and their numbers (Unicode code points) --- */
static inline int64_t enlng_u8_decode(const unsigned char *s, int *len) {
  int n = enlng_u8_clen(s[0]);
  int64_t cp = n == 1 ? s[0] : n == 2 ? (s[0] & 0x1F) : n == 3 ? (s[0] & 0x0F) : (s[0] & 0x07);
  for (int i = 1; i < n; i++) {
    if ((s[i] & 0xC0) != 0x80) { /* broken UTF-8: take the byte alone */
      n = 1;
      cp = s[0];
      break;
    }
    cp = (cp << 6) | (s[i] & 0x3F);
  }
  *len = n;
  return cp;
}

static inline int enlng_u8_encode(int64_t cp, char *out) {
  if (cp < 0x80) { out[0] = (char)cp; return 1; }
  if (cp < 0x800) {
    out[0] = (char)(0xC0 | (cp >> 6));
    out[1] = (char)(0x80 | (cp & 0x3F));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12));
    out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F));
    return 3;
  }
  out[0] = (char)(0xF0 | (cp >> 18));
  out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
  out[3] = (char)(0x80 | (cp & 0x3F));
  return 4;
}

static inline EnlngVal enlng_builtin_char_code(EnlngVal v) {
  const char *s = enlng_need_text("char_code", v);
  if (!*s)
    enlng_throw("'char_code' needs text with at least one character.");
  int n;
  return enlng_make_int(enlng_u8_decode((const unsigned char *)s, &n));
}

static inline EnlngVal enlng_builtin_char_of(EnlngVal v) {
  int64_t cp = enlng_need_whole("char_of", v);
  if (cp < 1 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
    char msg[200];
    snprintf(msg, sizeof(msg), "%lld is not the number of a character.", (long long)cp);
    enlng_throw(msg);
  }
  char buf[5];
  int n = enlng_u8_encode(cp, buf);
  buf[n] = '\0';
  return enlng_make_string(buf);
}

/* --- Lists and maps --- */

/* A new list with each value once, in the order first seen. */
static inline EnlngVal enlng_builtin_unique(EnlngVal v) {
  EnlngList *in = enlng_need_list("unique", v);
  EnlngList *out = enlng_list_create();
  EnlngVal seen = enlng_make_map(enlng_map_create());
  for (int i = 0; i < in->count; i++) {
    EnlngVal x = in->items[i];
    char key[96];
    bool keyed = true;
    if (x.type == ENLNG_VAL_INT)
      snprintf(key, sizeof(key), "i%lld", (long long)x.as.i);
    else if (x.type == ENLNG_VAL_FLOAT && x.as.f == floor(x.as.f) &&
             fabs(x.as.f) < 9e18)
      snprintf(key, sizeof(key), "i%lld", (long long)x.as.f);
    else if (x.type == ENLNG_VAL_FLOAT)
      snprintf(key, sizeof(key), "f%.17g", x.as.f);
    else if (x.type == ENLNG_VAL_BOOL)
      snprintf(key, sizeof(key), "b%d", x.as.b ? 1 : 0);
    else if (x.type == ENLNG_VAL_NULL)
      snprintf(key, sizeof(key), "n");
    else
      keyed = false;
    if (x.type == ENLNG_VAL_STRING) {
      size_t n = strlen(x.as.s ? x.as.s : "");
      char *k = (char *)malloc(n + 2);
      k[0] = 's';
      memcpy(k + 1, x.as.s ? x.as.s : "", n + 1);
      bool dup = enlng_map_has(seen, k);
      if (!dup) {
        enlng_map_set(seen, k, enlng_make_bool(true));
        enlng_list_push(out, x);
      }
      free(k);
      continue;
    }
    if (keyed) {
      if (!enlng_map_has(seen, key)) {
        enlng_map_set(seen, key, enlng_make_bool(true));
        enlng_list_push(out, x);
      }
      continue;
    }
    bool dup = false;
    for (int j = 0; j < out->count && !dup; j++)
      dup = enlng_vals_equal(out->items[j], x);
    if (!dup)
      enlng_list_push(out, x);
  }
  return enlng_make_list(out);
}

static inline EnlngVal enlng_builtin_remove_key(EnlngVal map, EnlngVal key) {
  if (map.type != ENLNG_VAL_MAP || !map.as.m) {
    char msg[200];
    snprintf(msg, sizeof(msg), "'remove_key' needs a map, but got %s.", enlng_kind(map));
    enlng_throw(msg);
  }
  const char *k = enlng_need_text("remove_key", key);
  ENLNG_NOT_FROZEN(map);
  EnlngMap *m = map.as.m;
  size_t klen = enlng_str_val_len(key);
  uint32_t h = enlng_hash_str_len(k, klen);
  uint32_t mask = (uint32_t)(m->capacity - 1);
  uint32_t idx = h & mask;
  for (;;) {
    EnlngMapEntry *e = &m->entries[idx];
    if (e->state == ENLNG_MAP_EMPTY)
      return enlng_make_bool(false);
    if (e->state == ENLNG_MAP_OCCUPIED && e->hash == h && e->key_len == klen &&
        memcmp(enlng_entry_key(e), k, klen) == 0) {
      if (e->is_heap_key)
        free(e->k.heap);
      e->state = ENLNG_MAP_TOMBSTONE;
      e->is_heap_key = 0;
      e->val = enlng_make_null();
      m->count--;
      return enlng_make_bool(true);
    }
    idx = (idx + 1u) & mask;
  }
}

/* A position in a list of `count` items; -1 is the last one. */
static inline int enlng_list_pos(const char *fn, EnlngVal pos, int count, bool end_ok) {
  int64_t i = enlng_need_whole(fn, pos);
  if (i < 0)
    i += count;
  if (i < 0 || i > count || (i == count && !end_ok)) {
    char msg[200];
    snprintf(msg, sizeof(msg), "Position %lld is outside the list, which has %d item%s.",
             (long long)enlng_need_whole(fn, pos), count, count == 1 ? "" : "s");
    enlng_throw(msg);
  }
  return (int)i;
}

static inline EnlngVal enlng_builtin_insert_at(EnlngVal list, EnlngVal pos, EnlngVal item) {
  EnlngList *l = enlng_need_list("insert_at", list);
  ENLNG_NOT_FROZEN(list);
  int at = enlng_list_pos("insert_at", pos, l->count, true);
  enlng_list_push(l, item);
  memmove(&l->items[at + 1], &l->items[at], sizeof(EnlngVal) * (size_t)(l->count - 1 - at));
  l->items[at] = item;
  return list;
}

static inline EnlngVal enlng_builtin_remove_at(EnlngVal list, EnlngVal pos) {
  EnlngList *l = enlng_need_list("remove_at", list);
  ENLNG_NOT_FROZEN(list);
  int at = enlng_list_pos("remove_at", pos, l->count, false);
  EnlngVal gone = l->items[at];
  memmove(&l->items[at], &l->items[at + 1], sizeof(EnlngVal) * (size_t)(l->count - 1 - at));
  l->count--;
  return gone;
}

/* --- Time in milliseconds, for measuring how long something takes --- */
static inline EnlngVal enlng_builtin_time_ms(void) {
#ifdef _WIN32
  LARGE_INTEGER f, c;
  QueryPerformanceFrequency(&f);
  QueryPerformanceCounter(&c);
  return enlng_make_int((int64_t)(c.QuadPart / (f.QuadPart / 1000)));
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return enlng_make_int((int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
#endif
}

/* --- check(condition, message): stop with the message when it is false --- */
static inline EnlngVal enlng_builtin_check(EnlngVal cond, EnlngVal message) {
  if (!enlng_is_truthy(cond)) {
    char buf[64], msg[400];
    const char *m = message.type == ENLNG_VAL_STRING && message.as.s
                        ? message.as.s
                        : enlng_val_to_str_buf(message, buf, sizeof(buf));
    snprintf(msg, sizeof(msg), "Check failed: %s", m);
    enlng_throw(msg);
  }
  return enlng_make_bool(true);
}

static inline EnlngVal enlng_builtin_error_trace(void) {
  return enlng_make_string(enlng_last_trace);
}

/* --- JSON: to_json(value), to_json_pretty(value), from_json(text) --- */
static inline void enlng_json_str(EnlngBuf *b, const char *s) {
  enlng_buf_add(b, "\"");
  char tmp[8];
  for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
    switch (*p) {
    case '"': enlng_buf_add(b, "\\\""); break;
    case '\\': enlng_buf_add(b, "\\\\"); break;
    case '\n': enlng_buf_add(b, "\\n"); break;
    case '\r': enlng_buf_add(b, "\\r"); break;
    case '\t': enlng_buf_add(b, "\\t"); break;
    case '\b': enlng_buf_add(b, "\\b"); break;
    case '\f': enlng_buf_add(b, "\\f"); break;
    default:
      if (*p < 0x20) {
        snprintf(tmp, sizeof(tmp), "\\u%04x", *p);
        enlng_buf_add(b, tmp);
      } else {
        tmp[0] = (char)*p;
        tmp[1] = '\0';
        enlng_buf_add(b, tmp);
      }
    }
  }
  enlng_buf_add(b, "\"");
}

static inline void enlng_json_indent(EnlngBuf *b, int pretty, int depth) {
  if (!pretty)
    return;
  enlng_buf_add(b, "\n");
  for (int i = 0; i < depth; i++)
    enlng_buf_add(b, "  ");
}

static inline void enlng_json_val(EnlngBuf *b, EnlngVal v, int pretty, int depth) {
  char tmp[64];
  if (depth > 1000)
    enlng_throw("This value is nested too deeply to turn into JSON.");
  switch (v.type) {
  case ENLNG_VAL_INT:
    snprintf(tmp, sizeof(tmp), "%lld", (long long)v.as.i);
    enlng_buf_add(b, tmp);
    break;
  case ENLNG_VAL_BIG:
    enlng_buf_add(b, v.as.s);
    break;
  case ENLNG_VAL_FLOAT:
    if (v.as.f != v.as.f || v.as.f == HUGE_VAL || v.as.f == -HUGE_VAL)
      enlng_throw("JSON has no way to write an infinite or undefined number.");
    snprintf(tmp, sizeof(tmp), "%.15g", v.as.f);
    if (strtod(tmp, NULL) != v.as.f)
      snprintf(tmp, sizeof(tmp), "%.17g", v.as.f);
    if (!strpbrk(tmp, ".eEn"))
      strcat(tmp, ".0");
    enlng_buf_add(b, tmp);
    break;
  case ENLNG_VAL_STRING:
    enlng_json_str(b, v.as.s ? v.as.s : "");
    break;
  case ENLNG_VAL_BOOL:
    enlng_buf_add(b, v.as.b ? "true" : "false");
    break;
  case ENLNG_VAL_LIST:
    enlng_buf_add(b, "[");
    for (int i = 0; v.as.l && i < v.as.l->count; i++) {
      if (i > 0)
        enlng_buf_add(b, ",");
      enlng_json_indent(b, pretty, depth + 1);
      enlng_json_val(b, v.as.l->items[i], pretty, depth + 1);
    }
    if (v.as.l && v.as.l->count > 0)
      enlng_json_indent(b, pretty, depth);
    enlng_buf_add(b, "]");
    break;
  case ENLNG_VAL_MAP: {
    enlng_buf_add(b, "{");
    int n = 0;
    for (int i = 0; v.as.m && i < v.as.m->capacity; i++) {
      EnlngMapEntry *e = &v.as.m->entries[i];
      if (e->state == ENLNG_MAP_OCCUPIED) {
        if (n++ > 0)
          enlng_buf_add(b, ",");
        enlng_json_indent(b, pretty, depth + 1);
        enlng_json_str(b, enlng_entry_key(e));
        enlng_buf_add(b, pretty ? ": " : ":");
        enlng_json_val(b, e->val, pretty, depth + 1);
      }
    }
    if (n > 0)
      enlng_json_indent(b, pretty, depth);
    enlng_buf_add(b, "}");
    break;
  }
  case ENLNG_VAL_FUNC:
    enlng_throw("A function cannot be turned into JSON.");
    break;
  case ENLNG_VAL_BYTES:
    enlng_throw("Bytes cannot be turned into JSON.");
    break;
  default:
    enlng_buf_add(b, "null");
  }
}

static inline EnlngVal enlng_json_text(EnlngVal v, int pretty) {
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");
  enlng_json_val(&b, v, pretty, 0);
  EnlngVal r = enlng_make_string(b.s);
  free(b.s);
  return r;
}

static inline EnlngVal enlng_builtin_to_json(EnlngVal v) { return enlng_json_text(v, 0); }
static inline EnlngVal enlng_builtin_to_json_pretty(EnlngVal v) { return enlng_json_text(v, 1); }

typedef struct {
  const char *s;
  size_t i;
} EnlngJsonIn;

static inline void enlng_json_fail(EnlngJsonIn *in, const char *why) {
  char msg[300];
  snprintf(msg, sizeof(msg), "This is not valid JSON: %s at character %lu.", why,
           (unsigned long)in->i + 1);
  enlng_throw(msg);
}

static inline void enlng_json_ws(EnlngJsonIn *in) {
  while (in->s[in->i] == ' ' || in->s[in->i] == '\t' || in->s[in->i] == '\n' ||
         in->s[in->i] == '\r')
    in->i++;
}

static inline int enlng_json_hex4(EnlngJsonIn *in) {
  int v = 0;
  for (int k = 0; k < 4; k++) {
    char c = in->s[in->i++];
    v <<= 4;
    if (c >= '0' && c <= '9') v |= c - '0';
    else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
    else enlng_json_fail(in, "a \\u escape needs four hex digits");
  }
  return v;
}

/* The text of a JSON string; the caller frees it. */
static inline char *enlng_json_strval(EnlngJsonIn *in) {
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");
  in->i++; /* the opening quote */
  char tmp[8];
  for (;;) {
    unsigned char c = (unsigned char)in->s[in->i];
    if (c == '\0') {
      free(b.s);
      enlng_json_fail(in, "a text has no closing quote");
    }
    if (c == '"') {
      in->i++;
      break;
    }
    if (c == '\\') {
      in->i++;
      char e = in->s[in->i++];
      switch (e) {
      case '"': enlng_buf_add(&b, "\""); break;
      case '\\': enlng_buf_add(&b, "\\"); break;
      case '/': enlng_buf_add(&b, "/"); break;
      case 'n': enlng_buf_add(&b, "\n"); break;
      case 'r': enlng_buf_add(&b, "\r"); break;
      case 't': enlng_buf_add(&b, "\t"); break;
      case 'b': enlng_buf_add(&b, "\b"); break;
      case 'f': enlng_buf_add(&b, "\f"); break;
      case 'u': {
        int64_t cp = enlng_json_hex4(in);
        if (cp >= 0xD800 && cp <= 0xDBFF && in->s[in->i] == '\\' && in->s[in->i + 1] == 'u') {
          in->i += 2;
          int lo = enlng_json_hex4(in);
          cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
        }
        int n = enlng_u8_encode(cp ? cp : 0xFFFD, tmp);
        tmp[n] = '\0';
        enlng_buf_add(&b, tmp);
        break;
      }
      default:
        free(b.s);
        enlng_json_fail(in, "unknown escape after a backslash");
      }
      continue;
    }
    tmp[0] = (char)c;
    tmp[1] = '\0';
    enlng_buf_add(&b, tmp);
    in->i++;
  }
  return b.s;
}

static inline EnlngVal enlng_json_parse(EnlngJsonIn *in, int depth) {
  if (depth > 1000)
    enlng_json_fail(in, "it is nested too deeply");
  enlng_json_ws(in);
  char c = in->s[in->i];
  if (c == '{') {
    in->i++;
    EnlngVal m = enlng_make_map(enlng_map_create());
    enlng_json_ws(in);
    if (in->s[in->i] == '}') {
      in->i++;
      return m;
    }
    for (;;) {
      enlng_json_ws(in);
      if (in->s[in->i] != '"')
        enlng_json_fail(in, "a key in quotes was expected");
      char *key = enlng_json_strval(in);
      enlng_json_ws(in);
      if (in->s[in->i] != ':') {
        free(key);
        enlng_json_fail(in, "':' was expected after a key");
      }
      in->i++;
      EnlngVal v = enlng_json_parse(in, depth + 1);
      enlng_map_set(m, key, v);
      free(key);
      enlng_json_ws(in);
      if (in->s[in->i] == ',') { in->i++; continue; }
      if (in->s[in->i] == '}') { in->i++; return m; }
      enlng_json_fail(in, "',' or '}' was expected");
    }
  }
  if (c == '[') {
    in->i++;
    EnlngList *l = enlng_list_create();
    enlng_json_ws(in);
    if (in->s[in->i] == ']') {
      in->i++;
      return enlng_make_list(l);
    }
    for (;;) {
      enlng_list_push(l, enlng_json_parse(in, depth + 1));
      enlng_json_ws(in);
      if (in->s[in->i] == ',') { in->i++; continue; }
      if (in->s[in->i] == ']') { in->i++; return enlng_make_list(l); }
      enlng_json_fail(in, "',' or ']' was expected");
    }
  }
  if (c == '"') {
    char *s = enlng_json_strval(in);
    EnlngVal r = enlng_make_string(s);
    free(s);
    return r;
  }
  if (strncmp(in->s + in->i, "true", 4) == 0) { in->i += 4; return enlng_make_bool(true); }
  if (strncmp(in->s + in->i, "false", 5) == 0) { in->i += 5; return enlng_make_bool(false); }
  if (strncmp(in->s + in->i, "null", 4) == 0) { in->i += 4; return enlng_make_null(); }
  if (c == '-' || (c >= '0' && c <= '9')) {
    const char *start = in->s + in->i;
    char *end;
    double d = strtod(start, &end);
    bool whole = true;
    for (const char *q = start; q < end; q++)
      if (*q == '.' || *q == 'e' || *q == 'E')
        whole = false;
    in->i += (size_t)(end - start);
    if (whole) {
      errno = 0;
      long long iv = strtoll(start, NULL, 10);
      if (errno == 0)
        return enlng_make_int((int64_t)iv);
    }
    return enlng_make_float(d);
  }
  enlng_json_fail(in, c ? "a value was expected" : "the text ended too soon");
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_from_json(EnlngVal text) {
  EnlngJsonIn in = {enlng_need_text("from_json", text), 0};
  EnlngVal v = enlng_json_parse(&in, 0);
  enlng_json_ws(&in);
  if (in.s[in.i])
    enlng_json_fail(&in, "there is more after the value");
  return v;
}

/* --- Patterns (regular expressions) ---------------------------------------
   A small backtracking engine: . [abc] [^a-z] \d \w \s \D \W \S \b ^ $
   ( ) (?: ) | * + ? {n} {n,} {n,m}, lazy *? +? ??, and (?i) at the start
   for ignoring upper and lower case. It works on characters, not bytes. */
enum { RX_CHAR, RX_ANY, RX_CLASS, RX_BOL, RX_EOL, RX_WORDB, RX_NWORDB, RX_GROUP };

typedef struct RxNode RxNode;
typedef struct {
  RxNode **items;
  int n;
} RxSeq;

struct RxNode {
  int kind;
  int64_t cp;
  int64_t (*ranges)[2];
  int nranges;
  bool neg;
  RxSeq *alts;
  int nalts;
  int group; /* -1: (?: ) */
  int min, max; /* max -1: no limit */
  bool lazy;
};

typedef struct {
  const char *pat;
  size_t i;
  void **mem;
  int nmem, capmem;
  int ngroups;
  bool icase;
  const char *text;
  size_t len;
  long gs[10], ge[10]; /* group start and end, -1 when unset */
  int depth;
} Rx;

static inline void *rx_alloc(Rx *r, size_t n) {
  void *p = calloc(1, n);
  if (r->nmem >= r->capmem) {
    r->capmem = r->capmem ? r->capmem * 2 : 32;
    r->mem = (void **)realloc(r->mem, sizeof(void *) * r->capmem);
  }
  r->mem[r->nmem++] = p;
  return p;
}

static inline void rx_free(Rx *r) {
  for (int k = 0; k < r->nmem; k++)
    free(r->mem[k]);
  free(r->mem);
  r->mem = NULL;
  r->nmem = r->capmem = 0;
}

static inline void rx_fail(Rx *r, const char *why) {
  char msg[400];
  snprintf(msg, sizeof(msg), "The pattern \"%.120s\" is not valid: %s.", r->pat, why);
  rx_free(r);
  enlng_throw(msg);
}

static inline void rx_add_range(Rx *r, RxNode *nd, int64_t a, int64_t b) {
  int64_t (*nr)[2] = (int64_t(*)[2])rx_alloc(r, sizeof(int64_t) * 2 * (nd->nranges + 1));
  if (nd->nranges)
    memcpy(nr, nd->ranges, sizeof(int64_t) * 2 * nd->nranges);
  nr[nd->nranges][0] = a;
  nr[nd->nranges][1] = b;
  nd->ranges = nr;
  nd->nranges++;
}

/* \d \w \s as ranges; the capital letters are the opposite set */
static inline void rx_add_shorthand(Rx *r, RxNode *nd, char c) {
  switch (c) {
  case 'd': rx_add_range(r, nd, '0', '9'); break;
  case 'w':
    rx_add_range(r, nd, '0', '9'); rx_add_range(r, nd, 'a', 'z');
    rx_add_range(r, nd, 'A', 'Z'); rx_add_range(r, nd, '_', '_');
    break;
  case 's':
    rx_add_range(r, nd, ' ', ' '); rx_add_range(r, nd, '\t', '\r');
    break;
  }
}

static inline int64_t rx_next_cp(Rx *r) {
  int n;
  int64_t cp = enlng_u8_decode((const unsigned char *)r->pat + r->i, &n);
  r->i += (size_t)n;
  return cp;
}

static inline int64_t rx_escape_cp(char c) {
  switch (c) {
  case 'n': return '\n';
  case 't': return '\t';
  case 'r': return '\r';
  case 'f': return '\f';
  case 'v': return '\v';
  case '0': return 0;
  default: return (unsigned char)c;
  }
}

static RxSeq *rx_parse_alt(Rx *r, RxNode *owner);

static inline RxNode *rx_parse_atom(Rx *r) {
  char c = r->pat[r->i];
  RxNode *nd = (RxNode *)rx_alloc(r, sizeof(RxNode));
  nd->min = nd->max = 1;
  if (c == '(') {
    r->i++;
    nd->kind = RX_GROUP;
    if (r->pat[r->i] == '?' && r->pat[r->i + 1] == ':') {
      r->i += 2;
      nd->group = -1;
    } else {
      nd->group = ++r->ngroups;
    }
    rx_parse_alt(r, nd);
    if (r->pat[r->i] != ')')
      rx_fail(r, "a '(' has no matching ')'");
    r->i++;
    return nd;
  }
  if (c == '[') {
    r->i++;
    nd->kind = RX_CLASS;
    if (r->pat[r->i] == '^') {
      nd->neg = true;
      r->i++;
    }
    bool first = true;
    while (r->pat[r->i] && (r->pat[r->i] != ']' || first)) {
      first = false;
      int64_t a;
      if (r->pat[r->i] == '\\') {
        char e = r->pat[r->i + 1];
        if (!e)
          rx_fail(r, "it ends with a backslash");
        r->i += 2;
        if (e == 'd' || e == 'w' || e == 's') {
          rx_add_shorthand(r, nd, e);
          continue;
        }
        a = rx_escape_cp(e);
      } else {
        a = rx_next_cp(r);
      }
      int64_t b = a;
      if (r->pat[r->i] == '-' && r->pat[r->i + 1] && r->pat[r->i + 1] != ']') {
        r->i++;
        if (r->pat[r->i] == '\\') {
          b = rx_escape_cp(r->pat[r->i + 1]);
          r->i += 2;
        } else {
          b = rx_next_cp(r);
        }
        if (b < a)
          rx_fail(r, "a range in [ ] goes backwards");
      }
      rx_add_range(r, nd, a, b);
    }
    if (r->pat[r->i] != ']')
      rx_fail(r, "a '[' has no matching ']'");
    r->i++;
    return nd;
  }
  if (c == '.') { r->i++; nd->kind = RX_ANY; return nd; }
  if (c == '^') { r->i++; nd->kind = RX_BOL; return nd; }
  if (c == '$') { r->i++; nd->kind = RX_EOL; return nd; }
  if (c == '\\') {
    char e = r->pat[r->i + 1];
    if (!e)
      rx_fail(r, "it ends with a backslash");
    r->i += 2;
    if (e == 'b') { nd->kind = RX_WORDB; return nd; }
    if (e == 'B') { nd->kind = RX_NWORDB; return nd; }
    if (e == 'd' || e == 'w' || e == 's' || e == 'D' || e == 'W' || e == 'S') {
      nd->kind = RX_CLASS;
      nd->neg = (e == 'D' || e == 'W' || e == 'S');
      rx_add_shorthand(r, nd, (char)tolower((unsigned char)e));
      return nd;
    }
    nd->kind = RX_CHAR;
    nd->cp = rx_escape_cp(e);
    return nd;
  }
  if (c == '*' || c == '+' || c == '?' || c == '{')
    rx_fail(r, "a repeat sign such as * + ? has nothing before it");
  nd->kind = RX_CHAR;
  nd->cp = rx_next_cp(r);
  return nd;
}

static inline int rx_number(Rx *r) {
  int v = 0;
  if (!isdigit((unsigned char)r->pat[r->i]))
    return -1;
  while (isdigit((unsigned char)r->pat[r->i]))
    v = v * 10 + (r->pat[r->i++] - '0');
  return v;
}

static inline RxSeq *rx_parse_seq(Rx *r) {
  RxSeq *seq = (RxSeq *)rx_alloc(r, sizeof(RxSeq));
  int cap = 0;
  while (r->pat[r->i] && r->pat[r->i] != '|' && r->pat[r->i] != ')') {
    RxNode *nd = rx_parse_atom(r);
    char q = r->pat[r->i];
    if (q == '*' || q == '+' || q == '?') {
      r->i++;
      nd->min = q == '+' ? 1 : 0;
      nd->max = q == '?' ? 1 : -1;
    } else if (q == '{' && isdigit((unsigned char)r->pat[r->i + 1])) {
      r->i++;
      nd->min = rx_number(r);
      nd->max = nd->min;
      if (r->pat[r->i] == ',') {
        r->i++;
        nd->max = rx_number(r);
      }
      if (r->pat[r->i] != '}')
        rx_fail(r, "a '{' repeat has no matching '}'");
      r->i++;
      if (nd->max >= 0 && nd->max < nd->min)
        rx_fail(r, "in {n,m} the second number is smaller than the first");
    }
    if ((nd->min != 1 || nd->max != 1) && r->pat[r->i] == '?') {
      r->i++;
      nd->lazy = true;
    }
    if (nd->kind == RX_BOL || nd->kind == RX_EOL || nd->kind == RX_WORDB || nd->kind == RX_NWORDB)
      if (nd->max != 1 && nd->max != 0)
        nd->max = 1;
    if (seq->n >= cap) {
      cap = cap ? cap * 2 : 8;
      RxNode **ni = (RxNode **)rx_alloc(r, sizeof(RxNode *) * cap);
      if (seq->n)
        memcpy(ni, seq->items, sizeof(RxNode *) * seq->n);
      seq->items = ni;
    }
    seq->items[seq->n++] = nd;
  }
  return seq;
}

static RxSeq *rx_parse_alt(Rx *r, RxNode *owner) {
  int cap = 4;
  owner->alts = (RxSeq *)rx_alloc(r, sizeof(RxSeq) * cap);
  owner->nalts = 0;
  for (;;) {
    RxSeq *s = rx_parse_seq(r);
    if (owner->nalts >= cap) {
      cap *= 2;
      RxSeq *na = (RxSeq *)rx_alloc(r, sizeof(RxSeq) * cap);
      memcpy(na, owner->alts, sizeof(RxSeq) * owner->nalts);
      owner->alts = na;
    }
    owner->alts[owner->nalts++] = *s;
    if (r->pat[r->i] != '|')
      break;
    r->i++;
  }
  return owner->alts;
}

/* What is left to match after the current item. */
enum { RXK_SEQ, RXK_REP, RXK_CLOSE };
typedef struct RxK {
  int kind;
  RxSeq *seq;
  int idx;
  RxNode *node;
  int count;
  long start;
  struct RxK *next;
} RxK;

static inline bool rx_word_at(Rx *r, long pos) {
  if (pos < 0 || (size_t)pos >= r->len)
    return false;
  unsigned char c = (unsigned char)r->text[pos];
  return isalnum(c) || c == '_';
}

static inline int64_t rx_fold(Rx *r, int64_t cp) {
  return r->icase && cp < 128 ? tolower((int)cp) : cp;
}

/* Does one character node match at pos? Gives its length in bytes, or 0. */
static inline int rx_char_len(Rx *r, RxNode *nd, long pos) {
  if ((size_t)pos >= r->len)
    return 0;
  int n;
  int64_t cp = enlng_u8_decode((const unsigned char *)r->text + pos, &n);
  if (nd->kind == RX_ANY)
    return cp == '\n' ? 0 : n;
  if (nd->kind == RX_CHAR)
    return rx_fold(r, cp) == rx_fold(r, nd->cp) ? n : 0;
  bool in = false;
  int64_t f = rx_fold(r, cp);
  for (int k = 0; k < nd->nranges && !in; k++) {
    in = cp >= nd->ranges[k][0] && cp <= nd->ranges[k][1];
    if (!in && r->icase && f != cp)
      in = f >= nd->ranges[k][0] && f <= nd->ranges[k][1];
    if (!in && r->icase && cp < 128 && isalpha((int)cp)) {
      int64_t u = toupper((int)cp);
      in = u >= nd->ranges[k][0] && u <= nd->ranges[k][1];
    }
  }
  return in != nd->neg ? n : 0;
}

static bool rx_cont(Rx *r, RxK *k, long pos);
static bool rx_rep(Rx *r, RxNode *nd, int count, long pos, RxK *rest);

static bool rx_one(Rx *r, RxNode *nd, long pos, RxK *k) {
  switch (nd->kind) {
  case RX_CHAR:
  case RX_ANY:
  case RX_CLASS: {
    int n = rx_char_len(r, nd, pos);
    return n > 0 && rx_cont(r, k, pos + n);
  }
  case RX_BOL: return pos == 0 && rx_cont(r, k, pos);
  case RX_EOL: return (size_t)pos == r->len && rx_cont(r, k, pos);
  case RX_WORDB:
  case RX_NWORDB: {
    bool edge = rx_word_at(r, pos - 1) != rx_word_at(r, pos);
    return edge == (nd->kind == RX_WORDB) && rx_cont(r, k, pos);
  }
  case RX_GROUP: {
    long old_s = 0, old_e = 0;
    int g = nd->group;
    if (g > 0 && g < 10) {
      old_s = r->gs[g];
      old_e = r->ge[g];
      r->gs[g] = pos;
    }
    RxK close = {RXK_CLOSE, NULL, 0, nd, 0, pos, k};
    for (int a = 0; a < nd->nalts; a++) {
      RxK s = {RXK_SEQ, &nd->alts[a], 0, NULL, 0, 0, &close};
      if (rx_cont(r, &s, pos))
        return true;
    }
    if (g > 0 && g < 10) {
      r->gs[g] = old_s;
      r->ge[g] = old_e;
    }
    return false;
  }
  }
  return false;
}

static bool rx_rep(Rx *r, RxNode *nd, int count, long pos, RxK *rest) {
  if (++r->depth > 20000) {
    rx_free(r);
    enlng_throw("The pattern needs too many steps on this text. Try a simpler pattern.");
  }
  bool ok = false;
  bool simple = nd->kind == RX_CHAR || nd->kind == RX_ANY || nd->kind == RX_CLASS;
  if (simple && !nd->lazy && (nd->max < 0 || nd->max > 1)) {
    /* a run of single characters: take as many as allowed, then give back
       one at a time, without a step per character */
    long p = pos;
    int got = count;
    while ((nd->max < 0 || got < nd->max)) {
      int n = rx_char_len(r, nd, p);
      if (n == 0)
        break;
      p += n;
      got++;
    }
    while (got >= nd->min) {
      if (rx_cont(r, rest, p)) {
        ok = true;
        break;
      }
      if (got == count)
        break;
      do
        p--;
      while (p > pos && ((unsigned char)r->text[p] & 0xC0) == 0x80);
      got--;
    }
  } else {
    bool can_more = nd->max < 0 || count < nd->max;
    bool can_stop = count >= nd->min;
    RxK again = {RXK_REP, NULL, 0, nd, count + 1, pos, rest};
    if (nd->lazy) {
      ok = (can_stop && rx_cont(r, rest, pos)) || (can_more && rx_one(r, nd, pos, &again));
    } else {
      ok = (can_more && rx_one(r, nd, pos, &again)) || (can_stop && rx_cont(r, rest, pos));
    }
  }
  r->depth--;
  return ok;
}

static bool rx_cont(Rx *r, RxK *k, long pos) {
  if (!k) {
    r->ge[0] = pos;
    return true;
  }
  if (k->kind == RXK_SEQ) {
    if (k->idx == k->seq->n)
      return rx_cont(r, k->next, pos);
    RxK rest = {RXK_SEQ, k->seq, k->idx + 1, NULL, 0, 0, k->next};
    return rx_rep(r, k->seq->items[k->idx], 0, pos, &rest);
  }
  if (k->kind == RXK_REP) {
    if (pos == k->start && k->count > k->node->min)
      return false; /* a repeat that matched nothing would loop forever */
    return rx_rep(r, k->node, k->count, pos, k->next);
  }
  /* RXK_CLOSE: the group ends here */
  int g = k->node->group;
  long old = 0;
  if (g > 0 && g < 10) {
    old = r->ge[g];
    r->ge[g] = pos;
  }
  if (rx_cont(r, k->next, pos))
    return true;
  if (g > 0 && g < 10)
    r->ge[g] = old;
  return false;
}

static inline RxNode *rx_compile(Rx *r, const char *pat) {
  memset(r, 0, sizeof(*r));
  r->pat = pat;
  if (strncmp(pat, "(?i)", 4) == 0) {
    r->icase = true;
    r->i = 4;
  }
  RxNode *top = (RxNode *)rx_alloc(r, sizeof(RxNode));
  top->kind = RX_GROUP;
  top->group = -1;
  top->min = top->max = 1;
  rx_parse_alt(r, top);
  if (r->pat[r->i] == ')')
    rx_fail(r, "a ')' has no matching '('");
  return top;
}

/* Finds the first match at or after `from`; group 0 is the whole match. */
static inline bool rx_search(Rx *r, RxNode *top, const char *text, long from) {
  r->text = text;
  r->len = strlen(text);
  for (long pos = from; (size_t)pos <= r->len;) {
    for (int g = 0; g < 10; g++)
      r->gs[g] = r->ge[g] = -1;
    r->depth = 0;
    r->gs[0] = pos;
    RxK s = {RXK_SEQ, &top->alts[0], 0, NULL, 0, 0, NULL};
    bool hit = false;
    for (int a = 0; a < top->nalts && !hit; a++) {
      s.seq = &top->alts[a];
      hit = rx_cont(r, &s, pos);
    }
    if (hit)
      return true;
    if ((size_t)pos == r->len)
      break;
    pos += enlng_u8_clen((unsigned char)text[pos]);
  }
  return false;
}

static inline EnlngVal rx_slice(const char *text, long a, long b) {
  if (a < 0 || b < a)
    return enlng_make_null();
  char *t = (char *)malloc((size_t)(b - a) + 1);
  memcpy(t, text + a, (size_t)(b - a));
  t[b - a] = '\0';
  EnlngVal v = enlng_make_string(t);
  free(t);
  return v;
}

static inline EnlngVal enlng_builtin_regex_match(EnlngVal pat, EnlngVal text) {
  const char *p = enlng_need_text("regex_match", pat);
  const char *t = enlng_need_text("regex_match", text);
  Rx r;
  RxNode *top = rx_compile(&r, p);
  bool hit = rx_search(&r, top, t, 0);
  rx_free(&r);
  return enlng_make_bool(hit);
}

static inline EnlngVal enlng_builtin_regex_find(EnlngVal pat, EnlngVal text) {
  const char *p = enlng_need_text("regex_find", pat);
  const char *t = enlng_need_text("regex_find", text);
  Rx r;
  RxNode *top = rx_compile(&r, p);
  EnlngVal out = enlng_make_null();
  if (rx_search(&r, top, t, 0))
    out = rx_slice(t, r.gs[0], r.ge[0]);
  rx_free(&r);
  return out;
}

static inline EnlngVal enlng_builtin_regex_find_all(EnlngVal pat, EnlngVal text) {
  const char *p = enlng_need_text("regex_find_all", pat);
  const char *t = enlng_need_text("regex_find_all", text);
  Rx r;
  RxNode *top = rx_compile(&r, p);
  EnlngList *l = enlng_list_create();
  long from = 0, len = (long)strlen(t);
  while (from <= len && rx_search(&r, top, t, from)) {
    enlng_list_push(l, rx_slice(t, r.gs[0], r.ge[0]));
    from = r.ge[0] > r.gs[0] ? r.ge[0] : r.ge[0] + (r.ge[0] < len ? enlng_u8_clen((unsigned char)t[r.ge[0]]) : 1);
  }
  rx_free(&r);
  return enlng_make_list(l);
}

/* The parts of the first match: [whole match, group 1, group 2, ...]. */
static inline EnlngVal enlng_builtin_regex_groups(EnlngVal pat, EnlngVal text) {
  const char *p = enlng_need_text("regex_groups", pat);
  const char *t = enlng_need_text("regex_groups", text);
  Rx r;
  RxNode *top = rx_compile(&r, p);
  EnlngVal out = enlng_make_null();
  if (rx_search(&r, top, t, 0)) {
    EnlngList *l = enlng_list_create();
    int n = r.ngroups < 9 ? r.ngroups : 9;
    for (int g = 0; g <= n; g++)
      enlng_list_push(l, rx_slice(t, r.gs[g], r.ge[g]));
    out = enlng_make_list(l);
  }
  rx_free(&r);
  return out;
}

/* Every match replaced; $0 is the match and $1 to $9 its groups, $$ is $. */
static inline EnlngVal enlng_builtin_regex_replace(EnlngVal pat, EnlngVal text, EnlngVal with) {
  const char *p = enlng_need_text("regex_replace", pat);
  const char *t = enlng_need_text("regex_replace", text);
  const char *w = enlng_need_text("regex_replace", with);
  Rx r;
  RxNode *top = rx_compile(&r, p);
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");
  long from = 0, copied = 0, len = (long)strlen(t);
  char one[2] = {0, 0};
  while (from <= len && rx_search(&r, top, t, from)) {
    for (long k = copied; k < r.gs[0]; k++) {
      one[0] = t[k];
      enlng_buf_add(&b, one);
    }
    for (const char *q = w; *q; q++) {
      if (*q == '$' && q[1] == '$') {
        enlng_buf_add(&b, "$");
        q++;
      } else if (*q == '$' && isdigit((unsigned char)q[1])) {
        int g = q[1] - '0';
        if (g <= r.ngroups && r.gs[g] >= 0 && r.ge[g] >= r.gs[g])
          for (long k = r.gs[g]; k < r.ge[g]; k++) {
            one[0] = t[k];
            enlng_buf_add(&b, one);
          }
        q++;
      } else {
        one[0] = *q;
        enlng_buf_add(&b, one);
      }
    }
    copied = r.ge[0];
    if (r.ge[0] > r.gs[0]) {
      from = r.ge[0];
    } else {
      if (r.ge[0] < len) {
        int n = enlng_u8_clen((unsigned char)t[r.ge[0]]);
        for (int k = 0; k < n; k++) {
          one[0] = t[r.ge[0] + k];
          enlng_buf_add(&b, one);
        }
        copied = r.ge[0] + n;
        from = copied;
      } else {
        from = len + 1;
      }
    }
  }
  if (copied < len)
    enlng_buf_add(&b, t + copied);
  rx_free(&r);
  EnlngVal out = enlng_make_string(b.s);
  free(b.s);
  return out;
}

static inline EnlngVal enlng_builtin_regex_split(EnlngVal pat, EnlngVal text) {
  const char *p = enlng_need_text("regex_split", pat);
  const char *t = enlng_need_text("regex_split", text);
  Rx r;
  RxNode *top = rx_compile(&r, p);
  EnlngList *l = enlng_list_create();
  long from = 0, piece = 0, len = (long)strlen(t);
  while (from <= len && rx_search(&r, top, t, from)) {
    if (r.ge[0] == r.gs[0]) { /* an empty match does not split */
      if (r.ge[0] >= len)
        break;
      from = r.ge[0] + enlng_u8_clen((unsigned char)t[r.ge[0]]);
      continue;
    }
    enlng_list_push(l, rx_slice(t, piece, r.gs[0]));
    piece = from = r.ge[0];
  }
  enlng_list_push(l, rx_slice(t, piece, len));
  rx_free(&r);
  return enlng_make_list(l);
}

/* --- Dates and times (local time) --- */
static inline EnlngVal enlng_builtin_format_time(EnlngVal secs, EnlngVal pattern) {
  time_t t = (time_t)enlng_need_whole("format_time", secs);
  const char *f = enlng_need_text("format_time", pattern);
  struct tm *tm = localtime(&t);
  if (!tm)
    enlng_throw("'format_time' was given a time it cannot show.");
  char out[512];
  size_t n = strftime(out, sizeof(out), f, tm);
  if (n == 0 && *f)
    out[0] = '\0';
  return enlng_make_string(out);
}

static inline EnlngVal enlng_builtin_date_parts(EnlngVal secs) {
  static const char *days[] = {"Sunday", "Monday", "Tuesday", "Wednesday",
                               "Thursday", "Friday", "Saturday"};
  time_t t = (time_t)enlng_need_whole("date_parts", secs);
  struct tm *tm = localtime(&t);
  if (!tm)
    enlng_throw("'date_parts' was given a time it cannot show.");
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "year", enlng_make_int(tm->tm_year + 1900));
  enlng_map_set(m, "month", enlng_make_int(tm->tm_mon + 1));
  enlng_map_set(m, "day", enlng_make_int(tm->tm_mday));
  enlng_map_set(m, "hour", enlng_make_int(tm->tm_hour));
  enlng_map_set(m, "minute", enlng_make_int(tm->tm_min));
  enlng_map_set(m, "second", enlng_make_int(tm->tm_sec));
  enlng_map_set(m, "weekday", enlng_make_string(days[tm->tm_wday]));
  enlng_map_set(m, "day_of_year", enlng_make_int(tm->tm_yday + 1));
  return m;
}

static inline int enlng_part(EnlngVal m, const char *key, int dflt) {
  if (!enlng_map_has(m, key))
    return dflt;
  EnlngVal v = enlng_map_get(m, key);
  char fn[40];
  snprintf(fn, sizeof(fn), "make_time (%s)", key);
  return (int)enlng_need_whole(fn, v);
}

/* {"year": 2026, "month": 11, "day": 1} -> seconds; missing parts are 0
   (month and day are 1). */
static inline EnlngVal enlng_builtin_make_time(EnlngVal parts) {
  if (parts.type != ENLNG_VAL_MAP) {
    char msg[200];
    snprintf(msg, sizeof(msg),
             "'make_time' needs a map such as {\"year\": 2026, \"month\": 1, "
             "\"day\": 31}, but got %s.", enlng_kind(parts));
    enlng_throw(msg);
  }
  struct tm tm;
  memset(&tm, 0, sizeof(tm));
  tm.tm_year = enlng_part(parts, "year", 1970) - 1900;
  tm.tm_mon = enlng_part(parts, "month", 1) - 1;
  tm.tm_mday = enlng_part(parts, "day", 1);
  tm.tm_hour = enlng_part(parts, "hour", 0);
  tm.tm_min = enlng_part(parts, "minute", 0);
  tm.tm_sec = enlng_part(parts, "second", 0);
  tm.tm_isdst = -1;
  time_t t = mktime(&tm);
  if (t == (time_t)-1)
    enlng_throw("'make_time' was given a date it cannot handle.");
  return enlng_make_int((int64_t)t);
}

/* --- Folders --- */
#ifdef _WIN32
#include <direct.h>
#define enlng_mkdir(p) _mkdir(p)
#define enlng_rmdir(p) _rmdir(p)
#define enlng_popen _popen
#define enlng_pclose _pclose
#ifndef _MSC_VER
FILE *_popen(const char *, const char *);
int _pclose(FILE *);
#endif
#else
#include <dirent.h>
#include <sys/stat.h>
#include <sys/wait.h>
#define enlng_mkdir(p) mkdir(p, 0777)
#define enlng_rmdir(p) rmdir(p)
#define enlng_popen popen
#define enlng_pclose pclose
#endif

static inline bool enlng_is_dir(const char *p) {
#ifdef _WIN32
  DWORD a = GetFileAttributesA(p);
  return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
#else
  struct stat st;
  return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static inline EnlngVal enlng_builtin_is_folder(EnlngVal path) {
  return enlng_make_bool(enlng_is_dir(enlng_need_text("is_folder", path)));
}

static inline int enlng_cmp_cstr(const void *a, const void *b) {
  return strcmp(*(char *const *)a, *(char *const *)b);
}

/* The names in a folder, sorted. */
static inline EnlngVal enlng_builtin_list_folder(EnlngVal path) {
  const char *p = enlng_need_text("list_folder", path);
  if (!enlng_is_dir(p)) {
    char msg[600];
    snprintf(msg, sizeof(msg), "There is no folder called \"%.500s\".", p);
    enlng_throw(msg);
  }
  char **names = NULL;
  int n = 0, cap = 0;
#ifdef _WIN32
  char pattern[1100];
  snprintf(pattern, sizeof(pattern), "%s\\*", p);
  WIN32_FIND_DATAA fd;
  HANDLE h = FindFirstFileA(pattern, &fd);
  if (h != INVALID_HANDLE_VALUE) {
    do {
      const char *nm = fd.cFileName;
#else
  DIR *d = opendir(p);
  struct dirent *de;
  while (d && (de = readdir(d)) != NULL) {
    {
      const char *nm = de->d_name;
#endif
      if (strcmp(nm, ".") != 0 && strcmp(nm, "..") != 0) {
        if (n >= cap) {
          cap = cap ? cap * 2 : 32;
          names = (char **)realloc(names, sizeof(char *) * cap);
        }
        size_t k = strlen(nm);
        names[n] = (char *)malloc(k + 1);
        memcpy(names[n], nm, k + 1);
        n++;
      }
#ifdef _WIN32
    } while (FindNextFileA(h, &fd));
    FindClose(h);
  }
#else
    }
  }
  if (d)
    closedir(d);
#endif
  if (n > 1)
    qsort(names, (size_t)n, sizeof(char *), enlng_cmp_cstr);
  EnlngList *l = enlng_list_create();
  for (int i = 0; i < n; i++) {
    enlng_list_push(l, enlng_make_string(names[i]));
    free(names[i]);
  }
  free(names);
  return enlng_make_list(l);
}

/* Makes a folder and any folders above it that are missing. */
static inline EnlngVal enlng_builtin_make_folder(EnlngVal path) {
  const char *p = enlng_need_text("make_folder", path);
  size_t k = strlen(p);
  char *buf = (char *)malloc(k + 1);
  memcpy(buf, p, k + 1);
  for (size_t i = 1; i <= k; i++) {
    if (buf[i] == '/' || buf[i] == '\\' || buf[i] == '\0') {
      char c = buf[i];
      buf[i] = '\0';
      if (!(i == 2 && buf[1] == ':') && !enlng_is_dir(buf))
        enlng_mkdir(buf);
      buf[i] = c;
    }
  }
  free(buf);
  return enlng_make_bool(enlng_is_dir(p));
}

/* Deletes a file, or a folder that is empty. */
static inline EnlngVal enlng_builtin_delete_file(EnlngVal path) {
  const char *p = enlng_need_text("delete_file", path);
  if (enlng_is_dir(p))
    return enlng_make_bool(enlng_rmdir(p) == 0);
  return enlng_make_bool(remove(p) == 0);
}

static inline EnlngVal enlng_builtin_rename_file(EnlngVal from, EnlngVal to) {
  const char *a = enlng_need_text("rename_file", from);
  const char *b = enlng_need_text("rename_file", to);
  return enlng_make_bool(rename(a, b) == 0);
}

/* --- Running other programs --- */

/* Everything a command prints, and the number it ends with. */
static inline EnlngVal enlng_run_shell(const char *cmd, int *code) {
  enlng_wait_begin();
  FILE *f = enlng_popen(cmd, "r");
  if (!f) {
    enlng_wait_end();
    *code = -1;
    return enlng_make_string("");
  }
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");
  char chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof(chunk) - 1, f)) > 0) {
    chunk[n] = '\0';
    enlng_buf_add(&b, chunk);
  }
  int st = enlng_pclose(f);
  enlng_wait_end();
#ifdef _WIN32
  *code = st;
#else
  *code = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
#endif
  EnlngVal out = enlng_make_string(b.s);
  free(b.s);
  return out;
}

/* run_command("git status") -> {"code": 0, "output": "..."} */
static inline EnlngVal enlng_builtin_run_command(EnlngVal command) {
  const char *c = enlng_need_text("run_command", command);
  size_t k = strlen(c);
  char *full = (char *)malloc(k + 16);
#ifdef _WIN32
  snprintf(full, k + 16, "\"%s 2>&1\"", c); /* cmd.exe drops the outer quotes */
#else
  snprintf(full, k + 16, "%s 2>&1", c);
#endif
  fflush(stdout);
  int code;
  EnlngVal out = enlng_run_shell(full, &code);
  free(full);
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "code", enlng_make_int(code));
  enlng_map_set(m, "output", out);
  return m;
}

/* exec_process(argv_list, stdin_text) -> {"code": int, "stdout": text, "stderr": text} */
#define ENLNG_PROC_MAX_CAP ((size_t)64u * 1024u * 1024u)

#if defined(_WIN32)
typedef struct {
  HANDLE hRead;
  char *buf;
  size_t len;
  size_t cap;
  int err;
} EnlngWinPipeReader;

static DWORD WINAPI enlng_win_pipe_reader_thread(LPVOID arg) {
  EnlngWinPipeReader *r = (EnlngWinPipeReader *)arg;
  char tmp[4096];
  for (;;) {
    DWORD got = 0;
    BOOL ok = ReadFile(r->hRead, tmp, (DWORD)sizeof(tmp), &got, NULL);
    if (!ok || got == 0)
      break;
    if (r->len < ENLNG_PROC_MAX_CAP) {
      size_t take = (size_t)got;
      if (take > ENLNG_PROC_MAX_CAP - r->len)
        take = ENLNG_PROC_MAX_CAP - r->len;
      if (r->len + take > r->cap) {
        size_t ncap = r->cap ? r->cap * 2u : 4096u;
        while (ncap < r->len + take) {
          if (ncap > ENLNG_PROC_MAX_CAP / 2u) {
            ncap = ENLNG_PROC_MAX_CAP;
            break;
          }
          ncap *= 2u;
        }
        if (ncap > ENLNG_PROC_MAX_CAP)
          ncap = ENLNG_PROC_MAX_CAP;
        char *nb = (char *)realloc(r->buf, ncap);
        if (!nb) {
          r->err = 1;
          break;
        }
        r->buf = nb;
        r->cap = ncap;
      }
      memcpy(r->buf + r->len, tmp, take);
      r->len += take;
    }
  }
  return 0;
}

static inline int enlng_win_buf_push(char **buf, size_t *len, size_t *cap, char ch) {
  if (*len + 1u >= *cap) {
    size_t ncap = *cap ? *cap * 2u : 256u;
    char *nb = (char *)realloc(*buf, ncap);
    if (!nb)
      return -1;
    *buf = nb;
    *cap = ncap;
  }
  (*buf)[(*len)++] = ch;
  return 0;
}

static inline char *enlng_win_build_cmdline(EnlngList *argv_list) {
  char *cmd = NULL;
  size_t len = 0, cap = 0;
  for (int i = 0; i < argv_list->count; i++) {
    if (i > 0 && enlng_win_buf_push(&cmd, &len, &cap, ' ') != 0) {
      free(cmd);
      return NULL;
    }
    const char *a = argv_list->items[i].as.s;
    size_t alen = strlen(a);
    bool quote = (alen == 0);
    for (size_t j = 0; j < alen && !quote; j++) {
      char c = a[j];
      if (c == ' ' || c == '\t' || c == '"' || c == '&' || c == '|' ||
          c == '<' || c == '>' || c == '^')
        quote = true;
    }
    if (!quote) {
      for (size_t j = 0; j < alen; j++) {
        if (enlng_win_buf_push(&cmd, &len, &cap, a[j]) != 0) {
          free(cmd);
          return NULL;
        }
      }
      continue;
    }
    if (enlng_win_buf_push(&cmd, &len, &cap, '"') != 0) {
      free(cmd);
      return NULL;
    }
    for (size_t j = 0; j < alen; ) {
      size_t bs = 0;
      while (j < alen && a[j] == '\\') {
        bs++;
        j++;
      }
      if (j == alen) {
        for (size_t k = 0; k < bs * 2u; k++) {
          if (enlng_win_buf_push(&cmd, &len, &cap, '\\') != 0) {
            free(cmd);
            return NULL;
          }
        }
        break;
      } else if (a[j] == '"') {
        for (size_t k = 0; k < bs * 2u + 1u; k++) {
          if (enlng_win_buf_push(&cmd, &len, &cap, '\\') != 0) {
            free(cmd);
            return NULL;
          }
        }
        if (enlng_win_buf_push(&cmd, &len, &cap, '"') != 0) {
          free(cmd);
          return NULL;
        }
        j++;
      } else {
        for (size_t k = 0; k < bs; k++) {
          if (enlng_win_buf_push(&cmd, &len, &cap, '\\') != 0) {
            free(cmd);
            return NULL;
          }
        }
        if (enlng_win_buf_push(&cmd, &len, &cap, a[j]) != 0) {
          free(cmd);
          return NULL;
        }
        j++;
      }
    }
    if (enlng_win_buf_push(&cmd, &len, &cap, '"') != 0) {
      free(cmd);
      return NULL;
    }
  }
  if (enlng_win_buf_push(&cmd, &len, &cap, '\0') != 0) {
    free(cmd);
    return NULL;
  }
  cmd[len - 1u] = '\0';
  return cmd;
}
#elif !defined(__EMSCRIPTEN__)
static inline int enlng_posix_append_pipe(int fd, char **buf, size_t *len,
                                          size_t *cap, bool *eof_hit) {
  char tmp[4096];
  for (;;) {
    ssize_t r = read(fd, tmp, sizeof(tmp));
    if (r > 0) {
      if (*len < ENLNG_PROC_MAX_CAP) {
        size_t take = (size_t)r;
        if (take > ENLNG_PROC_MAX_CAP - *len)
          take = ENLNG_PROC_MAX_CAP - *len;
        if (*len + take > *cap) {
          size_t ncap = *cap ? *cap * 2u : 4096u;
          while (ncap < *len + take) {
            if (ncap > ENLNG_PROC_MAX_CAP / 2u) {
              ncap = ENLNG_PROC_MAX_CAP;
              break;
            }
            ncap *= 2u;
          }
          if (ncap > ENLNG_PROC_MAX_CAP)
            ncap = ENLNG_PROC_MAX_CAP;
          char *nb = (char *)realloc(*buf, ncap);
          if (!nb)
            return -1;
          *buf = nb;
          *cap = ncap;
        }
        memcpy(*buf + *len, tmp, take);
        *len += take;
      }
    } else if (r == 0) {
      *eof_hit = true;
      return 0;
    } else if (errno == EINTR) {
      continue;
    } else if (errno == EAGAIN || errno == EWOULDBLOCK) {
      return 0;
    } else {
      *eof_hit = true;
      return 0;
    }
  }
}
#endif

static inline EnlngVal enlng_builtin_exec_process(EnlngVal argv_val,
                                                  EnlngVal stdin_val) {
  if (argv_val.type != ENLNG_VAL_LIST || !argv_val.as.l ||
      argv_val.as.l->count <= 0)
    enlng_throw("exec_process: argv_list must be a non-empty list of text.");
  EnlngList *argv_list = argv_val.as.l;
  for (int i = 0; i < argv_list->count; i++) {
    EnlngVal item = argv_list->items[i];
    if (item.type != ENLNG_VAL_STRING || !item.as.s)
      enlng_throw("exec_process: every argv element must be text.");
    if (enlng_str_val_len(item) != strlen(item.as.s))
      enlng_throw("exec_process: argv element cannot contain NUL bytes.");
    if (i == 0 && item.as.s[0] == '\0')
      enlng_throw("exec_process: program name cannot be empty.");
  }

  const uint8_t *stdin_ptr = NULL;
  size_t stdin_len = 0;
  if (stdin_val.type == ENLNG_VAL_NULL) {
    stdin_ptr = NULL;
    stdin_len = 0;
  } else if (stdin_val.type == ENLNG_VAL_STRING && stdin_val.as.s) {
    stdin_ptr = (const uint8_t *)stdin_val.as.s;
    stdin_len = enlng_str_val_len(stdin_val);
  } else if (stdin_val.type == ENLNG_VAL_BYTES && stdin_val.as.bytes) {
    stdin_ptr = stdin_val.as.bytes->data;
    stdin_len = stdin_val.as.bytes->len;
  } else {
    enlng_throw("exec_process: stdin must be text, bytes, or null.");
  }

#if defined(__EMSCRIPTEN__)
  (void)stdin_ptr;
  (void)stdin_len;
  enlng_throw("Subprocess execution is not available in the browser version.");
  return enlng_make_null();
#elif defined(_WIN32)
  char *cmdline = enlng_win_build_cmdline(argv_list);
  if (!cmdline)
    enlng_out_of_memory(256u);

  SECURITY_ATTRIBUTES sa;
  sa.nLength = sizeof(sa);
  sa.lpSecurityDescriptor = NULL;
  sa.bInheritHandle = TRUE;

  HANDLE hInRd = NULL, hInWr = NULL;
  HANDLE hOutRd = NULL, hOutWr = NULL;
  HANDLE hErrRd = NULL, hErrWr = NULL;

  if (!CreatePipe(&hInRd, &hInWr, &sa, 0) ||
      !SetHandleInformation(hInWr, HANDLE_FLAG_INHERIT, 0) ||
      !CreatePipe(&hOutRd, &hOutWr, &sa, 0) ||
      !SetHandleInformation(hOutRd, HANDLE_FLAG_INHERIT, 0) ||
      !CreatePipe(&hErrRd, &hErrWr, &sa, 0) ||
      !SetHandleInformation(hErrRd, HANDLE_FLAG_INHERIT, 0)) {
    if (hInRd) CloseHandle(hInRd);
    if (hInWr) CloseHandle(hInWr);
    if (hOutRd) CloseHandle(hOutRd);
    if (hOutWr) CloseHandle(hOutWr);
    if (hErrRd) CloseHandle(hErrRd);
    if (hErrWr) CloseHandle(hErrWr);
    free(cmdline);
    enlng_throw("exec_process: failed to create pipes.");
  }

  STARTUPINFOA si;
  PROCESS_INFORMATION pi;
  memset(&si, 0, sizeof(si));
  si.cb = sizeof(si);
  si.dwFlags = STARTF_USESTDHANDLES;
  si.hStdInput = hInRd;
  si.hStdOutput = hOutWr;
  si.hStdError = hErrWr;
  memset(&pi, 0, sizeof(pi));

  fflush(stdout);
  fflush(stderr);
  BOOL created = CreateProcessA(NULL, cmdline, NULL, NULL, TRUE,
                                CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
  DWORD create_err = created ? 0 : GetLastError();
  CloseHandle(hInRd);
  CloseHandle(hOutWr);
  CloseHandle(hErrWr);
  free(cmdline);

  if (!created) {
    CloseHandle(hInWr);
    CloseHandle(hOutRd);
    CloseHandle(hErrRd);
    char msg[300];
    snprintf(msg, sizeof(msg), "exec_process: failed to launch '%s' (error %lu).",
             argv_list->items[0].as.s, (unsigned long)create_err);
    enlng_throw(msg);
  }

  EnlngWinPipeReader out_pb = {hOutRd, NULL, 0, 0, 0};
  EnlngWinPipeReader err_pb = {hErrRd, NULL, 0, 0, 0};
  HANDLE th_out = CreateThread(NULL, 65536u, enlng_win_pipe_reader_thread,
                               &out_pb, 0, NULL);
  HANDLE th_err = CreateThread(NULL, 65536u, enlng_win_pipe_reader_thread,
                               &err_pb, 0, NULL);

  enlng_wait_begin();
  size_t written = 0;
  while (written < stdin_len && stdin_ptr) {
    size_t chunk = stdin_len - written;
    if (chunk > 65536u)
      chunk = 65536u;
    DWORD wrote = 0;
    if (!WriteFile(hInWr, stdin_ptr + written, (DWORD)chunk, &wrote, NULL) ||
        wrote == 0) {
      break;
    }
    written += (size_t)wrote;
  }
  CloseHandle(hInWr);

  if (th_out) {
    WaitForSingleObject(th_out, INFINITE);
    CloseHandle(th_out);
  } else {
    enlng_win_pipe_reader_thread(&out_pb);
  }
  if (th_err) {
    WaitForSingleObject(th_err, INFINITE);
    CloseHandle(th_err);
  } else {
    enlng_win_pipe_reader_thread(&err_pb);
  }
  WaitForSingleObject(pi.hProcess, INFINITE);
  enlng_wait_end();

  DWORD exit_code = 0;
  if (!GetExitCodeProcess(pi.hProcess, &exit_code))
    exit_code = 1;
  CloseHandle(pi.hThread);
  CloseHandle(pi.hProcess);
  CloseHandle(hOutRd);
  CloseHandle(hErrRd);

  if (out_pb.err || err_pb.err) {
    free(out_pb.buf);
    free(err_pb.buf);
    enlng_out_of_memory(4096u);
  }

  enlng_gc_hold++;
  EnlngVal out_str = enlng_make_string_len(out_pb.buf ? out_pb.buf : "", out_pb.len);
  EnlngVal err_str = enlng_make_string_len(err_pb.buf ? err_pb.buf : "", err_pb.len);
  free(out_pb.buf);
  free(err_pb.buf);
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "code", enlng_make_int((int64_t)(int32_t)exit_code));
  enlng_map_set(m, "stdout", out_str);
  enlng_map_set(m, "stderr", err_str);
  enlng_gc_hold--;
  return m;
#else
  int in_pipe[2] = {-1, -1};
  int out_pipe[2] = {-1, -1};
  int err_pipe[2] = {-1, -1};
  int exec_pipe[2] = {-1, -1};

  if (pipe(in_pipe) != 0 || pipe(out_pipe) != 0 ||
      pipe(err_pipe) != 0 || pipe(exec_pipe) != 0) {
    if (in_pipe[0] >= 0) { close(in_pipe[0]); close(in_pipe[1]); }
    if (out_pipe[0] >= 0) { close(out_pipe[0]); close(out_pipe[1]); }
    if (err_pipe[0] >= 0) { close(err_pipe[0]); close(err_pipe[1]); }
    if (exec_pipe[0] >= 0) { close(exec_pipe[0]); close(exec_pipe[1]); }
    enlng_throw("exec_process: failed to create pipes.");
  }
  (void)fcntl(exec_pipe[1], F_SETFD, FD_CLOEXEC);

  char **c_argv = (char **)malloc(sizeof(char *) * (size_t)(argv_list->count + 1));
  if (!c_argv) {
    close(in_pipe[0]); close(in_pipe[1]);
    close(out_pipe[0]); close(out_pipe[1]);
    close(err_pipe[0]); close(err_pipe[1]);
    close(exec_pipe[0]); close(exec_pipe[1]);
    enlng_out_of_memory(sizeof(char *) * (size_t)(argv_list->count + 1));
  }
  for (int i = 0; i < argv_list->count; i++)
    c_argv[i] = argv_list->items[i].as.s;
  c_argv[argv_list->count] = NULL;

  fflush(NULL);
  pid_t pid = fork();
  if (pid < 0) {
    free(c_argv);
    close(in_pipe[0]); close(in_pipe[1]);
    close(out_pipe[0]); close(out_pipe[1]);
    close(err_pipe[0]); close(err_pipe[1]);
    close(exec_pipe[0]); close(exec_pipe[1]);
    enlng_throw("exec_process: fork failed.");
  }

  if (pid == 0) {
    signal(SIGPIPE, SIG_DFL);
    while (dup2(in_pipe[0], STDIN_FILENO) < 0 && errno == EINTR) {}
    while (dup2(out_pipe[1], STDOUT_FILENO) < 0 && errno == EINTR) {}
    while (dup2(err_pipe[1], STDERR_FILENO) < 0 && errno == EINTR) {}
    close(in_pipe[0]); close(in_pipe[1]);
    close(out_pipe[0]); close(out_pipe[1]);
    close(err_pipe[0]); close(err_pipe[1]);
    close(exec_pipe[0]);
    execvp(c_argv[0], c_argv);
    int child_err = errno;
    ssize_t unused = write(exec_pipe[1], &child_err, sizeof(child_err));
    (void)unused;
    _exit(127);
  }

  free(c_argv);
  close(in_pipe[0]);
  close(out_pipe[1]);
  close(err_pipe[1]);
  close(exec_pipe[1]);

  int exec_errno = 0;
  ssize_t er = 0;
  do {
    er = read(exec_pipe[0], &exec_errno, sizeof(exec_errno));
  } while (er < 0 && errno == EINTR);
  close(exec_pipe[0]);

  if (er > 0) {
    int st = 0;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    close(in_pipe[1]);
    close(out_pipe[0]);
    close(err_pipe[0]);
    char msg[300];
    snprintf(msg, sizeof(msg), "exec_process: failed to launch '%s': %s.",
             argv_list->items[0].as.s, strerror(exec_errno));
    enlng_throw(msg);
  }

  int fl;
  if ((fl = fcntl(in_pipe[1], F_GETFL, 0)) >= 0)
    (void)fcntl(in_pipe[1], F_SETFL, fl | O_NONBLOCK);
  if ((fl = fcntl(out_pipe[0], F_GETFL, 0)) >= 0)
    (void)fcntl(out_pipe[0], F_SETFL, fl | O_NONBLOCK);
  if ((fl = fcntl(err_pipe[0], F_GETFL, 0)) >= 0)
    (void)fcntl(err_pipe[0], F_SETFL, fl | O_NONBLOCK);

  int in_fd = in_pipe[1];
  int out_fd = out_pipe[0];
  int err_fd = err_pipe[0];
  if (stdin_len == 0 || !stdin_ptr) {
    close(in_fd);
    in_fd = -1;
  }

  sigset_t sp_set, old_set;
  sigemptyset(&sp_set);
  sigaddset(&sp_set, SIGPIPE);
  pthread_sigmask(SIG_BLOCK, &sp_set, &old_set);

  char *out_buf = NULL, *err_buf = NULL;
  size_t out_len = 0, out_cap = 0;
  size_t err_len = 0, err_cap = 0;
  size_t written = 0;
  int oom = 0;

  enlng_wait_begin();
  while (in_fd >= 0 || out_fd >= 0 || err_fd >= 0) {
    struct pollfd pfds[3];
    nfds_t nfds = 0;
    int idx_in = -1, idx_out = -1, idx_err = -1;
    if (in_fd >= 0) {
      idx_in = (int)nfds;
      pfds[nfds].fd = in_fd;
      pfds[nfds].events = POLLOUT;
      pfds[nfds].revents = 0;
      nfds++;
    }
    if (out_fd >= 0) {
      idx_out = (int)nfds;
      pfds[nfds].fd = out_fd;
      pfds[nfds].events = POLLIN;
      pfds[nfds].revents = 0;
      nfds++;
    }
    if (err_fd >= 0) {
      idx_err = (int)nfds;
      pfds[nfds].fd = err_fd;
      pfds[nfds].events = POLLIN;
      pfds[nfds].revents = 0;
      nfds++;
    }
    int pr = poll(pfds, nfds, -1);
    if (pr < 0) {
      if (errno == EINTR)
        continue;
      break;
    }
    if (idx_in >= 0 && pfds[idx_in].revents != 0) {
      if (pfds[idx_in].revents & (POLLERR | POLLHUP | POLLNVAL)) {
        close(in_fd);
        in_fd = -1;
      } else if (pfds[idx_in].revents & POLLOUT) {
        while (written < stdin_len) {
          ssize_t w = write(in_fd, stdin_ptr + written, stdin_len - written);
          if (w > 0) {
            written += (size_t)w;
          } else if (w < 0 && errno == EINTR) {
            continue;
          } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
          } else {
            close(in_fd);
            in_fd = -1;
            break;
          }
        }
        if (in_fd >= 0 && written >= stdin_len) {
          close(in_fd);
          in_fd = -1;
        }
      }
    }
    if (idx_out >= 0 && pfds[idx_out].revents != 0) {
      bool eof = false;
      if (enlng_posix_append_pipe(out_fd, &out_buf, &out_len, &out_cap, &eof) != 0) {
        oom = 1;
        close(out_fd);
        out_fd = -1;
      } else if (eof || (pfds[idx_out].revents & (POLLHUP | POLLERR | POLLNVAL))) {
        if (!eof) {
          (void)enlng_posix_append_pipe(out_fd, &out_buf, &out_len, &out_cap, &eof);
        }
        close(out_fd);
        out_fd = -1;
      }
    }
    if (idx_err >= 0 && pfds[idx_err].revents != 0) {
      bool eof = false;
      if (enlng_posix_append_pipe(err_fd, &err_buf, &err_len, &err_cap, &eof) != 0) {
        oom = 1;
        close(err_fd);
        err_fd = -1;
      } else if (eof || (pfds[idx_err].revents & (POLLHUP | POLLERR | POLLNVAL))) {
        if (!eof) {
          (void)enlng_posix_append_pipe(err_fd, &err_buf, &err_len, &err_cap, &eof);
        }
        close(err_fd);
        err_fd = -1;
      }
    }
  }
  if (in_fd >= 0) close(in_fd);
  if (out_fd >= 0) close(out_fd);
  if (err_fd >= 0) close(err_fd);

  int st = 0;
  while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
  enlng_wait_end();

  sigset_t pending;
  sigemptyset(&pending);
  if (sigpending(&pending) == 0 && sigismember(&pending, SIGPIPE) &&
      !sigismember(&old_set, SIGPIPE)) {
    int sig = 0;
    (void)sigwait(&sp_set, &sig);
  }
  pthread_sigmask(SIG_SETMASK, &old_set, NULL);

  if (oom) {
    free(out_buf);
    free(err_buf);
    enlng_out_of_memory(4096u);
  }

  int code = WIFEXITED(st) ? WEXITSTATUS(st)
                           : (WIFSIGNALED(st) ? 128 + WTERMSIG(st) : -1);
  enlng_gc_hold++;
  EnlngVal out_str = enlng_make_string_len(out_buf ? out_buf : "", out_len);
  EnlngVal err_str = enlng_make_string_len(err_buf ? err_buf : "", err_len);
  free(out_buf);
  free(err_buf);
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "code", enlng_make_int((int64_t)code));
  enlng_map_set(m, "stdout", out_str);
  enlng_map_set(m, "stderr", err_str);
  enlng_gc_hold--;
  return m;
#endif
}

/* --- The web: http_get(url), http_post(url, body) ---
   These use the curl program, which comes with Windows 10 and later, macOS
   and most Linux systems. The result is {"status": 200, "body": "..."}. */
static inline void enlng_temp_path(char *out, size_t sz, const char *what) {
  static int counter = 0;
#ifdef _WIN32
  char dir[MAX_PATH];
  DWORD n = GetTempPathA(MAX_PATH, dir);
  if (n == 0 || n > MAX_PATH)
    strcpy(dir, ".\\");
  snprintf(out, sz, "%senlng_%lu_%d_%s", dir, (unsigned long)GetCurrentProcessId(),
           ++counter, what);
#else
  const char *dir = getenv("TMPDIR");
  snprintf(out, sz, "%s/enlng_%lu_%d_%s", dir && *dir ? dir : "/tmp",
           (unsigned long)getpid(), ++counter, what);
#endif
}

static inline char *enlng_slurp(const char *path) {
  FILE *f = fopen(path, "rb");
  if (!f)
    return NULL;
  fseek(f, 0, SEEK_END);
  long len = ftell(f);
  fseek(f, 0, SEEK_SET);
  char *buf = (char *)malloc((size_t)len + 1);
  size_t got = fread(buf, 1, (size_t)len, f);
  buf[got] = '\0';
  fclose(f);
  return buf;
}

static inline EnlngVal enlng_http(const char *fn, const char *url, EnlngVal *body) {
  for (const char *q = url; *q; q++)
    if (*q == '"' || *q == '\'' || *q == '\n' || *q == '\r' || *q == '`') {
      char msg[200];
      snprintf(msg, sizeof(msg), "'%s' was given an address with a character a web address cannot have.", fn);
      enlng_throw(msg);
    }
  if (strncmp(url, "http://", 7) != 0 && strncmp(url, "https://", 8) != 0) {
    char msg[200];
    snprintf(msg, sizeof(msg), "'%s' needs an address that starts with http:// or https://.", fn);
    enlng_throw(msg);
  }
  char out_path[600], err_path[600], in_path[600];
  enlng_temp_path(out_path, sizeof(out_path), "body");
  enlng_temp_path(err_path, sizeof(err_path), "err");
  in_path[0] = '\0';
  const char *ctype = "text/plain; charset=utf-8";
  if (body) {
    enlng_temp_path(in_path, sizeof(in_path), "send");
    EnlngVal send = *body;
    if (send.type == ENLNG_VAL_LIST || send.type == ENLNG_VAL_MAP) {
      send = enlng_builtin_to_json(send);
      ctype = "application/json";
    } else if (send.type != ENLNG_VAL_STRING) {
      send = enlng_builtin_to_text(send);
    }
    FILE *f = fopen(in_path, "wb");
    if (f) {
      fputs(send.as.s ? send.as.s : "", f);
      fclose(f);
    }
  }
  size_t k = strlen(url) + strlen(out_path) + strlen(err_path) + strlen(in_path) + 300;
  char *cmd = (char *)malloc(k);
  const char *q = "\"";
#ifndef _WIN32
  q = "'";
#endif
  if (body)
    snprintf(cmd, k, "%scurl -s -S -L --max-time 60 -o %s%s%s -w %%{http_code} "
             "-H %sContent-Type: %s%s --data-binary @%s%s%s %s%s%s 2>%s%s%s%s",
#ifdef _WIN32
             "\"",
#else
             "",
#endif
             q, out_path, q, q, ctype, q, q, in_path, q, q, url, q, q, err_path, q,
#ifdef _WIN32
             "\""
#else
             ""
#endif
    );
  else
    snprintf(cmd, k, "%scurl -s -S -L --max-time 60 -o %s%s%s -w %%{http_code} %s%s%s 2>%s%s%s%s",
#ifdef _WIN32
             "\"",
#else
             "",
#endif
             q, out_path, q, q, url, q, q, err_path, q,
#ifdef _WIN32
             "\""
#else
             ""
#endif
    );
  int code;
  fflush(stdout);
  EnlngVal status_text = enlng_run_shell(cmd, &code);
  free(cmd);
  char *resp = enlng_slurp(out_path);
  char *err = enlng_slurp(err_path);
  remove(out_path);
  remove(err_path);
  if (in_path[0])
    remove(in_path);
  int status = atoi(status_text.as.s ? status_text.as.s : "0");
  if (code != 0 || status == 0) {
    char msg[600];
    if (err)
      for (char *e = err; *e; e++)
        if (*e == '\n' || *e == '\r')
          *e = ' ';
    snprintf(msg, sizeof(msg), "Could not reach %.200s: %.300s", url,
             err && *err ? err : "the curl program did not run. Check that curl is installed.");
    free(resp);
    free(err);
    enlng_throw(msg);
  }
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "status", enlng_make_int(status));
  enlng_map_set(m, "body", enlng_make_string(resp ? resp : ""));
  free(resp);
  free(err);
  return m;
}

static inline EnlngVal enlng_builtin_http_get(EnlngVal url) {
  return enlng_http("http_get", enlng_need_text("http_get", url), NULL);
}

static inline EnlngVal enlng_builtin_http_post(EnlngVal url, EnlngVal body) {
  return enlng_http("http_post", enlng_need_text("http_post", url), &body);
}

/* characters in the first `bytes` bytes of s */
static inline int64_t enlng_u8_count_n(const char *s, size_t bytes) {
  int64_t n = 0;
  for (size_t i = 0; i < bytes && s[i]; i += (size_t)enlng_u8_clen((unsigned char)s[i]))
    n++;
  return n;
}

/* ======================================================================
   Everyday built-ins: text, math, bits, hashes, paths, tables, input
   ====================================================================== */

/* --- Random numbers: seeded from the clock unless random_seed(n) is used --- */
static int enlng_seeded = 0;
static inline void enlng_seed_once(void) {
  if (!enlng_seeded) {
    enlng_seeded = 1;
    srand((unsigned int)(time(NULL) * 2654435761u) ^ (unsigned int)clock());
  }
}

static inline EnlngVal enlng_builtin_random_seed(EnlngVal n) {
  enlng_seeded = 1;
  srand((unsigned int)enlng_need_whole("random_seed", n));
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_random_float(void) {
  enlng_seed_once();
  return enlng_make_float((double)rand() / ((double)RAND_MAX + 1.0));
}

/* --- Text (upper and lower change the letters A-Z only) --- */
static inline EnlngVal enlng_builtin_upper(EnlngVal t) {
  const char *s = enlng_need_text("upper", t);
  size_t n = strlen(s);
  char *r = (char *)malloc(n + 1);
  for (size_t i = 0; i <= n; i++)
    r[i] = (s[i] >= 'a' && s[i] <= 'z') ? (char)(s[i] - 32) : s[i];
  EnlngVal v = enlng_make_string(r);
  free(r);
  return v;
}

static inline EnlngVal enlng_builtin_lower(EnlngVal t) {
  const char *s = enlng_need_text("lower", t);
  size_t n = strlen(s);
  char *r = (char *)malloc(n + 1);
  for (size_t i = 0; i <= n; i++)
    r[i] = (s[i] >= 'A' && s[i] <= 'Z') ? (char)(s[i] + 32) : s[i];
  EnlngVal v = enlng_make_string(r);
  free(r);
  return v;
}

static inline EnlngVal enlng_builtin_starts_with(EnlngVal t, EnlngVal p) {
  const char *s = enlng_need_text("starts_with", t);
  const char *q = enlng_need_text("starts_with", p);
  return enlng_make_bool(strncmp(s, q, strlen(q)) == 0);
}

static inline EnlngVal enlng_builtin_ends_with(EnlngVal t, EnlngVal p) {
  const char *s = enlng_need_text("ends_with", t);
  const char *q = enlng_need_text("ends_with", p);
  size_t a = strlen(s), b = strlen(q);
  return enlng_make_bool(b <= a && strcmp(s + a - b, q) == 0);
}

/* Where text (or a list) first holds the piece: a position, or -1. */
static inline EnlngVal enlng_builtin_index_of(EnlngVal hay, EnlngVal piece) {
  if (hay.type == ENLNG_VAL_LIST && hay.as.l) {
    for (int i = 0; i < hay.as.l->count; i++)
      if (enlng_vals_equal(hay.as.l->items[i], piece))
        return enlng_make_int(i);
    return enlng_make_int(-1);
  }
  const char *s = enlng_need_text("index_of", hay);
  const char *q = enlng_need_text("index_of", piece);
  const char *at = strstr(s, q);
  if (!at)
    return enlng_make_int(-1);
  return enlng_make_int(enlng_u8_count_n(s, (size_t)(at - s)));
}

/* Every `old` in the text changed to `new`. */
static inline EnlngVal enlng_builtin_replace(EnlngVal t, EnlngVal o, EnlngVal w) {
  const char *s = enlng_need_text("replace", t);
  const char *old = enlng_need_text("replace", o);
  const char *with = enlng_need_text("replace", w);
  size_t ol = strlen(old);
  if (ol == 0)
    return t;
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");
  const char *p = s;
  const char *at;
  char *piece = NULL;
  while ((at = strstr(p, old)) != NULL) {
    size_t n = (size_t)(at - p);
    piece = (char *)realloc(piece, n + 1);
    memcpy(piece, p, n);
    piece[n] = '\0';
    enlng_buf_add(&b, piece);
    enlng_buf_add(&b, with);
    p = at + ol;
  }
  enlng_buf_add(&b, p);
  free(piece);
  EnlngVal r = enlng_make_string(b.s);
  free(b.s);
  return r;
}

static inline EnlngVal enlng_pad(const char *fn, EnlngVal t, EnlngVal width,
                                 EnlngVal fill, bool left) {
  const char *s = enlng_need_text(fn, t);
  int64_t w = enlng_need_whole(fn, width);
  const char *f = enlng_need_text(fn, fill);
  int64_t have = enlng_u8_count(s);
  if (!*f || have >= w)
    return t;
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");
  if (!left)
    enlng_buf_add(&b, s);
  int64_t fc = enlng_u8_count(f);
  for (int64_t i = 0; i < w - have; i++) {
    int k = enlng_u8_step(f + enlng_u8_off(f, (int)(i % fc)));
    char one[8];
    memcpy(one, f + enlng_u8_off(f, (int)(i % fc)), (size_t)k);
    one[k] = '\0';
    enlng_buf_add(&b, one);
  }
  if (left)
    enlng_buf_add(&b, s);
  EnlngVal r = enlng_make_string(b.s);
  free(b.s);
  return r;
}

static inline EnlngVal enlng_builtin_pad_left(EnlngVal t, EnlngVal w, EnlngVal f) {
  return enlng_pad("pad_left", t, w, f, true);
}
static inline EnlngVal enlng_builtin_pad_right(EnlngVal t, EnlngVal w, EnlngVal f) {
  return enlng_pad("pad_right", t, w, f, false);
}

static inline EnlngVal enlng_char_test(const char *fn, EnlngVal t, int kind) {
  const char *s = enlng_need_text(fn, t);
  if (!*s)
    return enlng_make_bool(false);
  for (; *s; s++) {
    unsigned char c = (unsigned char)*s;
    bool ok = kind == 0 ? isdigit(c) : kind == 1 ? (isalpha(c) || c >= 0x80)
                                                 : isspace(c);
    if (!ok)
      return enlng_make_bool(false);
  }
  return enlng_make_bool(true);
}
static inline EnlngVal enlng_builtin_is_digit(EnlngVal t) { return enlng_char_test("is_digit", t, 0); }
static inline EnlngVal enlng_builtin_is_letter(EnlngVal t) { return enlng_char_test("is_letter", t, 1); }
static inline EnlngVal enlng_builtin_is_space(EnlngVal t) { return enlng_char_test("is_space", t, 2); }

/* --- Copies: lists and maps are shared, so copy before changing a spare --- */
static inline EnlngVal enlng_copy_val(EnlngVal v, bool deep, int depth) {
  if (depth > 1000)
    enlng_throw("This value is nested too deeply to copy.");
  if (v.type == ENLNG_VAL_LIST && v.as.l) {
    EnlngList *l = enlng_list_create();
    for (int i = 0; i < v.as.l->count; i++)
      enlng_list_push(l, deep ? enlng_copy_val(v.as.l->items[i], true, depth + 1)
                              : v.as.l->items[i]);
    return enlng_make_list(l);
  }
  if (v.type == ENLNG_VAL_MAP && v.as.m) {
    EnlngVal m = enlng_make_map(enlng_map_create());
    for (int b = 0; b < v.as.m->capacity; b++) {
      EnlngMapEntry *e = &v.as.m->entries[b];
      if (e->state == ENLNG_MAP_OCCUPIED)
        enlng_map_set_len(m, enlng_entry_key(e), e->key_len,
                          deep ? enlng_copy_val(e->val, true, depth + 1) : e->val);
    }
    return m;
  }
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes) {
    EnlngBytes *src = v.as.bytes;
    EnlngBytes *c = enlng_bytes_create(src->len);
    if (src->len > 0 && src->data)
      memcpy(c->data, src->data, src->len);
    return enlng_make_bytes(c);
  }
  return v;
}
static inline EnlngVal enlng_builtin_copy(EnlngVal v) { return enlng_copy_val(v, false, 0); }
static inline EnlngVal enlng_builtin_deep_copy(EnlngVal v) { return enlng_copy_val(v, true, 0); }

/* A sorted copy; the list itself is not touched. */
static inline EnlngVal enlng_builtin_sorted(EnlngVal v) {
  enlng_need_list("sorted", v);
  EnlngVal c = enlng_copy_val(v, false, 0);
  enlng_list_sort(c, false);
  return c;
}

/* map[key], or the fallback when the key (or position) is missing. */
static inline EnlngVal enlng_builtin_get(EnlngVal c, EnlngVal key, EnlngVal fallback) {
  if (c.type == ENLNG_VAL_MAP && c.as.m) {
    char buf[64];
    const char *k = enlng_val_to_str_buf(key, buf, sizeof(buf));
    return enlng_map_has(c, k) ? enlng_map_get(c, k) : fallback;
  }
  if (c.type == ENLNG_VAL_LIST && c.as.l && key.type == ENLNG_VAL_INT) {
    int64_t i = key.as.i < 0 ? key.as.i + c.as.l->count : key.as.i;
    return i >= 0 && i < c.as.l->count ? c.as.l->items[i] : fallback;
  }
  char msg[200];
  snprintf(msg, sizeof(msg), "'get' needs a map or a list, but got %s.", enlng_kind(c));
  enlng_throw(msg);
  return fallback;
}

/* --- Math --- */
#define ENLNG_MATH1(nm, expr)                                                 \
  static inline EnlngVal enlng_builtin_##nm(EnlngVal v) {                     \
    double x = enlng_need_num(#nm, v);                                        \
    return enlng_make_float(expr);                                            \
  }
ENLNG_MATH1(sin, sin(x))
ENLNG_MATH1(cos, cos(x))
ENLNG_MATH1(tan, tan(x))
ENLNG_MATH1(asin, asin(x))
ENLNG_MATH1(acos, acos(x))
ENLNG_MATH1(atan, atan(x))
ENLNG_MATH1(sinh, sinh(x))
ENLNG_MATH1(cosh, cosh(x))
ENLNG_MATH1(tanh, tanh(x))
ENLNG_MATH1(exp, exp(x))
ENLNG_MATH1(log, log(x))
ENLNG_MATH1(log10, log10(x))
ENLNG_MATH1(log2, log2(x))
ENLNG_MATH1(cbrt, cbrt(x))
ENLNG_MATH1(degrees, x * 180.0 / 3.14159265358979323846)
ENLNG_MATH1(radians, x * 3.14159265358979323846 / 180.0)

static inline EnlngVal enlng_builtin_atan2(EnlngVal y, EnlngVal x) {
  return enlng_make_float(atan2(enlng_need_num("atan2", y), enlng_need_num("atan2", x)));
}
static inline EnlngVal enlng_builtin_hypot(EnlngVal a, EnlngVal b) {
  return enlng_make_float(hypot(enlng_need_num("hypot", a), enlng_need_num("hypot", b)));
}
static inline EnlngVal enlng_builtin_trunc(EnlngVal v) {
  return enlng_make_int((int64_t)trunc(enlng_need_num("trunc", v)));
}
static inline EnlngVal enlng_builtin_sign(EnlngVal v) {
  double x = enlng_need_num("sign", v);
  return enlng_make_int(x > 0 ? 1 : x < 0 ? -1 : 0);
}
static inline EnlngVal enlng_builtin_is_nan(EnlngVal v) {
  double x = enlng_need_num("is_nan", v);
  return enlng_make_bool(x != x);
}
/* round_to(2.567, 2) is 2.57 */
static inline EnlngVal enlng_builtin_round_to(EnlngVal v, EnlngVal digits) {
  double x = enlng_need_num("round_to", v);
  int64_t d = enlng_need_whole("round_to", digits);
  if (d < 0 || d > 15)
    enlng_throw("'round_to' needs a number of digits from 0 to 15.");
  double m = pow(10.0, (double)d);
  return enlng_make_float(round(x * m) / m);
}
static inline EnlngVal enlng_builtin_clamp(EnlngVal v, EnlngVal lo, EnlngVal hi) {
  double x = enlng_need_num("clamp", v), l = enlng_need_num("clamp", lo),
         h = enlng_need_num("clamp", hi);
  if (l > h)
    enlng_throw("'clamp' needs the low limit to be at most the high limit.");
  if (v.type == ENLNG_VAL_INT && lo.type == ENLNG_VAL_INT && hi.type == ENLNG_VAL_INT)
    return enlng_make_int(v.as.i < lo.as.i ? lo.as.i : v.as.i > hi.as.i ? hi.as.i : v.as.i);
  return enlng_make_float(x < l ? l : x > h ? h : x);
}
static inline EnlngVal enlng_builtin_gcd(EnlngVal a, EnlngVal b) {
  int64_t x = enlng_need_whole("gcd", a), y = enlng_need_whole("gcd", b);
  if (x == INT64_MIN || y == INT64_MIN)
    enlng_int_overflow("gcd of", x, y);
  x = x < 0 ? -x : x;
  y = y < 0 ? -y : y;
  while (y) {
    int64_t t = x % y;
    x = y;
    y = t;
  }
  return enlng_make_int(x);
}
static inline EnlngVal enlng_builtin_lcm(EnlngVal a, EnlngVal b) {
  int64_t x = enlng_need_whole("lcm", a), y = enlng_need_whole("lcm", b);
  if (x == 0 || y == 0)
    return enlng_make_int(0);
  int64_t g = enlng_builtin_gcd(a, b).as.i, r;
  if (__builtin_mul_overflow(x / g, y, &r))
    enlng_int_overflow("lcm of", x, y);
  return enlng_make_int(r < 0 ? -r : r);
}

/* --- Bits --- */
static inline EnlngVal enlng_builtin_bit_and(EnlngVal a, EnlngVal b) {
  return enlng_make_int(enlng_need_whole("bit_and", a) & enlng_need_whole("bit_and", b));
}
static inline EnlngVal enlng_builtin_bit_or(EnlngVal a, EnlngVal b) {
  return enlng_make_int(enlng_need_whole("bit_or", a) | enlng_need_whole("bit_or", b));
}
static inline EnlngVal enlng_builtin_bit_xor(EnlngVal a, EnlngVal b) {
  return enlng_make_int(enlng_need_whole("bit_xor", a) ^ enlng_need_whole("bit_xor", b));
}
static inline EnlngVal enlng_builtin_bit_not(EnlngVal a) {
  return enlng_make_int(~enlng_need_whole("bit_not", a));
}
static inline EnlngVal enlng_builtin_shift_left(EnlngVal a, EnlngVal n) {
  int64_t x = enlng_need_whole("shift_left", a), k = enlng_need_whole("shift_left", n);
  if (k < 0 || k > 62)
    enlng_throw("'shift_left' needs a shift from 0 to 62.");
  if (x < 0 || (x != 0 && x > (INT64_MAX >> k)))
    enlng_int_overflow("shifted left by", x, k);
  return enlng_make_int(x << k);
}
static inline EnlngVal enlng_builtin_shift_right(EnlngVal a, EnlngVal n) {
  int64_t x = enlng_need_whole("shift_right", a), k = enlng_need_whole("shift_right", n);
  if (k < 0 || k > 62)
    enlng_throw("'shift_right' needs a shift from 0 to 62.");
  return enlng_make_int(x >> k);
}

/* --- SHA-256, base64 and hex --- */
typedef struct {
  uint32_t h[8];
  uint64_t bits;
  unsigned char buf[64];
  size_t n;
} EnlngSha;

static const uint32_t enlng_sha_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4,
    0xab1c5ed5, 0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe,
    0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f,
    0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7,
    0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc,
    0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b,
    0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116,
    0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
    0xc67178f2};

#define ENLNG_ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static inline void enlng_sha_block(EnlngSha *s, const unsigned char *p) {
  uint32_t w[64];
  for (int i = 0; i < 16; i++)
    w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
           ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
  for (int i = 16; i < 64; i++) {
    uint32_t s0 = ENLNG_ROR(w[i - 15], 7) ^ ENLNG_ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
    uint32_t s1 = ENLNG_ROR(w[i - 2], 17) ^ ENLNG_ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4],
           f = s->h[5], g = s->h[6], h = s->h[7];
  for (int i = 0; i < 64; i++) {
    uint32_t t1 = h + (ENLNG_ROR(e, 6) ^ ENLNG_ROR(e, 11) ^ ENLNG_ROR(e, 25)) +
                  ((e & f) ^ (~e & g)) + enlng_sha_k[i] + w[i];
    uint32_t t2 = (ENLNG_ROR(a, 2) ^ ENLNG_ROR(a, 13) ^ ENLNG_ROR(a, 22)) +
                  ((a & b) ^ (a & c) ^ (b & c));
    h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
  }
  s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
  s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static inline void enlng_zeroize(void *ptr, size_t len) {
  volatile uint8_t *p = (volatile uint8_t *)ptr;
  while (len-- > 0)
    *p++ = 0;
}

static inline void enlng_as_byte_slice(const char *fn, EnlngVal v,
                                       const uint8_t **ptr, size_t *len) {
  if (v.type == ENLNG_VAL_STRING && v.as.s) {
    *ptr = (const uint8_t *)v.as.s;
    *len = enlng_str_val_len(v);
    return;
  }
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes) {
    *ptr = v.as.bytes->data;
    *len = v.as.bytes->len;
    return;
  }
  char msg[200];
  snprintf(msg, sizeof(msg), "'%s' needs text or bytes, but got %s.",
           fn, enlng_kind(v));
  enlng_throw(msg);
}

static inline EnlngVal enlng_hex_lower(const uint8_t *in, size_t len) {
  static const char hex[] = "0123456789abcdef";
  if (len == 0)
    return enlng_make_string("");
  EnlngVal out = enlng_alloc_string(len * 2u);
  for (size_t i = 0; i < len; i++) {
    uint8_t b = in[i];
    out.as.s[i * 2u] = hex[(b >> 4) & 0x0Fu];
    out.as.s[i * 2u + 1u] = hex[b & 0x0Fu];
  }
  return out;
}

static inline void enlng_sha_init(EnlngSha *s) {
  static const uint32_t init[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u,
                                   0xa54ff53au, 0x510e527fu, 0x9b05688cu,
                                   0x1f83d9abu, 0x5be0cd19u};
  memcpy(s->h, init, sizeof(init));
  s->bits = 0;
  s->n = 0;
}

static inline void enlng_sha_update(EnlngSha *s, const uint8_t *data, size_t len) {
  if (len == 0 || !data)
    return;
  s->bits += (uint64_t)len * 8u;
  size_t off = 0;
  if (s->n > 0) {
    size_t take = 64u - s->n;
    if (take > len)
      take = len;
    memcpy(s->buf + s->n, data, take);
    s->n += take;
    off += take;
    if (s->n == 64u) {
      enlng_sha_block(s, s->buf);
      s->n = 0;
    }
  }
  while (off + 64u <= len) {
    enlng_sha_block(s, (const unsigned char *)(data + off));
    off += 64u;
  }
  if (off < len) {
    size_t rem = len - off;
    memcpy(s->buf, data + off, rem);
    s->n = rem;
  }
}

static inline void enlng_sha_final(EnlngSha *s, uint8_t out[32]) {
  s->buf[s->n++] = 0x80u;
  if (s->n > 56u) {
    if (s->n < 64u)
      memset(s->buf + s->n, 0, 64u - s->n);
    enlng_sha_block(s, s->buf);
    s->n = 0;
  }
  if (s->n < 56u)
    memset(s->buf + s->n, 0, 56u - s->n);
  for (int k = 0; k < 8; k++)
    s->buf[63 - k] = (unsigned char)(s->bits >> (8 * k));
  enlng_sha_block(s, s->buf);
  for (int k = 0; k < 8; k++) {
    out[k * 4 + 0] = (uint8_t)(s->h[k] >> 24);
    out[k * 4 + 1] = (uint8_t)(s->h[k] >> 16);
    out[k * 4 + 2] = (uint8_t)(s->h[k] >> 8);
    out[k * 4 + 3] = (uint8_t)(s->h[k]);
  }
  enlng_zeroize(s, sizeof(*s));
}

static inline void enlng_sha256_raw(const uint8_t *data, size_t len, uint8_t out[32]) {
  EnlngSha s;
  enlng_sha_init(&s);
  enlng_sha_update(&s, data, len);
  enlng_sha_final(&s, out);
}

static inline void enlng_hmac_sha256_prep(const uint8_t *key, size_t klen,
                                          EnlngSha *ipad_ctx, EnlngSha *opad_ctx) {
  uint8_t kbuf[64];
  uint8_t pad[64];
  memset(kbuf, 0, sizeof(kbuf));
  if (klen > 64u) {
    enlng_sha256_raw(key, klen, kbuf);
  } else if (klen > 0 && key) {
    memcpy(kbuf, key, klen);
  }
  for (size_t i = 0; i < 64u; i++)
    pad[i] = (uint8_t)(kbuf[i] ^ 0x36u);
  enlng_sha_init(ipad_ctx);
  enlng_sha_update(ipad_ctx, pad, 64u);
  for (size_t i = 0; i < 64u; i++)
    pad[i] = (uint8_t)(kbuf[i] ^ 0x5cu);
  enlng_sha_init(opad_ctx);
  enlng_sha_update(opad_ctx, pad, 64u);
  enlng_zeroize(kbuf, sizeof(kbuf));
  enlng_zeroize(pad, sizeof(pad));
}

static inline void enlng_hmac_sha256_raw(const uint8_t *key, size_t klen,
                                         const uint8_t *msg, size_t mlen,
                                         uint8_t out[32]) {
  EnlngSha ictx, octx;
  uint8_t inner[32];
  enlng_hmac_sha256_prep(key, klen, &ictx, &octx);
  enlng_sha_update(&ictx, msg, mlen);
  enlng_sha_final(&ictx, inner);
  enlng_sha_update(&octx, inner, 32u);
  enlng_sha_final(&octx, out);
  enlng_zeroize(inner, sizeof(inner));
}

static inline EnlngVal enlng_builtin_sha256(EnlngVal input) {
  const uint8_t *m = NULL;
  size_t len = 0;
  enlng_as_byte_slice("sha256", input, &m, &len);
  uint8_t digest[32];
  enlng_sha256_raw(m, len, digest);
  return enlng_hex_lower(digest, 32u);
}

static inline EnlngVal enlng_builtin_random_bytes(EnlngVal n_val) {
  int64_t n = enlng_need_whole("random_bytes", n_val);
  if (n < 0 || (uint64_t)n > (uint64_t)(16u * 1024u * 1024u))
    enlng_throw("random_bytes: length must be between 0 and 16777216.");
  if (n == 0)
    return enlng_make_bytes(enlng_bytes_create(0));
  EnlngBytes *out = enlng_bytes_create((size_t)n);
#if defined(_WIN32)
  typedef LONG (WINAPI *EnlngBCryptGenRandomFn)(void *, unsigned char *,
                                                unsigned long, unsigned long);
  typedef BOOLEAN (WINAPI *EnlngRtlGenRandomFn)(void *, unsigned long);
  static EnlngBCryptGenRandomFn fn_bcrypt = NULL;
  static EnlngRtlGenRandomFn fn_rtl = NULL;
  static int rng_init = 0;
  if (!rng_init) {
    HMODULE hb = GetModuleHandleA("bcrypt.dll");
    if (!hb)
      hb = LoadLibraryA("bcrypt.dll");
    if (hb) {
      union { FARPROC fp; EnlngBCryptGenRandomFn fn; } u;
      u.fp = GetProcAddress(hb, "BCryptGenRandom");
      fn_bcrypt = u.fn;
    }
    if (!fn_bcrypt) {
      HMODULE ha = GetModuleHandleA("advapi32.dll");
      if (!ha)
        ha = LoadLibraryA("advapi32.dll");
      if (ha) {
        union { FARPROC fp; EnlngRtlGenRandomFn fn; } u;
        u.fp = GetProcAddress(ha, "SystemFunction036");
        fn_rtl = u.fn;
      }
    }
    rng_init = 1;
  }
  bool ok = false;
  if (fn_bcrypt) {
    ok = fn_bcrypt(NULL, (unsigned char *)out->data, (unsigned long)n, 0x00000002u) == 0;
  } else if (fn_rtl) {
    ok = fn_rtl(out->data, (unsigned long)n) != 0;
  }
  if (!ok)
    enlng_throw("random_bytes: OS cryptographic RNG failed.");
#elif defined(__EMSCRIPTEN__)
  size_t off = 0;
  while (off < (size_t)n) {
    size_t chunk = (size_t)n - off;
    if (chunk > 256u)
      chunk = 256u;
    if (getentropy(out->data + off, chunk) != 0)
      enlng_throw("random_bytes: cryptographic RNG unavailable.");
    off += chunk;
  }
#else
  size_t off = 0;
#if defined(__linux__) && defined(SYS_getrandom)
  int use_urandom = 0;
  while (off < (size_t)n) {
    long r = syscall(SYS_getrandom, out->data + off, (size_t)n - off, 0u);
    if (r > 0) {
      off += (size_t)r;
    } else if (r < 0 && errno == EINTR) {
      continue;
    } else if (r < 0 && errno == ENOSYS) {
      use_urandom = 1;
      break;
    } else {
      enlng_throw("random_bytes: getrandom failed.");
    }
  }
  if (use_urandom) {
#endif
    int fd = open("/dev/urandom", O_RDONLY);
    if (fd < 0)
      enlng_throw("random_bytes: could not open /dev/urandom.");
    while (off < (size_t)n) {
      ssize_t r = read(fd, out->data + off, (size_t)n - off);
      if (r > 0) {
        off += (size_t)r;
      } else if (r < 0 && errno == EINTR) {
        continue;
      } else {
        close(fd);
        enlng_throw("random_bytes: failed reading /dev/urandom.");
      }
    }
    close(fd);
#if defined(__linux__) && defined(SYS_getrandom)
  }
#endif
#endif
  return enlng_make_bytes(out);
}

static inline EnlngVal enlng_builtin_hmac_sha256(EnlngVal key_val, EnlngVal msg_val) {
  const uint8_t *key = NULL, *msg = NULL;
  size_t klen = 0, mlen = 0;
  enlng_as_byte_slice("hmac_sha256", key_val, &key, &klen);
  enlng_as_byte_slice("hmac_sha256", msg_val, &msg, &mlen);
  uint8_t mac[32];
  enlng_hmac_sha256_raw(key, klen, msg, mlen, mac);
  EnlngVal res = enlng_hex_lower(mac, 32u);
  enlng_zeroize(mac, sizeof(mac));
  return res;
}

static inline EnlngVal enlng_builtin_pbkdf2_sha256(EnlngVal pass_val,
                                                   EnlngVal salt_val,
                                                   EnlngVal iter_val,
                                                   EnlngVal dklen_val) {
  const uint8_t *pass = NULL, *salt = NULL;
  size_t pass_len = 0, salt_len = 0;
  enlng_as_byte_slice("pbkdf2_sha256", pass_val, &pass, &pass_len);
  enlng_as_byte_slice("pbkdf2_sha256", salt_val, &salt, &salt_len);
  int64_t iters = enlng_need_whole("pbkdf2_sha256", iter_val);
  int64_t dk_len_i = enlng_need_whole("pbkdf2_sha256", dklen_val);
  if (iters < 1 || iters > 10000000)
    enlng_throw("pbkdf2_sha256: iterations must be between 1 and 10000000.");
  if (dk_len_i < 1 || dk_len_i > 65536)
    enlng_throw("pbkdf2_sha256: dk_len must be between 1 and 65536.");
  size_t dk_len = (size_t)dk_len_i;
  uint8_t *dk = (uint8_t *)malloc(dk_len);
  if (!dk)
    enlng_out_of_memory(dk_len);
  EnlngSha ictx_base, octx_base;
  enlng_hmac_sha256_prep(pass, pass_len, &ictx_base, &octx_base);
  size_t blocks = (dk_len + 31u) / 32u;
  size_t pos = 0;
  for (size_t blk = 1; blk <= blocks; blk++) {
    uint8_t ctr[4];
    ctr[0] = (uint8_t)((blk >> 24) & 0xFFu);
    ctr[1] = (uint8_t)((blk >> 16) & 0xFFu);
    ctr[2] = (uint8_t)((blk >> 8) & 0xFFu);
    ctr[3] = (uint8_t)(blk & 0xFFu);
    uint8_t u[32], t[32], inner[32];
    EnlngSha ictx = ictx_base;
    EnlngSha octx = octx_base;
    if (salt_len > 0 && salt)
      enlng_sha_update(&ictx, salt, salt_len);
    enlng_sha_update(&ictx, ctr, 4u);
    enlng_sha_final(&ictx, inner);
    enlng_sha_update(&octx, inner, 32u);
    enlng_sha_final(&octx, u);
    memcpy(t, u, 32u);
    for (int64_t j = 1; j < iters; j++) {
      ictx = ictx_base;
      octx = octx_base;
      enlng_sha_update(&ictx, u, 32u);
      enlng_sha_final(&ictx, inner);
      enlng_sha_update(&octx, inner, 32u);
      enlng_sha_final(&octx, u);
      for (size_t k = 0; k < 32u; k++)
        t[k] ^= u[k];
    }
    size_t take = dk_len - pos;
    if (take > 32u)
      take = 32u;
    memcpy(dk + pos, t, take);
    pos += take;
    enlng_zeroize(u, sizeof(u));
    enlng_zeroize(t, sizeof(t));
    enlng_zeroize(inner, sizeof(inner));
  }
  enlng_zeroize(&ictx_base, sizeof(ictx_base));
  enlng_zeroize(&octx_base, sizeof(octx_base));
  EnlngVal res = enlng_hex_lower(dk, dk_len);
  enlng_zeroize(dk, dk_len);
  free(dk);
  return res;
}

static inline EnlngVal enlng_builtin_secure_equal(EnlngVal a_val, EnlngVal b_val) {
  const uint8_t *pa = NULL, *pb = NULL;
  size_t la = 0, lb = 0;
  enlng_as_byte_slice("secure_equal", a_val, &pa, &la);
  enlng_as_byte_slice("secure_equal", b_val, &pb, &lb);
  if (a_val.type != b_val.type)
    return enlng_make_bool(false);
  size_t n = la > lb ? la : lb;
  volatile uint8_t diff = (uint8_t)(la != lb ? 1u : 0u);
  for (size_t i = 0; i < n; i++) {
    uint8_t ca = (i < la && pa) ? pa[i] : 0u;
    uint8_t cb = (i < lb && pb) ? pb[i] : 0u;
    diff |= (uint8_t)(ca ^ cb);
  }
  return enlng_make_bool(diff == 0);
}

/* --- Shared CRC-32 (IEEE 802.3 / RFC 1952 / PKZIP, poly 0xEDB88320) --- */
#ifndef ENLNG_CRC32_RAW_DEFINED
#define ENLNG_CRC32_RAW_DEFINED
static inline uint32_t enlng_crc32_raw(const uint8_t *p, size_t len) {
  static const uint32_t tbl[256] = {
    0x00000000u, 0x77073096u, 0xee0e612cu, 0x990951bau, 0x076dc419u, 0x706af48fu, 0xe963a535u, 0x9e6495a3u,
    0x0edb8832u, 0x79dcb8a4u, 0xe0d5e91eu, 0x97d2d988u, 0x09b64c2bu, 0x7eb17cbdu, 0xe7b82d07u, 0x90bf1d91u,
    0x1db71064u, 0x6ab020f2u, 0xf3b97148u, 0x84be41deu, 0x1adad47du, 0x6ddde4ebu, 0xf4d4b551u, 0x83d385c7u,
    0x136c9856u, 0x646ba8c0u, 0xfd62f97au, 0x8a65c9ecu, 0x14015c4fu, 0x63066cd9u, 0xfa0f3d63u, 0x8d080df5u,
    0x3b6e20c8u, 0x4c69105eu, 0xd56041e4u, 0xa2677172u, 0x3c03e4d1u, 0x4b04d447u, 0xd20d85fdu, 0xa50ab56bu,
    0x35b5a8fau, 0x42b2986cu, 0xdbbbc9d6u, 0xacbcf940u, 0x32d86ce3u, 0x45df5c75u, 0xdcd60dcfu, 0xabd13d59u,
    0x26d930acu, 0x51de003au, 0xc8d75180u, 0xbfd06116u, 0x21b4f4b5u, 0x56b3c423u, 0xcfba9599u, 0xb8bda50fu,
    0x2802b89eu, 0x5f058808u, 0xc60cd9b2u, 0xb10be924u, 0x2f6f7c87u, 0x58684c11u, 0xc1611dabu, 0xb6662d3du,
    0x76dc4190u, 0x01db7106u, 0x98d220bcu, 0xefd5102au, 0x71b18589u, 0x06b6b51fu, 0x9fbfe4a5u, 0xe8b8d433u,
    0x7807c9a2u, 0x0f00f934u, 0x9609a88eu, 0xe10e9818u, 0x7f6a0dbbu, 0x086d3d2du, 0x91646c97u, 0xe6635c01u,
    0x6b6b51f4u, 0x1c6c6162u, 0x856530d8u, 0xf262004eu, 0x6c0695edu, 0x1b01a57bu, 0x8208f4c1u, 0xf50fc457u,
    0x65b0d9c6u, 0x12b7e950u, 0x8bbeb8eau, 0xfcb9887cu, 0x62dd1ddfu, 0x15da2d49u, 0x8cd37cf3u, 0xfbd44c65u,
    0x4db26158u, 0x3ab551ceu, 0xa3bc0074u, 0xd4bb30e2u, 0x4adfa541u, 0x3dd895d7u, 0xa4d1c46du, 0xd3d6f4fbu,
    0x4369e96au, 0x346ed9fcu, 0xad678846u, 0xda60b8d0u, 0x44042d73u, 0x33031de5u, 0xaa0a4c5fu, 0xdd0d7cc9u,
    0x5005713cu, 0x270241aau, 0xbe0b1010u, 0xc90c2086u, 0x5768b525u, 0x206f85b3u, 0xb966d409u, 0xce61e49fu,
    0x5edef90eu, 0x29d9c998u, 0xb0d09822u, 0xc7d7a8b4u, 0x59b33d17u, 0x2eb40d81u, 0xb7bd5c3bu, 0xc0ba6cadu,
    0xedb88320u, 0x9abfb3b6u, 0x03b6e20cu, 0x74b1d29au, 0xead54739u, 0x9dd277afu, 0x04db2615u, 0x73dc1683u,
    0xe3630b12u, 0x94643b84u, 0x0d6d6a3eu, 0x7a6a5aa8u, 0xe40ecf0bu, 0x9309ff9du, 0x0a00ae27u, 0x7d079eb1u,
    0xf00f9344u, 0x8708a3d2u, 0x1e01f268u, 0x6906c2feu, 0xf762575du, 0x806567cbu, 0x196c3671u, 0x6e6b06e7u,
    0xfed41b76u, 0x89d32be0u, 0x10da7a5au, 0x67dd4accu, 0xf9b9df6fu, 0x8ebeeff9u, 0x17b7be43u, 0x60b08ed5u,
    0xd6d6a3e8u, 0xa1d1937eu, 0x38d8c2c4u, 0x4fdff252u, 0xd1bb67f1u, 0xa6bc5767u, 0x3fb506ddu, 0x48b2364bu,
    0xd80d2bdau, 0xaf0a1b4cu, 0x36034af6u, 0x41047a60u, 0xdf60efc3u, 0xa867df55u, 0x316e8eefu, 0x4669be79u,
    0xcb61b38cu, 0xbc66831au, 0x256fd2a0u, 0x5268e236u, 0xcc0c7795u, 0xbb0b4703u, 0x220216b9u, 0x5505262fu,
    0xc5ba3bbeu, 0xb2bd0b28u, 0x2bb45a92u, 0x5cb36a04u, 0xc2d7ffa7u, 0xb5d0cf31u, 0x2cd99e8bu, 0x5bdeae1du,
    0x9b64c2b0u, 0xec63f226u, 0x756aa39cu, 0x026d930au, 0x9c0906a9u, 0xeb0e363fu, 0x72076785u, 0x05005713u,
    0x95bf4a82u, 0xe2b87a14u, 0x7bb12baeu, 0x0cb61b38u, 0x92d28e9bu, 0xe5d5be0du, 0x7cdcefb7u, 0x0bdbdf21u,
    0x86d3d2d4u, 0xf1d4e242u, 0x68ddb3f8u, 0x1fda836eu, 0x81be16cdu, 0xf6b9265bu, 0x6fb077e1u, 0x18b74777u,
    0x88085ae6u, 0xff0f6a70u, 0x66063bcau, 0x11010b5cu, 0x8f659effu, 0xf862ae69u, 0x616bffd3u, 0x166ccf45u,
    0xa00ae278u, 0xd70dd2eeu, 0x4e048354u, 0x3903b3c2u, 0xa7672661u, 0xd06016f7u, 0x4969474du, 0x3e6e77dbu,
    0xaed16a4au, 0xd9d65adcu, 0x40df0b66u, 0x37d83bf0u, 0xa9bcae53u, 0xdebb9ec5u, 0x47b2cf7fu, 0x30b5ffe9u,
    0xbdbdf21cu, 0xcabac28au, 0x53b39330u, 0x24b4a3a6u, 0xbad03605u, 0xcdd70693u, 0x54de5729u, 0x23d967bfu,
    0xb3667a2eu, 0xc4614ab8u, 0x5d681b02u, 0x2a6f2b94u, 0xb40bbe37u, 0xc30c8ea1u, 0x5a05df1bu, 0x2d02ef8du
  };
  uint32_t crc = 0xFFFFFFFFu;
  if (p) {
    for (size_t i = 0; i < len; i++) {
      crc = (crc >> 8) ^ tbl[(crc ^ p[i]) & 0xFFu];
    }
  }
  return crc ^ 0xFFFFFFFFu;
}
#endif

static inline EnlngVal enlng_builtin_crc32(EnlngVal data_val) {
  const uint8_t *p = NULL;
  size_t len = 0;
  enlng_as_byte_slice("crc32", data_val, &p, &len);
  return enlng_make_int((int64_t)enlng_crc32_raw(p, len));
}

#ifndef ENLNG_WAVE1_CRYPTO_V2_INC
#define ENLNG_WAVE1_CRYPTO_V2_INC

#define ENLNG_C2_ROTR64(x, n) (((x) >> (n)) | ((x) << (64u - (n))))
#define ENLNG_C2_ROTL32(x, n) (((x) << (n)) | ((x) >> (32u - (n))))

static inline uint32_t enlng_c2_load32_be(const uint8_t *p) {
  return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
         ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static inline void enlng_c2_store32_be(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)(v >> 24);
  p[1] = (uint8_t)(v >> 16);
  p[2] = (uint8_t)(v >> 8);
  p[3] = (uint8_t)v;
}

static inline uint32_t enlng_c2_load32_le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void enlng_c2_store32_le(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
}

static inline uint64_t enlng_c2_load64_be(const uint8_t *p) {
  return ((uint64_t)p[0] << 56) | ((uint64_t)p[1] << 48) |
         ((uint64_t)p[2] << 40) | ((uint64_t)p[3] << 32) |
         ((uint64_t)p[4] << 24) | ((uint64_t)p[5] << 16) |
         ((uint64_t)p[6] << 8) | (uint64_t)p[7];
}

static inline void enlng_c2_store64_be(uint8_t *p, uint64_t v) {
  p[0] = (uint8_t)(v >> 56);
  p[1] = (uint8_t)(v >> 48);
  p[2] = (uint8_t)(v >> 40);
  p[3] = (uint8_t)(v >> 32);
  p[4] = (uint8_t)(v >> 24);
  p[5] = (uint8_t)(v >> 16);
  p[6] = (uint8_t)(v >> 8);
  p[7] = (uint8_t)v;
}

static inline uint64_t enlng_c2_load64_le(const uint8_t *p) {
  return (uint64_t)p[0] | ((uint64_t)p[1] << 8) |
         ((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24) |
         ((uint64_t)p[4] << 32) | ((uint64_t)p[5] << 40) |
         ((uint64_t)p[6] << 48) | ((uint64_t)p[7] << 56);
}

static inline void enlng_c2_store64_le(uint8_t *p, uint64_t v) {
  p[0] = (uint8_t)v;
  p[1] = (uint8_t)(v >> 8);
  p[2] = (uint8_t)(v >> 16);
  p[3] = (uint8_t)(v >> 24);
  p[4] = (uint8_t)(v >> 32);
  p[5] = (uint8_t)(v >> 40);
  p[6] = (uint8_t)(v >> 48);
  p[7] = (uint8_t)(v >> 56);
}

static inline int enlng_c2_ct_equal(const uint8_t *a, const uint8_t *b, size_t len) {
  volatile uint8_t diff = 0;
  for (size_t i = 0; i < len; i++)
    diff |= (uint8_t)(a[i] ^ b[i]);
  return diff == 0;
}

/* ==================== 1. SHA-512 (FIPS 180-4) ==================== */
typedef struct {
  uint64_t h[8];
  uint64_t len_lo;
  uint64_t len_hi;
  uint8_t buf[128];
  size_t n;
} EnlngSha512;

static inline void enlng_sha512_block(EnlngSha512 *s, const uint8_t *p) {
  static const uint64_t k[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL, 0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL, 0x12835b0145706fbeULL, 0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL, 0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL, 0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL, 0x06ca6351e003826fULL, 0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL, 0x53380d139d95b3dfULL,
    0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL, 0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL, 0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL, 0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL,
    0xca273eceea26619cULL, 0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL, 0x113f9804bef90daeULL, 0x1b710b35131c471bULL,
    0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL, 0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL
  };
  uint64_t w[80];
  for (int i = 0; i < 16; i++)
    w[i] = enlng_c2_load64_be(p + i * 8);
  for (int i = 16; i < 80; i++) {
    uint64_t s0 = ENLNG_C2_ROTR64(w[i - 15], 1) ^ ENLNG_C2_ROTR64(w[i - 15], 8) ^ (w[i - 15] >> 7);
    uint64_t s1 = ENLNG_C2_ROTR64(w[i - 2], 19) ^ ENLNG_C2_ROTR64(w[i - 2], 61) ^ (w[i - 2] >> 6);
    w[i] = w[i - 16] + s0 + w[i - 7] + s1;
  }
  uint64_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3];
  uint64_t e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
  for (int i = 0; i < 80; i++) {
    uint64_t S1 = ENLNG_C2_ROTR64(e, 14) ^ ENLNG_C2_ROTR64(e, 18) ^ ENLNG_C2_ROTR64(e, 41);
    uint64_t ch = (e & f) ^ (~e & g);
    uint64_t t1 = h + S1 + ch + k[i] + w[i];
    uint64_t S0 = ENLNG_C2_ROTR64(a, 28) ^ ENLNG_C2_ROTR64(a, 34) ^ ENLNG_C2_ROTR64(a, 39);
    uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
    uint64_t t2 = S0 + maj;
    h = g; g = f; f = e; e = d + t1;
    d = c; c = b; b = a; a = t1 + t2;
  }
  s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
  s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
  enlng_zeroize(w, sizeof(w));
}

static inline void enlng_sha512_init(EnlngSha512 *s) {
  static const uint64_t init[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
  };
  memcpy(s->h, init, sizeof(init));
  s->len_lo = 0;
  s->len_hi = 0;
  s->n = 0;
}

static inline void enlng_sha512_update(EnlngSha512 *s, const uint8_t *data, size_t len) {
  if (len == 0 || !data)
    return;
  uint64_t add = (uint64_t)len;
  uint64_t old_lo = s->len_lo;
  s->len_lo += add;
  if (s->len_lo < old_lo)
    s->len_hi++;
  size_t off = 0;
  if (s->n > 0) {
    size_t take = 128u - s->n;
    if (take > len)
      take = len;
    memcpy(s->buf + s->n, data, take);
    s->n += take;
    off += take;
    if (s->n == 128u) {
      enlng_sha512_block(s, s->buf);
      s->n = 0;
    }
  }
  while (off + 128u <= len) {
    enlng_sha512_block(s, data + off);
    off += 128u;
  }
  if (off < len) {
    size_t rem = len - off;
    memcpy(s->buf, data + off, rem);
    s->n = rem;
  }
}

static inline void enlng_sha512_final(EnlngSha512 *s, uint8_t out[64]) {
  uint64_t bits_lo = s->len_lo << 3;
  uint64_t bits_hi = (s->len_hi << 3) | (s->len_lo >> 61);
  s->buf[s->n++] = 0x80u;
  if (s->n > 112u) {
    if (s->n < 128u)
      memset(s->buf + s->n, 0, 128u - s->n);
    enlng_sha512_block(s, s->buf);
    s->n = 0;
  }
  if (s->n < 112u)
    memset(s->buf + s->n, 0, 112u - s->n);
  enlng_c2_store64_be(s->buf + 112, bits_hi);
  enlng_c2_store64_be(s->buf + 120, bits_lo);
  enlng_sha512_block(s, s->buf);
  for (int i = 0; i < 8; i++)
    enlng_c2_store64_be(out + i * 8, s->h[i]);
  enlng_zeroize(s, sizeof(*s));
}

static inline void enlng_sha512_raw(const uint8_t *data, size_t len, uint8_t out[64]) {
  EnlngSha512 s;
  enlng_sha512_init(&s);
  enlng_sha512_update(&s, data, len);
  enlng_sha512_final(&s, out);
}

static inline EnlngVal enlng_builtin_sha512(EnlngVal data) {
  const uint8_t *m = NULL;
  size_t len = 0;
  enlng_as_byte_slice("sha512", data, &m, &len);
  uint8_t digest[64];
  enlng_sha512_raw(m, len, digest);
  EnlngVal res = enlng_hex_lower(digest, 64u);
  enlng_zeroize(digest, sizeof(digest));
  return res;
}

/* ==================== 2. BLAKE2b (RFC 7693) ==================== */
typedef struct {
  uint64_t h[8];
  uint64_t t[2];
  uint64_t f[2];
  uint8_t buf[128];
  size_t buflen;
  size_t outlen;
} EnlngBlake2b;

static inline void enlng_blake2b_compress(EnlngBlake2b *S, const uint8_t block[128]) {
  static const uint64_t iv[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
  };
  static const uint8_t sigma[12][16] = {
    {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15},
    {14,10,4,8,9,15,13,6,1,12,0,2,11,7,5,3},
    {11,8,12,0,5,2,15,13,10,14,3,6,7,1,9,4},
    {7,9,3,1,13,12,11,14,2,6,5,10,4,0,15,8},
    {9,0,5,7,2,4,10,15,14,1,11,12,6,8,3,13},
    {2,12,6,10,0,11,8,3,4,13,7,5,15,14,1,9},
    {12,5,1,15,14,13,4,10,0,7,6,3,9,2,8,11},
    {13,11,7,14,12,1,3,9,5,0,15,4,8,6,2,10},
    {6,15,14,9,11,3,0,8,12,2,13,7,1,4,10,5},
    {10,2,8,4,7,6,1,5,15,11,9,14,3,12,13,0},
    {0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15},
    {14,10,4,8,9,15,13,6,1,12,0,2,11,7,5,3}
  };
  uint64_t m[16], v[16];
  for (int i = 0; i < 16; i++)
    m[i] = enlng_c2_load64_le(block + i * 8);
  for (int i = 0; i < 8; i++) {
    v[i] = S->h[i];
    v[i + 8] = iv[i];
  }
  v[12] ^= S->t[0];
  v[13] ^= S->t[1];
  v[14] ^= S->f[0];
  v[15] ^= S->f[1];
#define ENLNG_B2_G(r, i, a, b, c, d) do { \
    v[a] += v[b] + m[sigma[r][2*(i)]]; \
    v[d] = ENLNG_C2_ROTR64(v[d] ^ v[a], 32); \
    v[c] += v[d]; \
    v[b] = ENLNG_C2_ROTR64(v[b] ^ v[c], 24); \
    v[a] += v[b] + m[sigma[r][2*(i)+1]]; \
    v[d] = ENLNG_C2_ROTR64(v[d] ^ v[a], 16); \
    v[c] += v[d]; \
    v[b] = ENLNG_C2_ROTR64(v[b] ^ v[c], 63); \
  } while (0)
  for (int r = 0; r < 12; r++) {
    ENLNG_B2_G(r, 0, 0, 4,  8, 12); ENLNG_B2_G(r, 1, 1, 5,  9, 13);
    ENLNG_B2_G(r, 2, 2, 6, 10, 14); ENLNG_B2_G(r, 3, 3, 7, 11, 15);
    ENLNG_B2_G(r, 4, 0, 5, 10, 15); ENLNG_B2_G(r, 5, 1, 6, 11, 12);
    ENLNG_B2_G(r, 6, 2, 7,  8, 13); ENLNG_B2_G(r, 7, 3, 4,  9, 14);
  }
#undef ENLNG_B2_G
  for (int i = 0; i < 8; i++)
    S->h[i] ^= v[i] ^ v[i + 8];
  enlng_zeroize(m, sizeof(m));
  enlng_zeroize(v, sizeof(v));
}

static inline void enlng_blake2b_init(EnlngBlake2b *S, size_t outlen,
                                      const uint8_t *key, size_t keylen) {
  static const uint64_t iv[8] = {
    0x6a09e667f3bcc908ULL, 0xbb67ae8584caa73bULL, 0x3c6ef372fe94f82bULL, 0xa54ff53a5f1d36f1ULL,
    0x510e527fade682d1ULL, 0x9b05688c2b3e6c1fULL, 0x1f83d9abfb41bd6bULL, 0x5be0cd19137e2179ULL
  };
  memset(S, 0, sizeof(*S));
  for (int i = 0; i < 8; i++)
    S->h[i] = iv[i];
  S->h[0] ^= 0x01010000ULL ^ ((uint64_t)keylen << 8) ^ (uint64_t)outlen;
  S->outlen = outlen;
  if (keylen > 0 && key) {
    memcpy(S->buf, key, keylen);
    S->buflen = 128u;
  }
}

static inline void enlng_blake2b_inc_t(EnlngBlake2b *S, uint64_t inc) {
  S->t[0] += inc;
  if (S->t[0] < inc)
    S->t[1]++;
}

static inline void enlng_blake2b_update(EnlngBlake2b *S, const uint8_t *in, size_t inlen) {
  if (inlen == 0 || !in)
    return;
  size_t left = S->buflen;
  size_t fill = 128u - left;
  if (inlen > fill) {
    memcpy(S->buf + left, in, fill);
    enlng_blake2b_inc_t(S, 128u);
    enlng_blake2b_compress(S, S->buf);
    S->buflen = 0;
    in += fill;
    inlen -= fill;
    while (inlen > 128u) {
      enlng_blake2b_inc_t(S, 128u);
      enlng_blake2b_compress(S, in);
      in += 128u;
      inlen -= 128u;
    }
  }
  memcpy(S->buf + S->buflen, in, inlen);
  S->buflen += inlen;
}

static inline void enlng_blake2b_final(EnlngBlake2b *S, uint8_t *out) {
  uint8_t tmp[64];
  enlng_blake2b_inc_t(S, (uint64_t)S->buflen);
  if (S->buflen < 128u)
    memset(S->buf + S->buflen, 0, 128u - S->buflen);
  S->f[0] = ~0ULL;
  enlng_blake2b_compress(S, S->buf);
  for (int i = 0; i < 8; i++)
    enlng_c2_store64_le(tmp + i * 8, S->h[i]);
  memcpy(out, tmp, S->outlen);
  enlng_zeroize(tmp, sizeof(tmp));
  enlng_zeroize(S, sizeof(*S));
}

static inline void enlng_blake2b_raw(const uint8_t *in, size_t inlen,
                                     const uint8_t *key, size_t keylen,
                                     uint8_t *out, size_t outlen) {
  EnlngBlake2b S;
  enlng_blake2b_init(&S, outlen, key, keylen);
  enlng_blake2b_update(&S, in, inlen);
  enlng_blake2b_final(&S, out);
}

static inline EnlngVal enlng_builtin_blake2b(EnlngVal data, EnlngVal out_len_v, EnlngVal key_v) {
  const uint8_t *m = NULL, *k = NULL;
  size_t mlen = 0, klen = 0;
  enlng_as_byte_slice("blake2b", data, &m, &mlen);
  int64_t olen = enlng_need_whole("blake2b", out_len_v);
  if (olen < 1 || olen > 64)
    enlng_throw("blake2b: out_len must be between 1 and 64.");
  if (key_v.type != ENLNG_VAL_NULL) {
    enlng_as_byte_slice("blake2b", key_v, &k, &klen);
    if (klen > 64u)
      enlng_throw("blake2b: key length must be between 0 and 64 bytes.");
  }
  uint8_t out[64];
  enlng_blake2b_raw(m, mlen, k, klen, out, (size_t)olen);
  EnlngVal res = enlng_hex_lower(out, (size_t)olen);
  enlng_zeroize(out, sizeof(out));
  return res;
}

/* ==================== 3. AES-256-GCM (NIST SP 800-38D) ==================== */
static inline uint8_t enlng_aes_gf_mul(uint8_t a, uint8_t b) {
  uint8_t p = 0;
  for (int i = 0; i < 8; i++) {
    uint8_t mb = (uint8_t)(0u - (uint32_t)(b & 1u));
    p ^= (uint8_t)(a & mb);
    uint8_t hi = (uint8_t)(0u - (uint32_t)(a >> 7)) & 0x1bu;
    a = (uint8_t)((a << 1) ^ hi);
    b >>= 1;
  }
  return p;
}

static inline uint8_t enlng_aes_sbox_ct(uint8_t x) {
  uint8_t x2 = enlng_aes_gf_mul(x, x);
  uint8_t x3 = enlng_aes_gf_mul(x2, x);
  uint8_t x6 = enlng_aes_gf_mul(x3, x3);
  uint8_t x12 = enlng_aes_gf_mul(x6, x6);
  uint8_t x14 = enlng_aes_gf_mul(x12, x2);
  uint8_t x15 = enlng_aes_gf_mul(x14, x);
  uint8_t x30 = enlng_aes_gf_mul(x15, x15);
  uint8_t x60 = enlng_aes_gf_mul(x30, x30);
  uint8_t x120 = enlng_aes_gf_mul(x60, x60);
  uint8_t x240 = enlng_aes_gf_mul(x120, x120);
  uint8_t inv = enlng_aes_gf_mul(x240, x14);
  uint8_t s = inv;
  s ^= (uint8_t)((inv << 1) | (inv >> 7));
  s ^= (uint8_t)((inv << 2) | (inv >> 6));
  s ^= (uint8_t)((inv << 3) | (inv >> 5));
  s ^= (uint8_t)((inv << 4) | (inv >> 4));
  return (uint8_t)(s ^ 0x63u);
}

static inline uint32_t enlng_aes_sub_word(uint32_t w) {
  return ((uint32_t)enlng_aes_sbox_ct((uint8_t)(w >> 24)) << 24) |
         ((uint32_t)enlng_aes_sbox_ct((uint8_t)(w >> 16)) << 16) |
         ((uint32_t)enlng_aes_sbox_ct((uint8_t)(w >> 8)) << 8) |
         (uint32_t)enlng_aes_sbox_ct((uint8_t)w);
}

static inline void enlng_aes256_init(uint32_t rk[60], const uint8_t key[32]) {
  static const uint32_t rcon[7] = {
    0x01000000u, 0x02000000u, 0x04000000u, 0x08000000u,
    0x10000000u, 0x20000000u, 0x40000000u
  };
  for (int i = 0; i < 8; i++)
    rk[i] = enlng_c2_load32_be(key + i * 4);
  for (int i = 8; i < 60; i++) {
    uint32_t tmp = rk[i - 1];
    if (i % 8 == 0)
      tmp = enlng_aes_sub_word((tmp << 8) | (tmp >> 24)) ^ rcon[i / 8 - 1];
    else if (i % 8 == 4)
      tmp = enlng_aes_sub_word(tmp);
    rk[i] = rk[i - 8] ^ tmp;
  }
}

static inline void enlng_aes256_encrypt_block(const uint32_t rk[60],
                                              const uint8_t in[16], uint8_t out[16]) {
  uint8_t s[16];
  for (int i = 0; i < 4; i++) {
    uint32_t w = enlng_c2_load32_be(in + i * 4) ^ rk[i];
    s[i * 4 + 0] = (uint8_t)(w >> 24);
    s[i * 4 + 1] = (uint8_t)(w >> 16);
    s[i * 4 + 2] = (uint8_t)(w >> 8);
    s[i * 4 + 3] = (uint8_t)w;
  }
  for (int r = 1; r <= 14; r++) {
    for (int i = 0; i < 16; i++)
      s[i] = enlng_aes_sbox_ct(s[i]);
    uint8_t t;
    t = s[1]; s[1] = s[5]; s[5] = s[9]; s[9] = s[13]; s[13] = t;
    t = s[2]; s[2] = s[10]; s[10] = t; t = s[6]; s[6] = s[14]; s[14] = t;
    t = s[15]; s[15] = s[11]; s[11] = s[7]; s[7] = s[3]; s[3] = t;
    if (r < 14) {
      for (int c = 0; c < 4; c++) {
        uint8_t a0 = s[c * 4 + 0], a1 = s[c * 4 + 1], a2 = s[c * 4 + 2], a3 = s[c * 4 + 3];
        uint8_t x0 = (uint8_t)((a0 << 1) ^ ((uint8_t)(0u - (uint32_t)(a0 >> 7)) & 0x1bu));
        uint8_t x1 = (uint8_t)((a1 << 1) ^ ((uint8_t)(0u - (uint32_t)(a1 >> 7)) & 0x1bu));
        uint8_t x2 = (uint8_t)((a2 << 1) ^ ((uint8_t)(0u - (uint32_t)(a2 >> 7)) & 0x1bu));
        uint8_t x3 = (uint8_t)((a3 << 1) ^ ((uint8_t)(0u - (uint32_t)(a3 >> 7)) & 0x1bu));
        uint8_t all = (uint8_t)(a0 ^ a1 ^ a2 ^ a3);
        s[c * 4 + 0] = (uint8_t)(all ^ x0 ^ x1 ^ a0);
        s[c * 4 + 1] = (uint8_t)(all ^ x1 ^ x2 ^ a1);
        s[c * 4 + 2] = (uint8_t)(all ^ x2 ^ x3 ^ a2);
        s[c * 4 + 3] = (uint8_t)(all ^ x3 ^ x0 ^ a3);
      }
    }
    for (int i = 0; i < 4; i++) {
      uint32_t k = rk[r * 4 + i];
      s[i * 4 + 0] ^= (uint8_t)(k >> 24);
      s[i * 4 + 1] ^= (uint8_t)(k >> 16);
      s[i * 4 + 2] ^= (uint8_t)(k >> 8);
      s[i * 4 + 3] ^= (uint8_t)k;
    }
  }
  memcpy(out, s, 16u);
  enlng_zeroize(s, sizeof(s));
}

static inline void enlng_ghash_mul(const uint8_t h[16], uint8_t x[16]) {
  uint64_t zh = 0, zl = 0;
  uint64_t vh = enlng_c2_load64_be(h), vl = enlng_c2_load64_be(h + 8);
  uint64_t xh = enlng_c2_load64_be(x), xl = enlng_c2_load64_be(x + 8);
  for (int i = 0; i < 128; i++) {
    uint64_t bit = (i < 64) ? ((xh >> (63 - i)) & 1ULL) : ((xl >> (127 - i)) & 1ULL);
    uint64_t m = 0ULL - bit;
    zh ^= vh & m;
    zl ^= vl & m;
    uint64_t lsb = vl & 1ULL;
    uint64_t lm = 0ULL - lsb;
    vl = (vl >> 1) | (vh << 63);
    vh = (vh >> 1) ^ (0xE100000000000000ULL & lm);
  }
  enlng_c2_store64_be(x, zh);
  enlng_c2_store64_be(x + 8, zl);
}

static inline void enlng_ghash_update_blocks(const uint8_t h[16], uint8_t acc[16],
                                             const uint8_t *data, size_t len) {
  size_t off = 0;
  while (off + 16u <= len) {
    for (int i = 0; i < 16; i++)
      acc[i] ^= data[off + i];
    enlng_ghash_mul(h, acc);
    off += 16u;
  }
  if (off < len) {
    size_t rem = len - off;
    for (size_t i = 0; i < rem; i++)
      acc[i] ^= data[off + i];
    enlng_ghash_mul(h, acc);
  }
}

static inline void enlng_gcm_compute_j0(const uint8_t h[16],
                                        const uint8_t *iv, size_t ivlen, uint8_t j0[16]) {
  if (ivlen == 12u) {
    memcpy(j0, iv, 12u);
    j0[12] = 0; j0[13] = 0; j0[14] = 0; j0[15] = 1;
    return;
  }
  memset(j0, 0, 16u);
  enlng_ghash_update_blocks(h, j0, iv, ivlen);
  uint8_t lenblk[16];
  memset(lenblk, 0, 8u);
  enlng_c2_store64_be(lenblk + 8, (uint64_t)ivlen * 8ULL);
  for (int i = 0; i < 16; i++)
    j0[i] ^= lenblk[i];
  enlng_ghash_mul(h, j0);
}

static inline void enlng_gcm_gctr(const uint32_t rk[60], const uint8_t icb[16],
                                  const uint8_t *in, size_t len, uint8_t *out) {
  if (len == 0)
    return;
  uint8_t cb[16], ks[16];
  memcpy(cb, icb, 16u);
  size_t off = 0;
  while (off < len) {
    enlng_aes256_encrypt_block(rk, cb, ks);
    size_t take = len - off;
    if (take > 16u)
      take = 16u;
    for (size_t i = 0; i < take; i++)
      out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
    uint32_t c = enlng_c2_load32_be(cb + 12) + 1u;
    enlng_c2_store32_be(cb + 12, c);
    off += take;
  }
  enlng_zeroize(cb, sizeof(cb));
  enlng_zeroize(ks, sizeof(ks));
}

static inline void enlng_gcm_compute_tag(const uint32_t rk[60], const uint8_t h[16],
                                         const uint8_t j0[16], const uint8_t *aad, size_t aadlen,
                                         const uint8_t *ct, size_t ctlen, uint8_t tag[16]) {
  uint8_t s[16], lenblk[16], ekj0[16];
  memset(s, 0, 16u);
  if (aadlen > 0 && aad)
    enlng_ghash_update_blocks(h, s, aad, aadlen);
  if (ctlen > 0 && ct)
    enlng_ghash_update_blocks(h, s, ct, ctlen);
  enlng_c2_store64_be(lenblk, (uint64_t)aadlen * 8ULL);
  enlng_c2_store64_be(lenblk + 8, (uint64_t)ctlen * 8ULL);
  for (int i = 0; i < 16; i++)
    s[i] ^= lenblk[i];
  enlng_ghash_mul(h, s);
  enlng_aes256_encrypt_block(rk, j0, ekj0);
  for (int i = 0; i < 16; i++)
    tag[i] = (uint8_t)(s[i] ^ ekj0[i]);
  enlng_zeroize(s, sizeof(s));
  enlng_zeroize(ekj0, sizeof(ekj0));
}

static inline EnlngVal enlng_builtin_aes256_gcm_encrypt(EnlngVal key_v, EnlngVal nonce_v,
                                                        EnlngVal pt_v, EnlngVal aad_v) {
  const uint8_t *key = NULL, *nonce = NULL, *pt = NULL, *aad = NULL;
  size_t klen = 0, nlen = 0, ptlen = 0, aadlen = 0;
  enlng_as_byte_slice("aes256_gcm_encrypt", key_v, &key, &klen);
  enlng_as_byte_slice("aes256_gcm_encrypt", nonce_v, &nonce, &nlen);
  enlng_as_byte_slice("aes256_gcm_encrypt", pt_v, &pt, &ptlen);
  enlng_as_byte_slice("aes256_gcm_encrypt", aad_v, &aad, &aadlen);
  if (klen != 32u)
    enlng_throw("aes256_gcm_encrypt: key must be exactly 32 bytes.");
  if (nlen == 0u)
    enlng_throw("aes256_gcm_encrypt: nonce must not be empty.");
  if (ptlen > ENLNG_BYTES_MAX_CAP - 16u)
    enlng_throw("aes256_gcm_encrypt: plaintext exceeds maximum byte buffer size.");

  EnlngBytes *out = enlng_bytes_create(ptlen + 16u);
  uint32_t rk[60];
  uint8_t h[16], j0[16], icb[16], zeros[16];
  memset(zeros, 0, 16u);
  enlng_aes256_init(rk, key);
  enlng_aes256_encrypt_block(rk, zeros, h);
  enlng_gcm_compute_j0(h, nonce, nlen, j0);
  memcpy(icb, j0, 16u);
  enlng_c2_store32_be(icb + 12, enlng_c2_load32_be(icb + 12) + 1u);
  enlng_gcm_gctr(rk, icb, pt, ptlen, out->data);
  enlng_gcm_compute_tag(rk, h, j0, aad, aadlen, out->data, ptlen, out->data + ptlen);
  enlng_zeroize(rk, sizeof(rk));
  enlng_zeroize(h, sizeof(h));
  enlng_zeroize(j0, sizeof(j0));
  enlng_zeroize(icb, sizeof(icb));
  return enlng_make_bytes(out);
}

static inline EnlngVal enlng_builtin_aes256_gcm_decrypt(EnlngVal key_v, EnlngVal nonce_v,
                                                        EnlngVal ct_tag_v, EnlngVal aad_v) {
  const uint8_t *key = NULL, *nonce = NULL, *ct_tag = NULL, *aad = NULL;
  size_t klen = 0, nlen = 0, ct_tag_len = 0, aadlen = 0;
  enlng_as_byte_slice("aes256_gcm_decrypt", key_v, &key, &klen);
  enlng_as_byte_slice("aes256_gcm_decrypt", nonce_v, &nonce, &nlen);
  enlng_as_byte_slice("aes256_gcm_decrypt", ct_tag_v, &ct_tag, &ct_tag_len);
  enlng_as_byte_slice("aes256_gcm_decrypt", aad_v, &aad, &aadlen);
  if (klen != 32u)
    enlng_throw("aes256_gcm_decrypt: key must be exactly 32 bytes.");
  if (nlen == 0u)
    enlng_throw("aes256_gcm_decrypt: nonce must not be empty.");
  if (ct_tag_len < 16u)
    enlng_throw("aes256_gcm_decrypt: ciphertext+tag must be at least 16 bytes.");

  size_t ctlen = ct_tag_len - 16u;
  uint32_t rk[60];
  uint8_t h[16], j0[16], icb[16], zeros[16], expected[16];
  memset(zeros, 0, 16u);
  enlng_aes256_init(rk, key);
  enlng_aes256_encrypt_block(rk, zeros, h);
  enlng_gcm_compute_j0(h, nonce, nlen, j0);
  enlng_gcm_compute_tag(rk, h, j0, aad, aadlen, ct_tag, ctlen, expected);
  int ok = enlng_c2_ct_equal(expected, ct_tag + ctlen, 16u);
  if (!ok) {
    enlng_zeroize(rk, sizeof(rk));
    enlng_zeroize(h, sizeof(h));
    enlng_zeroize(j0, sizeof(j0));
    enlng_zeroize(expected, sizeof(expected));
    enlng_throw("aes256_gcm_decrypt: authentication failed.");
  }
  EnlngBytes *out = enlng_bytes_create(ctlen);
  if (ctlen > 0) {
    memcpy(icb, j0, 16u);
    enlng_c2_store32_be(icb + 12, enlng_c2_load32_be(icb + 12) + 1u);
    enlng_gcm_gctr(rk, icb, ct_tag, ctlen, out->data);
    enlng_zeroize(icb, sizeof(icb));
  }
  enlng_zeroize(rk, sizeof(rk));
  enlng_zeroize(h, sizeof(h));
  enlng_zeroize(j0, sizeof(j0));
  enlng_zeroize(expected, sizeof(expected));
  return enlng_make_bytes(out);
}

/* ==================== 4. ChaCha20-Poly1305 (RFC 8439) ==================== */
static inline void enlng_chacha20_block(const uint8_t key[32], uint32_t counter,
                                        const uint8_t nonce[12], uint8_t out[64]) {
  static const uint32_t c0[4] = {0x61707865u, 0x3320646eu, 0x79622d32u, 0x6b206574u};
  uint32_t st[16], x[16];
  st[0] = c0[0]; st[1] = c0[1]; st[2] = c0[2]; st[3] = c0[3];
  for (int i = 0; i < 8; i++)
    st[4 + i] = enlng_c2_load32_le(key + i * 4);
  st[12] = counter;
  for (int i = 0; i < 3; i++)
    st[13 + i] = enlng_c2_load32_le(nonce + i * 4);
  memcpy(x, st, sizeof(x));
#define ENLNG_CC_QR(a, b, c, d) do { \
    x[a] += x[b]; x[d] = ENLNG_C2_ROTL32(x[d] ^ x[a], 16); \
    x[c] += x[d]; x[b] = ENLNG_C2_ROTL32(x[b] ^ x[c], 12); \
    x[a] += x[b]; x[d] = ENLNG_C2_ROTL32(x[d] ^ x[a], 8);  \
    x[c] += x[d]; x[b] = ENLNG_C2_ROTL32(x[b] ^ x[c], 7);  \
  } while (0)
  for (int i = 0; i < 10; i++) {
    ENLNG_CC_QR(0, 4,  8, 12); ENLNG_CC_QR(1, 5,  9, 13);
    ENLNG_CC_QR(2, 6, 10, 14); ENLNG_CC_QR(3, 7, 11, 15);
    ENLNG_CC_QR(0, 5, 10, 15); ENLNG_CC_QR(1, 6, 11, 12);
    ENLNG_CC_QR(2, 7,  8, 13); ENLNG_CC_QR(3, 4,  9, 14);
  }
#undef ENLNG_CC_QR
  for (int i = 0; i < 16; i++)
    enlng_c2_store32_le(out + i * 4, x[i] + st[i]);
  enlng_zeroize(st, sizeof(st));
  enlng_zeroize(x, sizeof(x));
}

static inline void enlng_chacha20_xor(const uint8_t key[32], uint32_t counter,
                                      const uint8_t nonce[12],
                                      const uint8_t *in, size_t len, uint8_t *out) {
  uint8_t ks[64];
  size_t off = 0;
  uint32_t ctr = counter;
  while (off < len) {
    enlng_chacha20_block(key, ctr, nonce, ks);
    size_t take = len - off;
    if (take > 64u)
      take = 64u;
    for (size_t i = 0; i < take; i++)
      out[off + i] = (uint8_t)(in[off + i] ^ ks[i]);
    ctr++;
    off += take;
  }
  enlng_zeroize(ks, sizeof(ks));
}

typedef struct {
  uint32_t r[5];
  uint32_t h[5];
  uint32_t pad[4];
  uint8_t buf[16];
  size_t leftover;
} EnlngPoly1305;

static inline void enlng_poly1305_init(EnlngPoly1305 *st, const uint8_t key[32]) {
  st->r[0] = (enlng_c2_load32_le(key + 0)) & 0x3ffffffu;
  st->r[1] = (enlng_c2_load32_le(key + 3) >> 2) & 0x3ffff03u;
  st->r[2] = (enlng_c2_load32_le(key + 6) >> 4) & 0x3ffc0ffu;
  st->r[3] = (enlng_c2_load32_le(key + 9) >> 6) & 0x3f03fffu;
  st->r[4] = (enlng_c2_load32_le(key + 12) >> 8) & 0x00fffffu;
  for (int i = 0; i < 5; i++)
    st->h[i] = 0;
  for (int i = 0; i < 4; i++)
    st->pad[i] = enlng_c2_load32_le(key + 16 + i * 4);
  st->leftover = 0;
}

static inline void enlng_poly1305_blocks(EnlngPoly1305 *st, const uint8_t *m,
                                         size_t bytes, int is_final) {
  uint32_t hibit = is_final ? 0u : (1u << 24);
  uint32_t r0 = st->r[0], r1 = st->r[1], r2 = st->r[2], r3 = st->r[3], r4 = st->r[4];
  uint32_t s1 = r1 * 5u, s2 = r2 * 5u, s3 = r3 * 5u, s4 = r4 * 5u;
  uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
  while (bytes >= 16u) {
    h0 += enlng_c2_load32_le(m + 0) & 0x3ffffffu;
    h1 += (enlng_c2_load32_le(m + 3) >> 2) & 0x3ffffffu;
    h2 += (enlng_c2_load32_le(m + 6) >> 4) & 0x3ffffffu;
    h3 += (enlng_c2_load32_le(m + 9) >> 6) & 0x3ffffffu;
    h4 += (enlng_c2_load32_le(m + 12) >> 8) | hibit;

    uint64_t d0 = (uint64_t)h0 * r0 + (uint64_t)h1 * s4 + (uint64_t)h2 * s3 + (uint64_t)h3 * s2 + (uint64_t)h4 * s1;
    uint64_t d1 = (uint64_t)h0 * r1 + (uint64_t)h1 * r0 + (uint64_t)h2 * s4 + (uint64_t)h3 * s3 + (uint64_t)h4 * s2;
    uint64_t d2 = (uint64_t)h0 * r2 + (uint64_t)h1 * r1 + (uint64_t)h2 * r0 + (uint64_t)h3 * s4 + (uint64_t)h4 * s3;
    uint64_t d3 = (uint64_t)h0 * r3 + (uint64_t)h1 * r2 + (uint64_t)h2 * r1 + (uint64_t)h3 * r0 + (uint64_t)h4 * s4;
    uint64_t d4 = (uint64_t)h0 * r4 + (uint64_t)h1 * r3 + (uint64_t)h2 * r2 + (uint64_t)h3 * r1 + (uint64_t)h4 * r0;

    uint32_t c;
    c = (uint32_t)(d0 >> 26); h0 = (uint32_t)d0 & 0x3ffffffu; d1 += c;
    c = (uint32_t)(d1 >> 26); h1 = (uint32_t)d1 & 0x3ffffffu; d2 += c;
    c = (uint32_t)(d2 >> 26); h2 = (uint32_t)d2 & 0x3ffffffu; d3 += c;
    c = (uint32_t)(d3 >> 26); h3 = (uint32_t)d3 & 0x3ffffffu; d4 += c;
    c = (uint32_t)(d4 >> 26); h4 = (uint32_t)d4 & 0x3ffffffu; h0 += c * 5u;
    c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;
    m += 16u;
    bytes -= 16u;
  }
  st->h[0] = h0; st->h[1] = h1; st->h[2] = h2; st->h[3] = h3; st->h[4] = h4;
}

static inline void enlng_poly1305_update(EnlngPoly1305 *st, const uint8_t *m, size_t bytes) {
  if (bytes == 0 || !m)
    return;
  if (st->leftover > 0) {
    size_t want = 16u - st->leftover;
    if (want > bytes)
      want = bytes;
    memcpy(st->buf + st->leftover, m, want);
    st->leftover += want;
    m += want;
    bytes -= want;
    if (st->leftover < 16u)
      return;
    enlng_poly1305_blocks(st, st->buf, 16u, 0);
    st->leftover = 0;
  }
  if (bytes >= 16u) {
    size_t want = bytes & ~(size_t)15u;
    enlng_poly1305_blocks(st, m, want, 0);
    m += want;
    bytes -= want;
  }
  if (bytes > 0) {
    memcpy(st->buf, m, bytes);
    st->leftover = bytes;
  }
}

static inline void enlng_poly1305_final(EnlngPoly1305 *st, uint8_t mac[16]) {
  if (st->leftover > 0) {
    size_t i = st->leftover;
    st->buf[i++] = 1u;
    while (i < 16u)
      st->buf[i++] = 0u;
    enlng_poly1305_blocks(st, st->buf, 16u, 1);
  }
  uint32_t h0 = st->h[0], h1 = st->h[1], h2 = st->h[2], h3 = st->h[3], h4 = st->h[4];
  uint32_t c;
  c = h1 >> 26; h1 &= 0x3ffffffu; h2 += c;
  c = h2 >> 26; h2 &= 0x3ffffffu; h3 += c;
  c = h3 >> 26; h3 &= 0x3ffffffu; h4 += c;
  c = h4 >> 26; h4 &= 0x3ffffffu; h0 += c * 5u;
  c = h0 >> 26; h0 &= 0x3ffffffu; h1 += c;

  uint32_t g0 = h0 + 5u; c = g0 >> 26; g0 &= 0x3ffffffu;
  uint32_t g1 = h1 + c;  c = g1 >> 26; g1 &= 0x3ffffffu;
  uint32_t g2 = h2 + c;  c = g2 >> 26; g2 &= 0x3ffffffu;
  uint32_t g3 = h3 + c;  c = g3 >> 26; g3 &= 0x3ffffffu;
  uint32_t g4 = h4 + c - (1u << 26);

  uint32_t mask = (g4 >> 31) - 1u;
  g0 &= mask; g1 &= mask; g2 &= mask; g3 &= mask; g4 &= mask;
  mask = ~mask;
  h0 = (h0 & mask) | g0; h1 = (h1 & mask) | g1;
  h2 = (h2 & mask) | g2; h3 = (h3 & mask) | g3; h4 = (h4 & mask) | g4;

  uint32_t f0 = ((h0) | (h1 << 26));
  uint32_t f1 = ((h1 >> 6) | (h2 << 20));
  uint32_t f2 = ((h2 >> 12) | (h3 << 14));
  uint32_t f3 = ((h3 >> 18) | (h4 << 8));

  uint64_t t;
  t = (uint64_t)f0 + st->pad[0]; f0 = (uint32_t)t;
  t = (uint64_t)f1 + st->pad[1] + (t >> 32); f1 = (uint32_t)t;
  t = (uint64_t)f2 + st->pad[2] + (t >> 32); f2 = (uint32_t)t;
  t = (uint64_t)f3 + st->pad[3] + (t >> 32); f3 = (uint32_t)t;

  enlng_c2_store32_le(mac + 0, f0);
  enlng_c2_store32_le(mac + 4, f1);
  enlng_c2_store32_le(mac + 8, f2);
  enlng_c2_store32_le(mac + 12, f3);
  enlng_zeroize(st, sizeof(*st));
}

static inline void enlng_cc20_poly1305_tag(const uint8_t key[32], const uint8_t nonce[12],
                                           const uint8_t *aad, size_t aadlen,
                                           const uint8_t *ct, size_t ctlen, uint8_t tag[16]) {
  static const uint8_t zeros[16] = {0};
  uint8_t otk[64], lens[16];
  EnlngPoly1305 p;
  enlng_chacha20_block(key, 0u, nonce, otk);
  enlng_poly1305_init(&p, otk);
  if (aadlen > 0 && aad) {
    enlng_poly1305_update(&p, aad, aadlen);
    if (aadlen % 16u != 0)
      enlng_poly1305_update(&p, zeros, 16u - (aadlen % 16u));
  }
  if (ctlen > 0 && ct) {
    enlng_poly1305_update(&p, ct, ctlen);
    if (ctlen % 16u != 0)
      enlng_poly1305_update(&p, zeros, 16u - (ctlen % 16u));
  }
  enlng_c2_store64_le(lens, (uint64_t)aadlen);
  enlng_c2_store64_le(lens + 8, (uint64_t)ctlen);
  enlng_poly1305_update(&p, lens, 16u);
  enlng_poly1305_final(&p, tag);
  enlng_zeroize(otk, sizeof(otk));
}

static inline EnlngVal enlng_builtin_chacha20_poly1305_encrypt(EnlngVal key_v, EnlngVal nonce_v,
                                                               EnlngVal pt_v, EnlngVal aad_v) {
  const uint8_t *key = NULL, *nonce = NULL, *pt = NULL, *aad = NULL;
  size_t klen = 0, nlen = 0, ptlen = 0, aadlen = 0;
  enlng_as_byte_slice("chacha20_poly1305_encrypt", key_v, &key, &klen);
  enlng_as_byte_slice("chacha20_poly1305_encrypt", nonce_v, &nonce, &nlen);
  enlng_as_byte_slice("chacha20_poly1305_encrypt", pt_v, &pt, &ptlen);
  enlng_as_byte_slice("chacha20_poly1305_encrypt", aad_v, &aad, &aadlen);
  if (klen != 32u)
    enlng_throw("chacha20_poly1305_encrypt: key must be exactly 32 bytes.");
  if (nlen != 12u)
    enlng_throw("chacha20_poly1305_encrypt: nonce must be exactly 12 bytes.");
  if (ptlen > ENLNG_BYTES_MAX_CAP - 16u)
    enlng_throw("chacha20_poly1305_encrypt: plaintext exceeds maximum byte buffer size.");

  EnlngBytes *out = enlng_bytes_create(ptlen + 16u);
  if (ptlen > 0)
    enlng_chacha20_xor(key, 1u, nonce, pt, ptlen, out->data);
  enlng_cc20_poly1305_tag(key, nonce, aad, aadlen, out->data, ptlen, out->data + ptlen);
  return enlng_make_bytes(out);
}

static inline EnlngVal enlng_builtin_chacha20_poly1305_decrypt(EnlngVal key_v, EnlngVal nonce_v,
                                                               EnlngVal ct_tag_v, EnlngVal aad_v) {
  const uint8_t *key = NULL, *nonce = NULL, *ct_tag = NULL, *aad = NULL;
  size_t klen = 0, nlen = 0, ct_tag_len = 0, aadlen = 0;
  enlng_as_byte_slice("chacha20_poly1305_decrypt", key_v, &key, &klen);
  enlng_as_byte_slice("chacha20_poly1305_decrypt", nonce_v, &nonce, &nlen);
  enlng_as_byte_slice("chacha20_poly1305_decrypt", ct_tag_v, &ct_tag, &ct_tag_len);
  enlng_as_byte_slice("chacha20_poly1305_decrypt", aad_v, &aad, &aadlen);
  if (klen != 32u)
    enlng_throw("chacha20_poly1305_decrypt: key must be exactly 32 bytes.");
  if (nlen != 12u)
    enlng_throw("chacha20_poly1305_decrypt: nonce must be exactly 12 bytes.");
  if (ct_tag_len < 16u)
    enlng_throw("chacha20_poly1305_decrypt: ciphertext+tag must be at least 16 bytes.");

  size_t ctlen = ct_tag_len - 16u;
  uint8_t expected[16];
  enlng_cc20_poly1305_tag(key, nonce, aad, aadlen, ct_tag, ctlen, expected);
  int ok = enlng_c2_ct_equal(expected, ct_tag + ctlen, 16u);
  enlng_zeroize(expected, sizeof(expected));
  if (!ok)
    enlng_throw("chacha20_poly1305_decrypt: authentication failed.");

  EnlngBytes *out = enlng_bytes_create(ctlen);
  if (ctlen > 0)
    enlng_chacha20_xor(key, 1u, nonce, ct_tag, ctlen, out->data);
  return enlng_make_bytes(out);
}

/* ==================== 5 & 6. Curve25519 (X25519 & Ed25519) ==================== */
typedef uint64_t EnlngGf25519[16];

static inline void enlng_gf_copy(EnlngGf25519 o, const EnlngGf25519 a) {
  for (int i = 0; i < 16; i++)
    o[i] = a[i];
}

static inline void enlng_gf_zero(EnlngGf25519 o) {
  for (int i = 0; i < 16; i++)
    o[i] = 0;
}

static inline void enlng_gf_one(EnlngGf25519 o) {
  enlng_gf_zero(o);
  o[0] = 1;
}

static inline void enlng_gf_carry(EnlngGf25519 o) {
  for (int pass = 0; pass < 3; pass++) {
    for (int i = 0; i < 15; i++) {
      uint64_t c = o[i] >> 16;
      o[i] &= 0xffffULL;
      o[i + 1] += c;
    }
    uint64_t c15 = o[15] >> 16;
    o[15] &= 0xffffULL;
    o[0] += c15 * 38ULL;
  }
}

static inline void enlng_gf_add(EnlngGf25519 o, const EnlngGf25519 a, const EnlngGf25519 b) {
  for (int i = 0; i < 16; i++)
    o[i] = a[i] + b[i];
  enlng_gf_carry(o);
}

static inline void enlng_gf_sub(EnlngGf25519 o, const EnlngGf25519 a, const EnlngGf25519 b) {
  for (int i = 1; i < 15; i++)
    o[i] = a[i] + 262140ULL - b[i];
  o[0] = a[0] + 262068ULL - b[0];
  o[15] = a[15] + 131068ULL - b[15];
  enlng_gf_carry(o);
}

static inline void enlng_gf_mul(EnlngGf25519 o, const EnlngGf25519 a, const EnlngGf25519 b) {
  uint64_t t[31];
  for (int i = 0; i < 31; i++)
    t[i] = 0;
  for (int i = 0; i < 16; i++) {
    for (int j = 0; j < 16; j++)
      t[i + j] += a[i] * b[j];
  }
  for (int i = 0; i < 15; i++)
    t[i] += 38ULL * t[i + 16];
  for (int i = 0; i < 16; i++)
    o[i] = t[i];
  enlng_gf_carry(o);
}

static inline void enlng_gf_sq(EnlngGf25519 o, const EnlngGf25519 a) {
  enlng_gf_mul(o, a, a);
}

static inline void enlng_gf_sel(EnlngGf25519 p, EnlngGf25519 q, uint64_t b) {
  uint64_t c = 0ULL - (b & 1ULL);
  for (int i = 0; i < 16; i++) {
    uint64_t t = c & (p[i] ^ q[i]);
    p[i] ^= t;
    q[i] ^= t;
  }
}

static inline void enlng_gf_freeze(EnlngGf25519 t) {
  enlng_gf_carry(t);
  for (int pass = 0; pass < 2; pass++) {
    uint64_t c = t[15] >> 15;
    t[15] &= 0x7fffULL;
    t[0] += c * 19ULL;
    for (int i = 0; i < 15; i++) {
      uint64_t k = t[i] >> 16;
      t[i] &= 0xffffULL;
      t[i + 1] += k;
    }
  }
  EnlngGf25519 m;
  enlng_gf_copy(m, t);
  m[0] += 19ULL;
  for (int i = 0; i < 15; i++) {
    uint64_t k = m[i] >> 16;
    m[i] &= 0xffffULL;
    m[i + 1] += k;
  }
  uint64_t ge_p = (m[15] >> 15) & 1ULL;
  m[15] &= 0x7fffULL;
  enlng_gf_sel(t, m, ge_p);
}

static inline void enlng_gf_pack(uint8_t o[32], const EnlngGf25519 n) {
  EnlngGf25519 t;
  enlng_gf_copy(t, n);
  enlng_gf_freeze(t);
  for (int i = 0; i < 16; i++) {
    o[2 * i] = (uint8_t)(t[i] & 0xffu);
    o[2 * i + 1] = (uint8_t)(t[i] >> 8);
  }
}

static inline void enlng_gf_unpack(EnlngGf25519 o, const uint8_t n[32]) {
  for (int i = 0; i < 16; i++)
    o[i] = (uint64_t)n[2 * i] + ((uint64_t)n[2 * i + 1] << 8);
  o[15] &= 0x7fffULL;
}

static inline int enlng_gf_is_zero(const EnlngGf25519 a) {
  uint8_t s[32];
  enlng_gf_pack(s, a);
  uint8_t r = 0;
  for (int i = 0; i < 32; i++)
    r |= s[i];
  return r == 0;
}

static inline int enlng_gf_eq(const EnlngGf25519 a, const EnlngGf25519 b) {
  uint8_t sa[32], sb[32];
  enlng_gf_pack(sa, a);
  enlng_gf_pack(sb, b);
  return enlng_c2_ct_equal(sa, sb, 32u);
}

static inline void enlng_gf_inv(EnlngGf25519 o, const EnlngGf25519 i) {
  EnlngGf25519 c;
  enlng_gf_copy(c, i);
  for (int a = 253; a >= 0; a--) {
    enlng_gf_sq(c, c);
    if (a != 2 && a != 4)
      enlng_gf_mul(c, c, i);
  }
  enlng_gf_copy(o, c);
}

static inline void enlng_gf_pow2523(EnlngGf25519 o, const EnlngGf25519 i) {
  EnlngGf25519 c;
  enlng_gf_copy(c, i);
  for (int a = 250; a >= 0; a--) {
    enlng_gf_sq(c, c);
    if (a != 1)
      enlng_gf_mul(c, c, i);
  }
  enlng_gf_copy(o, c);
}

static inline void enlng_x25519_scalarmult(const uint8_t k_in[32],
                                          const uint8_t u_in[32], uint8_t out[32]) {
  static const EnlngGf25519 c121665 = {0xdb41u, 1u, 0,0,0,0,0,0,0,0,0,0,0,0,0,0};
  uint8_t k[32];
  memcpy(k, k_in, 32u);
  k[0] &= 248u;
  k[31] &= 127u;
  k[31] |= 64u;

  EnlngGf25519 x1, x2, z2, x3, z3, a, aa, b, bb, e, c, d, da, cb, t0, t1;
  enlng_gf_unpack(x1, u_in);
  enlng_gf_one(x2);
  enlng_gf_zero(z2);
  enlng_gf_copy(x3, x1);
  enlng_gf_one(z3);

  uint64_t swap = 0;
  for (int pos = 254; pos >= 0; pos--) {
    uint64_t bit = (uint64_t)((k[pos >> 3] >> (pos & 7)) & 1u);
    swap ^= bit;
    enlng_gf_sel(x2, x3, swap);
    enlng_gf_sel(z2, z3, swap);
    swap = bit;

    enlng_gf_add(a, x2, z2);
    enlng_gf_sq(aa, a);
    enlng_gf_sub(b, x2, z2);
    enlng_gf_sq(bb, b);
    enlng_gf_sub(e, aa, bb);
    enlng_gf_add(c, x3, z3);
    enlng_gf_sub(d, x3, z3);
    enlng_gf_mul(da, d, a);
    enlng_gf_mul(cb, c, b);
    enlng_gf_add(t0, da, cb);
    enlng_gf_sq(x3, t0);
    enlng_gf_sub(t1, da, cb);
    enlng_gf_sq(t1, t1);
    enlng_gf_mul(z3, x1, t1);
    enlng_gf_mul(x2, aa, bb);
    enlng_gf_mul(t0, e, c121665);
    enlng_gf_add(t0, aa, t0);
    enlng_gf_mul(z2, e, t0);
  }
  enlng_gf_sel(x2, x3, swap);
  enlng_gf_sel(z2, z3, swap);
  enlng_gf_inv(z2, z2);
  enlng_gf_mul(x2, x2, z2);
  enlng_gf_pack(out, x2);
  enlng_zeroize(k, sizeof(k));
  enlng_zeroize(x2, sizeof(x2));
  enlng_zeroize(z2, sizeof(z2));
  enlng_zeroize(x3, sizeof(x3));
  enlng_zeroize(z3, sizeof(z3));
}

static inline EnlngVal enlng_builtin_x25519_keypair(void) {
  EnlngVal r = enlng_builtin_random_bytes(enlng_make_int(32));
  EnlngBytes *priv_b = r.as.bytes;
  priv_b->data[0] &= 248u;
  priv_b->data[31] &= 127u;
  priv_b->data[31] |= 64u;
  EnlngBytes *pub_b = enlng_bytes_create(32u);
  uint8_t base[32];
  memset(base, 0, sizeof(base));
  base[0] = 9u;
  enlng_x25519_scalarmult(priv_b->data, base, pub_b->data);
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "private", r);
  enlng_map_set(m, "public", enlng_make_bytes(pub_b));
  return m;
}

static inline EnlngVal enlng_builtin_x25519_shared(EnlngVal priv_v, EnlngVal peer_pub_v) {
  const uint8_t *priv = NULL, *pub = NULL;
  size_t priv_len = 0, pub_len = 0;
  enlng_as_byte_slice("x25519_shared", priv_v, &priv, &priv_len);
  enlng_as_byte_slice("x25519_shared", peer_pub_v, &pub, &pub_len);
  if (priv_len != 32u)
    enlng_throw("x25519_shared: private key must be exactly 32 bytes.");
  if (pub_len != 32u)
    enlng_throw("x25519_shared: peer public key must be exactly 32 bytes.");
  EnlngBytes *out = enlng_bytes_create(32u);
  enlng_x25519_scalarmult(priv, pub, out->data);
  return enlng_make_bytes(out);
}

/* Ed25519 (RFC 8032) */
static inline void enlng_ed_add(EnlngGf25519 p[4], const EnlngGf25519 q[4]) {
  static const EnlngGf25519 ed_d2 = {
    0xf159u, 0x26b2u, 0x9b94u, 0xebd6u, 0xb156u, 0x8283u, 0x149au, 0x00e0u,
    0xd130u, 0xeef3u, 0x80f2u, 0x198eu, 0xfce7u, 0x56dfu, 0xd9dcu, 0x2406u
  };
  EnlngGf25519 a, b, c, d, t, e, f, g, h;
  enlng_gf_sub(a, p[1], p[0]);
  enlng_gf_sub(t, q[1], q[0]);
  enlng_gf_mul(a, a, t);
  enlng_gf_add(b, p[0], p[1]);
  enlng_gf_add(t, q[0], q[1]);
  enlng_gf_mul(b, b, t);
  enlng_gf_mul(c, p[3], q[3]);
  enlng_gf_mul(c, c, ed_d2);
  enlng_gf_mul(d, p[2], q[2]);
  enlng_gf_add(d, d, d);
  enlng_gf_sub(e, b, a);
  enlng_gf_sub(f, d, c);
  enlng_gf_add(g, d, c);
  enlng_gf_add(h, b, a);
  enlng_gf_mul(p[0], e, f);
  enlng_gf_mul(p[1], h, g);
  enlng_gf_mul(p[2], g, f);
  enlng_gf_mul(p[3], e, h);
}

static inline void enlng_ed_cswap(EnlngGf25519 p[4], EnlngGf25519 q[4], uint64_t b) {
  for (int i = 0; i < 4; i++)
    enlng_gf_sel(p[i], q[i], b);
}

static inline void enlng_ed_pack(uint8_t r[32], const EnlngGf25519 p[4]) {
  EnlngGf25519 tx, ty, zi;
  uint8_t sx[32];
  enlng_gf_inv(zi, p[2]);
  enlng_gf_mul(tx, p[0], zi);
  enlng_gf_mul(ty, p[1], zi);
  enlng_gf_pack(r, ty);
  enlng_gf_pack(sx, tx);
  r[31] ^= (uint8_t)((sx[0] & 1u) << 7);
}

static inline void enlng_ed_scalarmult(EnlngGf25519 p[4], const EnlngGf25519 q[4],
                                       const uint8_t s[32]) {
  EnlngGf25519 qp[4];
  for (int i = 0; i < 4; i++)
    enlng_gf_copy(qp[i], q[i]);
  enlng_gf_zero(p[0]);
  enlng_gf_one(p[1]);
  enlng_gf_one(p[2]);
  enlng_gf_zero(p[3]);
  for (int i = 255; i >= 0; i--) {
    uint64_t b = (uint64_t)((s[i >> 3] >> (i & 7)) & 1u);
    enlng_ed_cswap(p, qp, b);
    enlng_ed_add(qp, p);
    enlng_ed_add(p, p);
    enlng_ed_cswap(p, qp, b);
  }
}

static inline void enlng_ed_scalarmult_base(EnlngGf25519 p[4], const uint8_t s[32]) {
  static const EnlngGf25519 bx = {
    0xd51au, 0x8f25u, 0x2d60u, 0xc956u, 0xa7b2u, 0x9525u, 0xc760u, 0x692cu,
    0xdc5cu, 0xfdd6u, 0xe231u, 0xc0a4u, 0x53feu, 0xcd6eu, 0x36d3u, 0x2169u
  };
  static const EnlngGf25519 by = {
    0x6658u, 0x6666u, 0x6666u, 0x6666u, 0x6666u, 0x6666u, 0x6666u, 0x6666u,
    0x6666u, 0x6666u, 0x6666u, 0x6666u, 0x6666u, 0x6666u, 0x6666u, 0x6666u
  };
  EnlngGf25519 q[4];
  enlng_gf_copy(q[0], bx);
  enlng_gf_copy(q[1], by);
  enlng_gf_one(q[2]);
  enlng_gf_mul(q[3], bx, by);
  enlng_ed_scalarmult(p, q, s);
}

static inline int enlng_ed_unpack_strict(EnlngGf25519 r[4], const uint8_t p[32]) {
  static const EnlngGf25519 ed_d = {
    0x78a3u, 0x1359u, 0x4dcau, 0x75ebu, 0xd8abu, 0x4141u, 0x0a4du, 0x0070u,
    0xe898u, 0x7779u, 0x4079u, 0x8cc7u, 0xfe73u, 0x2b6fu, 0x6ceeu, 0x5203u
  };
  static const EnlngGf25519 ed_i = {
    0xa0b0u, 0x4a0eu, 0x1b27u, 0xc4eeu, 0xe478u, 0xad2fu, 0x1806u, 0x2f43u,
    0xd7a7u, 0x3dfbu, 0x0099u, 0x2b4du, 0xdf0bu, 0x4fc1u, 0x2480u, 0x2b83u
  };
  EnlngGf25519 y_plus_19;
  for (int i = 0; i < 16; i++)
    y_plus_19[i] = (uint64_t)p[2 * i] + ((uint64_t)p[2 * i + 1] << 8);
  y_plus_19[15] &= 0x7fffULL;
  y_plus_19[0] += 19ULL;
  for (int i = 0; i < 15; i++) {
    uint64_t c = y_plus_19[i] >> 16;
    y_plus_19[i] &= 0xffffULL;
    y_plus_19[i + 1] += c;
  }
  if (y_plus_19[15] >= 0x8000ULL)
    return 0;

  EnlngGf25519 t, u, v, v3, v7, chk;
  enlng_gf_one(r[2]);
  enlng_gf_unpack(r[1], p);
  enlng_gf_sq(u, r[1]);
  enlng_gf_mul(v, u, ed_d);
  enlng_gf_sub(u, u, r[2]);
  enlng_gf_add(v, v, r[2]);

  enlng_gf_sq(t, v);
  enlng_gf_mul(v3, t, v);
  enlng_gf_sq(v7, v3);
  enlng_gf_mul(v7, v7, v);
  enlng_gf_mul(t, u, v7);
  enlng_gf_pow2523(t, t);
  enlng_gf_mul(r[0], u, v3);
  enlng_gf_mul(r[0], r[0], t);

  enlng_gf_sq(chk, r[0]);
  enlng_gf_mul(chk, chk, v);
  if (!enlng_gf_eq(chk, u)) {
    enlng_gf_mul(r[0], r[0], ed_i);
    enlng_gf_sq(chk, r[0]);
    enlng_gf_mul(chk, chk, v);
    if (!enlng_gf_eq(chk, u))
      return 0;
  }

  uint8_t sx[32];
  enlng_gf_pack(sx, r[0]);
  int sign = (p[31] >> 7) & 1;
  if (enlng_gf_is_zero(r[0]) && sign)
    return 0;
  if ((sx[0] & 1) != sign) {
    EnlngGf25519 zero;
    enlng_gf_zero(zero);
    enlng_gf_sub(r[0], zero, r[0]);
  }
  enlng_gf_mul(r[3], r[0], r[1]);
  return 1;
}

static inline int64_t enlng_ed_floor_div256(int64_t v) {
  return (v >= 0) ? (v >> 8) : -(((-v) + 255) >> 8);
}

static inline void enlng_ed_mod_l(uint8_t r[32], int64_t x[64]) {
  static const uint8_t ed_l[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x10
  };
  for (int i = 63; i >= 32; i--) {
    int64_t carry = 0;
    int j;
    for (j = i - 32; j < i - 12; j++) {
      x[j] += carry - 16 * x[i] * (int64_t)ed_l[j - (i - 32)];
      carry = enlng_ed_floor_div256(x[j] + 128);
      x[j] -= carry * 256;
    }
    x[j] += carry;
    x[i] = 0;
  }
  int64_t carry = 0;
  for (int j = 0; j < 32; j++) {
    x[j] += carry - (x[31] >> 4) * (int64_t)ed_l[j];
    carry = enlng_ed_floor_div256(x[j]);
    x[j] -= carry * 256;
  }
  for (int j = 0; j < 32; j++)
    x[j] -= carry * (int64_t)ed_l[j];
  for (int i = 0; i < 32; i++) {
    x[i + 1] += enlng_ed_floor_div256(x[i]);
    r[i] = (uint8_t)(x[i] & 255);
  }
}

static inline void enlng_ed_sc_reduce(uint8_t r[64]) {
  int64_t x[64];
  for (int i = 0; i < 64; i++)
    x[i] = (int64_t)r[i];
  enlng_ed_mod_l(r, x);
  enlng_zeroize(x, sizeof(x));
}

static inline int enlng_ed_sc_lt_l(const uint8_t s[32]) {
  static const uint8_t ed_l[32] = {
    0xed, 0xd3, 0xf5, 0x5c, 0x1a, 0x63, 0x12, 0x58,
    0xd6, 0x9c, 0xf7, 0xa2, 0xde, 0xf9, 0xde, 0x14,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x10
  };
  for (int i = 31; i >= 0; i--) {
    if (s[i] < ed_l[i])
      return 1;
    if (s[i] > ed_l[i])
      return 0;
  }
  return 0;
}

static inline void enlng_ed25519_pubkey(const uint8_t seed[32], uint8_t pub[32]) {
  uint8_t h[64];
  enlng_sha512_raw(seed, 32u, h);
  h[0] &= 248u;
  h[31] &= 63u;
  h[31] |= 64u;
  EnlngGf25519 p[4];
  enlng_ed_scalarmult_base(p, h);
  enlng_ed_pack(pub, p);
  enlng_zeroize(h, sizeof(h));
}

static inline EnlngVal enlng_builtin_ed25519_keypair(void) {
  EnlngVal r = enlng_builtin_random_bytes(enlng_make_int(32));
  EnlngBytes *pub_b = enlng_bytes_create(32u);
  enlng_ed25519_pubkey(r.as.bytes->data, pub_b->data);
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "private", r);
  enlng_map_set(m, "public", enlng_make_bytes(pub_b));
  return m;
}

static inline EnlngVal enlng_builtin_ed25519_sign(EnlngVal priv_v, EnlngVal msg_v) {
  const uint8_t *priv = NULL, *msg = NULL;
  size_t priv_len = 0, mlen = 0;
  enlng_as_byte_slice("ed25519_sign", priv_v, &priv, &priv_len);
  enlng_as_byte_slice("ed25519_sign", msg_v, &msg, &mlen);
  if (priv_len != 32u && priv_len != 64u)
    enlng_throw("ed25519_sign: private key must be 32 bytes (seed) or 64 bytes (seed || public).");

  uint8_t h[64], pub[32], r[64], k[64];
  enlng_sha512_raw(priv, 32u, h);
  h[0] &= 248u;
  h[31] &= 63u;
  h[31] |= 64u;
  EnlngGf25519 p[4];
  enlng_ed_scalarmult_base(p, h);
  enlng_ed_pack(pub, p);

  if (priv_len == 64u && !enlng_c2_ct_equal(pub, priv + 32, 32u)) {
    enlng_zeroize(h, sizeof(h));
    enlng_throw("ed25519_sign: 64-byte private key public suffix does not match seed.");
  }

  EnlngBytes *sig = enlng_bytes_create(64u);
  EnlngSha512 sc;
  enlng_sha512_init(&sc);
  enlng_sha512_update(&sc, h + 32, 32u);
  enlng_sha512_update(&sc, msg, mlen);
  enlng_sha512_final(&sc, r);
  enlng_ed_sc_reduce(r);

  enlng_ed_scalarmult_base(p, r);
  enlng_ed_pack(sig->data, p);

  enlng_sha512_init(&sc);
  enlng_sha512_update(&sc, sig->data, 32u);
  enlng_sha512_update(&sc, pub, 32u);
  enlng_sha512_update(&sc, msg, mlen);
  enlng_sha512_final(&sc, k);
  enlng_ed_sc_reduce(k);

  int64_t x[64];
  for (int i = 0; i < 64; i++)
    x[i] = 0;
  for (int i = 0; i < 32; i++)
    x[i] = (int64_t)r[i];
  for (int i = 0; i < 32; i++) {
    for (int j = 0; j < 32; j++)
      x[i + j] += (int64_t)k[i] * (int64_t)h[j];
  }
  enlng_ed_mod_l(sig->data + 32, x);
  enlng_zeroize(x, sizeof(x));
  enlng_zeroize(h, sizeof(h));
  enlng_zeroize(r, sizeof(r));
  enlng_zeroize(k, sizeof(k));
  return enlng_make_bytes(sig);
}

static inline EnlngVal enlng_builtin_ed25519_verify(EnlngVal pub_v, EnlngVal msg_v, EnlngVal sig_v) {
  const uint8_t *pub = NULL, *msg = NULL, *sig = NULL;
  size_t pub_len = 0, mlen = 0, sig_len = 0;
  enlng_as_byte_slice("ed25519_verify", pub_v, &pub, &pub_len);
  enlng_as_byte_slice("ed25519_verify", msg_v, &msg, &mlen);
  enlng_as_byte_slice("ed25519_verify", sig_v, &sig, &sig_len);
  if (pub_len != 32u || sig_len != 64u)
    return enlng_make_bool(false);
  if (!enlng_ed_sc_lt_l(sig + 32))
    return enlng_make_bool(false);

  EnlngGf25519 A[4], R_pt[4], sb[4], ka[4];
  if (!enlng_ed_unpack_strict(A, pub))
    return enlng_make_bool(false);
  if (!enlng_ed_unpack_strict(R_pt, sig))
    return enlng_make_bool(false);

  EnlngGf25519 zero;
  enlng_gf_zero(zero);
  enlng_gf_sub(A[0], zero, A[0]);
  enlng_gf_sub(A[3], zero, A[3]);

  uint8_t k[64], rcheck[32];
  EnlngSha512 sc;
  enlng_sha512_init(&sc);
  enlng_sha512_update(&sc, sig, 32u);
  enlng_sha512_update(&sc, pub, 32u);
  enlng_sha512_update(&sc, msg, mlen);
  enlng_sha512_final(&sc, k);
  enlng_ed_sc_reduce(k);

  enlng_ed_scalarmult(ka, A, k);
  enlng_ed_scalarmult_base(sb, sig + 32);
  enlng_ed_add(sb, ka);
  enlng_ed_pack(rcheck, sb);
  return enlng_make_bool(enlng_c2_ct_equal(rcheck, sig, 32u) != 0);
}

/* ==================== 7. Argon2id (RFC 9106 v0x13 type=2) ==================== */
typedef struct {
  uint64_t v[128];
} EnlngArgonBlock;

static inline uint64_t enlng_argon_fblamka(uint64_t x, uint64_t y) {
  uint64_t xl = (uint64_t)(uint32_t)x;
  uint64_t yl = (uint64_t)(uint32_t)y;
  return x + y + 2ULL * xl * yl;
}

#define ENLNG_ARGON_G(a, b, c, d) do { \
    a = enlng_argon_fblamka(a, b); d = ENLNG_C2_ROTR64(d ^ a, 32); \
    c = enlng_argon_fblamka(c, d); b = ENLNG_C2_ROTR64(b ^ c, 24); \
    a = enlng_argon_fblamka(a, b); d = ENLNG_C2_ROTR64(d ^ a, 16); \
    c = enlng_argon_fblamka(c, d); b = ENLNG_C2_ROTR64(b ^ c, 63); \
  } while (0)

static inline void enlng_argon_perm_p(uint64_t *v0, uint64_t *v1, uint64_t *v2, uint64_t *v3,
                                      uint64_t *v4, uint64_t *v5, uint64_t *v6, uint64_t *v7,
                                      uint64_t *v8, uint64_t *v9, uint64_t *v10, uint64_t *v11,
                                      uint64_t *v12, uint64_t *v13, uint64_t *v14, uint64_t *v15) {
  ENLNG_ARGON_G(*v0, *v4,  *v8, *v12);
  ENLNG_ARGON_G(*v1, *v5,  *v9, *v13);
  ENLNG_ARGON_G(*v2, *v6, *v10, *v14);
  ENLNG_ARGON_G(*v3, *v7, *v11, *v15);
  ENLNG_ARGON_G(*v0, *v5, *v10, *v15);
  ENLNG_ARGON_G(*v1, *v6, *v11, *v12);
  ENLNG_ARGON_G(*v2, *v7,  *v8, *v13);
  ENLNG_ARGON_G(*v3, *v4,  *v9, *v14);
}
#undef ENLNG_ARGON_G

static inline void enlng_argon_fill_block(const EnlngArgonBlock *prev,
                                          const EnlngArgonBlock *ref,
                                          EnlngArgonBlock *next, int with_xor) {
  EnlngArgonBlock R, Z;
  for (int i = 0; i < 128; i++)
    R.v[i] = prev->v[i] ^ ref->v[i];
  Z = R;
  for (int i = 0; i < 8; i++) {
    int b = 16 * i;
    enlng_argon_perm_p(&Z.v[b+0], &Z.v[b+1], &Z.v[b+2],  &Z.v[b+3],
                       &Z.v[b+4], &Z.v[b+5], &Z.v[b+6],  &Z.v[b+7],
                       &Z.v[b+8], &Z.v[b+9], &Z.v[b+10], &Z.v[b+11],
                       &Z.v[b+12],&Z.v[b+13],&Z.v[b+14], &Z.v[b+15]);
  }
  for (int i = 0; i < 8; i++) {
    int c = 2 * i;
    enlng_argon_perm_p(&Z.v[c+0],  &Z.v[c+1],  &Z.v[c+16], &Z.v[c+17],
                       &Z.v[c+32], &Z.v[c+33], &Z.v[c+48], &Z.v[c+49],
                       &Z.v[c+64], &Z.v[c+65], &Z.v[c+80], &Z.v[c+81],
                       &Z.v[c+96], &Z.v[c+97], &Z.v[c+112],&Z.v[c+113]);
  }
  for (int i = 0; i < 128; i++) {
    uint64_t val = R.v[i] ^ Z.v[i];
    next->v[i] = with_xor ? (next->v[i] ^ val) : val;
  }
  enlng_zeroize(&R, sizeof(R));
  enlng_zeroize(&Z, sizeof(Z));
}

static inline void enlng_argon_h_prime(const uint8_t *in, size_t inlen,
                                       uint8_t *out, uint32_t tau) {
  uint8_t le[4];
  enlng_c2_store32_le(le, tau);
  if (tau <= 64u) {
    EnlngBlake2b S;
    enlng_blake2b_init(&S, tau, NULL, 0u);
    enlng_blake2b_update(&S, le, 4u);
    enlng_blake2b_update(&S, in, inlen);
    enlng_blake2b_final(&S, out);
    return;
  }
  uint8_t vi[64];
  EnlngBlake2b S;
  enlng_blake2b_init(&S, 64u, NULL, 0u);
  enlng_blake2b_update(&S, le, 4u);
  enlng_blake2b_update(&S, in, inlen);
  enlng_blake2b_final(&S, vi);
  memcpy(out, vi, 32u);
  uint32_t out_pos = 32u;
  uint32_t rem = tau - 32u;
  while (rem > 64u) {
    enlng_blake2b_raw(vi, 64u, NULL, 0u, vi, 64u);
    memcpy(out + out_pos, vi, 32u);
    out_pos += 32u;
    rem -= 32u;
  }
  enlng_blake2b_raw(vi, 64u, NULL, 0u, out + out_pos, rem);
  enlng_zeroize(vi, sizeof(vi));
}

static inline int enlng_argon2id_raw(const uint8_t *pwd, size_t pwdlen,
                                     const uint8_t *salt, size_t saltlen,
                                     uint32_t t_cost, uint32_t m_cost, uint32_t lanes,
                                     uint8_t *out, uint32_t outlen) {
  uint32_t mem_blocks = 4u * lanes * (m_cost / (4u * lanes));
  uint32_t q = mem_blocks / lanes;
  uint32_t seg_len = q / 4u;
  EnlngArgonBlock *mem = (EnlngArgonBlock *)calloc((size_t)mem_blocks, sizeof(EnlngArgonBlock));
  if (!mem)
    return 0;

  uint8_t h0[64], le[4];
  EnlngBlake2b B;
  enlng_blake2b_init(&B, 64u, NULL, 0u);
  enlng_c2_store32_le(le, lanes);            enlng_blake2b_update(&B, le, 4u);
  enlng_c2_store32_le(le, outlen);           enlng_blake2b_update(&B, le, 4u);
  enlng_c2_store32_le(le, m_cost);           enlng_blake2b_update(&B, le, 4u);
  enlng_c2_store32_le(le, t_cost);           enlng_blake2b_update(&B, le, 4u);
  enlng_c2_store32_le(le, 0x13u);            enlng_blake2b_update(&B, le, 4u);
  enlng_c2_store32_le(le, 2u);               enlng_blake2b_update(&B, le, 4u);
  enlng_c2_store32_le(le, (uint32_t)pwdlen); enlng_blake2b_update(&B, le, 4u);
  if (pwdlen > 0 && pwd)
    enlng_blake2b_update(&B, pwd, pwdlen);
  enlng_c2_store32_le(le, (uint32_t)saltlen); enlng_blake2b_update(&B, le, 4u);
  if (saltlen > 0 && salt)
    enlng_blake2b_update(&B, salt, saltlen);
  enlng_c2_store32_le(le, 0u); enlng_blake2b_update(&B, le, 4u);
  enlng_c2_store32_le(le, 0u); enlng_blake2b_update(&B, le, 4u);
  enlng_blake2b_final(&B, h0);

  uint8_t seed[72], blk_bytes[1024];
  memcpy(seed, h0, 64u);
  for (uint32_t l = 0; l < lanes; l++) {
    enlng_c2_store32_le(seed + 68, l);
    enlng_c2_store32_le(seed + 64, 0u);
    enlng_argon_h_prime(seed, 72u, blk_bytes, 1024u);
    for (int i = 0; i < 128; i++)
      mem[l * q + 0].v[i] = enlng_c2_load64_le(blk_bytes + i * 8);
    enlng_c2_store32_le(seed + 64, 1u);
    enlng_argon_h_prime(seed, 72u, blk_bytes, 1024u);
    for (int i = 0; i < 128; i++)
      mem[l * q + 1].v[i] = enlng_c2_load64_le(blk_bytes + i * 8);
  }

  EnlngArgonBlock zero_blk, addr_blk, inp_blk, tmp_blk;
  memset(&zero_blk, 0, sizeof(zero_blk));
  memset(&addr_blk, 0, sizeof(addr_blk));
  for (uint32_t pass = 0; pass < t_cost; pass++) {
    for (uint32_t slice = 0; slice < 4u; slice++) {
      for (uint32_t lane = 0; lane < lanes; lane++) {
        int data_indep = (pass == 0 && slice < 2u);
        if (data_indep) {
          memset(&inp_blk, 0, sizeof(inp_blk));
          inp_blk.v[0] = pass;
          inp_blk.v[1] = lane;
          inp_blk.v[2] = slice;
          inp_blk.v[3] = mem_blocks;
          inp_blk.v[4] = t_cost;
          inp_blk.v[5] = 2u;
        }
        uint32_t start_idx = (pass == 0 && slice == 0) ? 2u : 0u;
        for (uint32_t idx = start_idx; idx < seg_len; idx++) {
          if (data_indep && (idx == start_idx || (idx % 128u) == 0u)) {
            inp_blk.v[6]++;
            enlng_argon_fill_block(&zero_blk, &inp_blk, &tmp_blk, 0);
            enlng_argon_fill_block(&zero_blk, &tmp_blk, &addr_blk, 0);
          }
          uint32_t curr_idx = slice * seg_len + idx;
          uint32_t curr_off = lane * q + curr_idx;
          uint32_t prev_off = (curr_idx == 0u) ? (lane * q + q - 1u) : (curr_off - 1u);
          uint64_t j12 = data_indep ? addr_blk.v[idx % 128u] : mem[prev_off].v[0];
          uint32_t j1 = (uint32_t)(j12 & 0xFFFFFFFFULL);
          uint32_t j2 = (uint32_t)(j12 >> 32);
          uint32_t ref_lane = (pass == 0 && slice == 0) ? lane : (j2 % lanes);
          uint32_t w;
          if (pass == 0) {
            if (slice == 0)
              w = idx - 1u;
            else if (ref_lane == lane)
              w = slice * seg_len + idx - 1u;
            else
              w = slice * seg_len - (idx == 0u ? 1u : 0u);
          } else {
            if (ref_lane == lane)
              w = q - seg_len + idx - 1u;
            else
              w = q - seg_len - (idx == 0u ? 1u : 0u);
          }
          uint64_t x = ((uint64_t)j1 * (uint64_t)j1) >> 32;
          uint64_t y = ((uint64_t)w * x) >> 32;
          uint64_t zz = (uint64_t)w - 1ULL - y;
          uint32_t start_pos = (pass == 0) ? 0u : ((slice == 3u) ? 0u : (slice + 1u) * seg_len);
          uint32_t ref_idx = (uint32_t)((start_pos + zz) % (uint64_t)q);
          uint32_t ref_off = ref_lane * q + ref_idx;
          enlng_argon_fill_block(&mem[prev_off], &mem[ref_off], &mem[curr_off], pass > 0);
        }
      }
    }
  }

  EnlngArgonBlock final_blk = mem[q - 1u];
  for (uint32_t l = 1; l < lanes; l++) {
    for (int i = 0; i < 128; i++)
      final_blk.v[i] ^= mem[l * q + q - 1u].v[i];
  }
  for (int i = 0; i < 128; i++)
    enlng_c2_store64_le(blk_bytes + i * 8, final_blk.v[i]);
  enlng_argon_h_prime(blk_bytes, 1024u, out, outlen);

  enlng_zeroize(mem, (size_t)mem_blocks * sizeof(EnlngArgonBlock));
  free(mem);
  enlng_zeroize(h0, sizeof(h0));
  enlng_zeroize(seed, sizeof(seed));
  enlng_zeroize(blk_bytes, sizeof(blk_bytes));
  enlng_zeroize(&addr_blk, sizeof(addr_blk));
  enlng_zeroize(&inp_blk, sizeof(inp_blk));
  enlng_zeroize(&tmp_blk, sizeof(tmp_blk));
  enlng_zeroize(&final_blk, sizeof(final_blk));
  return 1;
}

static inline EnlngVal enlng_builtin_argon2id(EnlngVal pwd_v, EnlngVal salt_v,
                                              EnlngVal time_v, EnlngVal mem_v,
                                              EnlngVal para_v, EnlngVal hlen_v) {
  const uint8_t *pwd = NULL, *salt = NULL;
  size_t pwd_len = 0, salt_len = 0;
  enlng_as_byte_slice("argon2id", pwd_v, &pwd, &pwd_len);
  enlng_as_byte_slice("argon2id", salt_v, &salt, &salt_len);
  int64_t t_cost = enlng_need_whole("argon2id", time_v);
  int64_t mem_kib = enlng_need_whole("argon2id", mem_v);
  int64_t para = enlng_need_whole("argon2id", para_v);
  int64_t hlen = enlng_need_whole("argon2id", hlen_v);

  if (t_cost < 1 || t_cost > 100)
    enlng_throw("argon2id: time_cost must be between 1 and 100.");
  if (para < 1 || para > 16)
    enlng_throw("argon2id: parallelism must be between 1 and 16.");
  if (mem_kib < 8 * para || mem_kib > 262144)
    enlng_throw("argon2id: mem_kib must be between 8 * parallelism and 262144.");
  if (hlen < 4 || hlen > 1024)
    enlng_throw("argon2id: hash_len must be between 4 and 1024.");
  if (pwd_len > (size_t)0xFFFFFFFFu || salt_len > (size_t)0xFFFFFFFFu)
    enlng_throw("argon2id: password or salt exceeds 4 GiB limit.");

  EnlngBytes *out = enlng_bytes_create((size_t)hlen);
  if (!enlng_argon2id_raw(pwd, pwd_len, salt, salt_len,
                          (uint32_t)t_cost, (uint32_t)mem_kib, (uint32_t)para,
                          out->data, (uint32_t)hlen)) {
    enlng_out_of_memory((size_t)mem_kib * 1024u);
  }
  return enlng_make_bytes(out);
}

#endif /* ENLNG_WAVE1_CRYPTO_V2_INC */
static inline EnlngVal enlng_builtin_hex_encode(EnlngVal text) {
  const unsigned char *s = (const unsigned char *)enlng_need_text("hex_encode", text);
  size_t n = strlen((const char *)s);
  char *r = (char *)malloc(n * 2 + 1);
  for (size_t i = 0; i < n; i++)
    snprintf(r + i * 2, 3, "%02x", s[i]);
  EnlngVal v = enlng_make_string(r);
  free(r);
  return v;
}

static inline EnlngVal enlng_builtin_base64_encode(EnlngVal text) {
  static const char tb[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  const unsigned char *s = (const unsigned char *)enlng_need_text("base64_encode", text);
  size_t n = strlen((const char *)s);
  char *r = (char *)malloc((n + 2) / 3 * 4 + 1);
  size_t o = 0;
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)s[i] << 16;
    if (i + 1 < n) v |= (uint32_t)s[i + 1] << 8;
    if (i + 2 < n) v |= s[i + 2];
    r[o++] = tb[(v >> 18) & 63];
    r[o++] = tb[(v >> 12) & 63];
    r[o++] = i + 1 < n ? tb[(v >> 6) & 63] : '=';
    r[o++] = i + 2 < n ? tb[v & 63] : '=';
  }
  r[o] = '\0';
  EnlngVal v = enlng_make_string(r);
  free(r);
  return v;
}

static inline EnlngVal enlng_builtin_base64_decode(EnlngVal text) {
  const char *s = enlng_need_text("base64_decode", text);
  size_t n = strlen(s);
  char *r = (char *)malloc(n / 4 * 3 + 4);
  size_t o = 0;
  uint32_t acc = 0;
  int bits = 0;
  for (size_t i = 0; i < n; i++) {
    char c = s[i];
    int v;
    if (c >= 'A' && c <= 'Z') v = c - 'A';
    else if (c >= 'a' && c <= 'z') v = c - 'a' + 26;
    else if (c >= '0' && c <= '9') v = c - '0' + 52;
    else if (c == '+') v = 62;
    else if (c == '/') v = 63;
    else if (c == '=' || c == '\n' || c == '\r' || c == ' ') continue;
    else {
      free(r);
      enlng_throw("This is not valid base64 text.");
      return enlng_make_null();
    }
    acc = (acc << 6) | (uint32_t)v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      r[o++] = (char)((acc >> bits) & 0xFF);
    }
  }
  r[o] = '\0';
  EnlngVal v = enlng_make_string(r);
  free(r);
  return v;
}

static inline EnlngVal enlng_builtin_uuid(void) {
  enlng_seed_once();
  unsigned char b[16];
  for (int i = 0; i < 16; i++)
    b[i] = (unsigned char)(rand() & 0xFF);
  b[6] = (unsigned char)((b[6] & 0x0F) | 0x40);
  b[8] = (unsigned char)((b[8] & 0x3F) | 0x80);
  char out[40];
  snprintf(out, sizeof(out), "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
           b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[8], b[9], b[10],
           b[11], b[12], b[13], b[14], b[15]);
  return enlng_make_string(out);
}

/* --- Paths and the system --- */
static inline EnlngVal enlng_builtin_path_join(EnlngVal a, EnlngVal b) {
  const char *x = enlng_need_text("path_join", a), *y = enlng_need_text("path_join", b);
  size_t lx = strlen(x);
  if (lx == 0)
    return b;
  if (y[0] == '/' || y[0] == '\\' || (y[0] && y[1] == ':'))
    return b;
  char *r = (char *)malloc(lx + strlen(y) + 2);
  strcpy(r, x);
  if (x[lx - 1] != '/' && x[lx - 1] != '\\')
    strcat(r, "/");
  strcat(r, y);
  EnlngVal v = enlng_make_string(r);
  free(r);
  return v;
}

static inline size_t enlng_last_sep(const char *s) {
  size_t cut = 0;
  bool found = false;
  for (size_t i = 0; s[i]; i++)
    if (s[i] == '/' || s[i] == '\\') {
      cut = i;
      found = true;
    }
  return found ? cut + 1 : 0;
}

static inline EnlngVal enlng_builtin_path_basename(EnlngVal p) {
  const char *s = enlng_need_text("path_basename", p);
  return enlng_make_string(s + enlng_last_sep(s));
}

static inline EnlngVal enlng_builtin_path_dirname(EnlngVal p) {
  const char *s = enlng_need_text("path_dirname", p);
  size_t cut = enlng_last_sep(s);
  if (cut > 1)
    cut--;
  char *r = (char *)malloc(cut + 1);
  memcpy(r, s, cut);
  r[cut] = '\0';
  EnlngVal v = enlng_make_string(r);
  free(r);
  return v;
}

/* ".txt" for "notes/a.txt"; empty text when there is none */
static inline EnlngVal enlng_builtin_path_extension(EnlngVal p) {
  const char *s = enlng_need_text("path_extension", p);
  const char *base = s + enlng_last_sep(s);
  const char *dot = strrchr(base, '.');
  return enlng_make_string(dot && dot != base ? dot : "");
}

static inline EnlngVal enlng_builtin_current_folder(void) {
  char buf[4096];
#ifdef _WIN32
  DWORD n = GetCurrentDirectoryA(sizeof(buf), buf);
  if (n == 0 || n >= sizeof(buf))
    return enlng_make_string("");
  for (char *q = buf; *q; q++)
    if (*q == '\\')
      *q = '/';
#else
  if (!getcwd(buf, sizeof(buf)))
    return enlng_make_string("");
#endif
  return enlng_make_string(buf);
}

static inline EnlngVal enlng_builtin_os_name(void) {
#ifdef _WIN32
  return enlng_make_string("windows");
#elif defined(__APPLE__)
  return enlng_make_string("mac");
#else
  return enlng_make_string("linux");
#endif
}

static inline EnlngVal enlng_builtin_file_size(EnlngVal p) {
  FILE *f = fopen(enlng_need_text("file_size", p), "rb");
  if (!f)
    return enlng_make_int(-1);
  fseek(f, 0, SEEK_END);
  long n = ftell(f);
  fclose(f);
  return enlng_make_int(n);
}

#ifndef ENLNG_WAVE1_COMPRESS_FORMATS_INC
#define ENLNG_WAVE1_COMPRESS_FORMATS_INC

#ifndef ENLNG_DECOMPRESS_MAX_OUT
#define ENLNG_DECOMPRESS_MAX_OUT 67108864u /* 64 MiB */
#endif

#ifndef ENLNG_FMT_MAX_DEPTH
#define ENLNG_FMT_MAX_DEPTH 64
#endif


/* --- Internal Growable Byte Buffer --- */
typedef struct {
  uint8_t *data;
  size_t len;
  size_t cap;
} W1Buf;

static inline void w1_buf_free(W1Buf *b) {
  free(b->data);
  b->data = NULL;
  b->len = 0;
  b->cap = 0;
}

static inline bool w1_buf_reserve(W1Buf *b, size_t extra, size_t max_cap) {
  if (extra > max_cap || b->len > max_cap - extra)
    return false;
  size_t need = b->len + extra;
  if (need <= b->cap)
    return true;
  size_t ncap = b->cap ? b->cap : 256u;
  while (ncap < need) {
    if (ncap > max_cap / 2u) {
      ncap = max_cap;
      break;
    }
    ncap *= 2u;
  }
  if (ncap < need)
    ncap = need;
  uint8_t *nb = (uint8_t *)realloc(b->data, ncap);
  if (!nb)
    return false;
  b->data = nb;
  b->cap = ncap;
  return true;
}

static inline bool w1_buf_push(W1Buf *b, uint8_t ch, size_t max_cap) {
  if (!w1_buf_reserve(b, 1u, max_cap))
    return false;
  b->data[b->len++] = ch;
  return true;
}

static inline bool w1_buf_append(W1Buf *b, const void *src, size_t n, size_t max_cap) {
  if (n == 0)
    return true;
  if (!w1_buf_reserve(b, n, max_cap))
    return false;
  memcpy(b->data + b->len, src, n);
  b->len += n;
  return true;
}

static inline bool w1_buf_puts(W1Buf *b, const char *s, size_t max_cap) {
  return w1_buf_append(b, s, strlen(s), max_cap);
}

static inline bool w1_buf_put_u16_le(W1Buf *b, uint16_t v, size_t max_cap) {
  uint8_t tmp[2];
  tmp[0] = (uint8_t)(v & 0xFFu);
  tmp[1] = (uint8_t)((v >> 8) & 0xFFu);
  return w1_buf_append(b, tmp, 2u, max_cap);
}

static inline bool w1_buf_put_u32_le(W1Buf *b, uint32_t v, size_t max_cap) {
  uint8_t tmp[4];
  tmp[0] = (uint8_t)(v & 0xFFu);
  tmp[1] = (uint8_t)((v >> 8) & 0xFFu);
  tmp[2] = (uint8_t)((v >> 16) & 0xFFu);
  tmp[3] = (uint8_t)((v >> 24) & 0xFFu);
  return w1_buf_append(b, tmp, 4u, max_cap);
}

static inline uint16_t w1_rd_u16_le(const uint8_t *p) {
  return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static inline uint32_t w1_rd_u32_le(const uint8_t *p) {
  return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
         ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline EnlngMap *w1_need_map(const char *fn, EnlngVal v) {
  if (v.type == ENLNG_VAL_MAP && v.as.m)
    return v.as.m;
  char msg[200];
  snprintf(msg, sizeof(msg), "'%s' needs a map, but got %s.", fn, enlng_kind(v));
  enlng_throw(msg);
  return NULL;
}

static inline EnlngVal w1_bytes_from_w1buf(W1Buf *b) {
  if (b->len > ENLNG_BYTES_MAX_CAP) {
    w1_buf_free(b);
    enlng_throw("Byte buffer exceeds the 256 MB size limit.");
  }
  EnlngBytes *out = enlng_bytes_create(b->len);
  if (b->len > 0 && b->data)
    memcpy(out->data, b->data, b->len);
  w1_buf_free(b);
  return enlng_make_bytes(out);
}

/* =====================================================================
 * 1. RFC 1951 DEFLATE (Compressor + Full Dynamic/Fixed/Stored Inflater)
 * ===================================================================== */

typedef struct {
  const uint8_t *in;
  size_t len;
  size_t pos;
  uint32_t bitbuf;
  int bitcnt;
} W1BitReader;

static inline bool w1_br_ensure(W1BitReader *br, int nbits) {
  while (br->bitcnt < nbits) {
    if (br->pos >= br->len)
      return false;
    br->bitbuf |= ((uint32_t)br->in[br->pos++]) << br->bitcnt;
    br->bitcnt += 8;
  }
  return true;
}

static inline bool w1_br_read(W1BitReader *br, int nbits, uint32_t *out) {
  if (nbits == 0) {
    *out = 0;
    return true;
  }
  if (!w1_br_ensure(br, nbits))
    return false;
  *out = br->bitbuf & ((1u << nbits) - 1u);
  br->bitbuf >>= nbits;
  br->bitcnt -= nbits;
  return true;
}

static inline void w1_br_align_byte(W1BitReader *br) {
  int drop = br->bitcnt & 7;
  br->bitbuf >>= drop;
  br->bitcnt -= drop;
}

static inline bool w1_br_read_bytes(W1BitReader *br, uint8_t *dst, size_t n) {
  w1_br_align_byte(br);
  size_t got = 0;
  while (got < n && br->bitcnt >= 8) {
    dst[got++] = (uint8_t)(br->bitbuf & 0xFFu);
    br->bitbuf >>= 8;
    br->bitcnt -= 8;
  }
  size_t rem = n - got;
  if (rem > br->len - br->pos)
    return false;
  if (rem > 0) {
    memcpy(dst + got, br->in + br->pos, rem);
    br->pos += rem;
  }
  return true;
}

static inline size_t w1_br_bytes_consumed(const W1BitReader *br) {
  return br->pos - (size_t)(br->bitcnt / 8);
}

typedef struct {
  int16_t counts[16];
  int16_t symbols[288];
  int num_syms;
} W1Huff;

static inline bool w1_huff_build(W1Huff *h, const uint8_t *lens, int nsyms,
                                 bool allow_empty, char *err, size_t errsz) {
  int16_t offs[16];
  memset(h, 0, sizeof(*h));
  for (int i = 0; i < nsyms; i++) {
    if (lens[i] > 15u) {
      snprintf(err, errsz, "invalid Huffman code length (%u).", (unsigned)lens[i]);
      return false;
    }
    h->counts[lens[i]]++;
  }
  h->num_syms = nsyms - (int)h->counts[0];
  if (h->num_syms == 0) {
    if (allow_empty)
      return true;
    snprintf(err, errsz, "empty Huffman code table.");
    return false;
  }
  int left = 1;
  for (int len = 1; len <= 15; len++) {
    left <<= 1;
    left -= (int)h->counts[len];
    if (left < 0) {
      snprintf(err, errsz, "oversubscribed Huffman tree.");
      return false;
    }
  }
  if (left > 0 && !(h->num_syms == 1 && h->counts[1] == 1)) {
    snprintf(err, errsz, "incomplete Huffman tree.");
    return false;
  }
  offs[1] = 0;
  for (int len = 1; len < 15; len++)
    offs[len + 1] = (int16_t)(offs[len] + h->counts[len]);
  for (int sym = 0; sym < nsyms; sym++) {
    if (lens[sym] != 0)
      h->symbols[offs[lens[sym]]++] = (int16_t)sym;
  }
  return true;
}

static inline bool w1_huff_decode(W1BitReader *br, const W1Huff *h, int *sym_out) {
  int code = 0;
  int first = 0;
  int index = 0;
  for (int len = 1; len <= 15; len++) {
    uint32_t bit = 0;
    if (!w1_br_read(br, 1, &bit))
      return false;
    code |= (int)bit;
    int count = (int)h->counts[len];
    if (code - count < first) {
      *sym_out = (int)h->symbols[index + (code - first)];
      return true;
    }
    index += count;
    first += count;
    first <<= 1;
    code <<= 1;
  }
  return false;
}

static inline bool w1_deflate_decompress_raw(const uint8_t *in, size_t in_len,
                                             W1Buf *out, size_t *consumed_out,
                                             char *err, size_t errsz) {
  static const uint16_t len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
  };
  static const uint8_t len_extra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
  };
  static const uint16_t dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
  };
  static const uint8_t dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
  };
  static const uint8_t cl_order[19] = {
    16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15
  };

  memset(out, 0, sizeof(*out));
  W1BitReader br;
  br.in = in;
  br.len = in_len;
  br.pos = 0;
  br.bitbuf = 0;
  br.bitcnt = 0;

  uint32_t bfinal = 0;
  do {
    uint32_t btype = 0;
    if (!w1_br_read(&br, 1, &bfinal) || !w1_br_read(&br, 2, &btype)) {
      snprintf(err, errsz, "truncated deflate block header.");
      goto fail;
    }
    if (btype == 3u) {
      snprintf(err, errsz, "invalid deflate block type (BTYPE=11).");
      goto fail;
    }
    if (btype == 0u) {
      uint8_t hdr[4];
      if (!w1_br_read_bytes(&br, hdr, 4u)) {
        snprintf(err, errsz, "truncated stored deflate block.");
        goto fail;
      }
      uint16_t blen = w1_rd_u16_le(hdr);
      uint16_t bnlen = w1_rd_u16_le(hdr + 2);
      if ((uint16_t)(blen ^ bnlen) != 0xFFFFu) {
        snprintf(err, errsz, "corrupt stored deflate block length checksum.");
        goto fail;
      }
      if (out->len > (size_t)ENLNG_DECOMPRESS_MAX_OUT - (size_t)blen) {
        snprintf(err, errsz, "decompressed output exceeds 64 MiB limit.");
        goto fail;
      }
      if (!w1_buf_reserve(out, (size_t)blen, (size_t)ENLNG_DECOMPRESS_MAX_OUT)) {
        snprintf(err, errsz, "out of memory during deflate decompression.");
        goto fail;
      }
      if (blen > 0 && !w1_br_read_bytes(&br, out->data + out->len, (size_t)blen)) {
        snprintf(err, errsz, "truncated stored deflate block payload.");
        goto fail;
      }
      out->len += (size_t)blen;
      continue;
    }

    W1Huff lit_h, dist_h;
    if (btype == 1u) {
      uint8_t ll[288], dl[32];
      for (int i = 0; i <= 143; i++) ll[i] = 8;
      for (int i = 144; i <= 255; i++) ll[i] = 9;
      for (int i = 256; i <= 279; i++) ll[i] = 7;
      for (int i = 280; i <= 287; i++) ll[i] = 8;
      for (int i = 0; i < 32; i++) dl[i] = 5;
      if (!w1_huff_build(&lit_h, ll, 288, false, err, errsz) ||
          !w1_huff_build(&dist_h, dl, 32, false, err, errsz))
        goto fail;
    } else {
      uint32_t hlit_r = 0, hdist_r = 0, hclen_r = 0;
      if (!w1_br_read(&br, 5, &hlit_r) ||
          !w1_br_read(&br, 5, &hdist_r) ||
          !w1_br_read(&br, 4, &hclen_r)) {
        snprintf(err, errsz, "truncated dynamic Huffman header.");
        goto fail;
      }
      int hlit = (int)hlit_r + 257;
      int hdist = (int)hdist_r + 1;
      int hclen = (int)hclen_r + 4;
      if (hlit > 286 || hdist > 32) {
        snprintf(err, errsz, "invalid dynamic Huffman table counts.");
        goto fail;
      }
      uint8_t cl_lens[19];
      memset(cl_lens, 0, sizeof(cl_lens));
      for (int i = 0; i < hclen; i++) {
        uint32_t v = 0;
        if (!w1_br_read(&br, 3, &v)) {
          snprintf(err, errsz, "truncated dynamic code-length table.");
          goto fail;
        }
        cl_lens[cl_order[i]] = (uint8_t)v;
      }
      W1Huff cl_h;
      if (!w1_huff_build(&cl_h, cl_lens, 19, false, err, errsz))
        goto fail;
      uint8_t all_lens[286 + 32];
      int total = hlit + hdist;
      int idx = 0;
      while (idx < total) {
        int sym = 0;
        if (!w1_huff_decode(&br, &cl_h, &sym)) {
          snprintf(err, errsz, "invalid dynamic code-length symbol.");
          goto fail;
        }
        if (sym < 16) {
          all_lens[idx++] = (uint8_t)sym;
        } else {
          uint8_t val = 0;
          int rep = 0;
          uint32_t ex = 0;
          if (sym == 16) {
            if (idx == 0 || !w1_br_read(&br, 2, &ex)) {
              snprintf(err, errsz, "invalid repeat code 16 in dynamic Huffman header.");
              goto fail;
            }
            val = all_lens[idx - 1];
            rep = 3 + (int)ex;
          } else if (sym == 17) {
            if (!w1_br_read(&br, 3, &ex)) {
              snprintf(err, errsz, "truncated repeat code 17.");
              goto fail;
            }
            rep = 3 + (int)ex;
          } else {
            if (!w1_br_read(&br, 7, &ex)) {
              snprintf(err, errsz, "truncated repeat code 18.");
              goto fail;
            }
            rep = 11 + (int)ex;
          }
          if (idx + rep > total) {
            snprintf(err, errsz, "dynamic Huffman code lengths overflow table size.");
            goto fail;
          }
          for (int r = 0; r < rep; r++)
            all_lens[idx++] = val;
        }
      }
      if (all_lens[256] == 0) {
        snprintf(err, errsz, "dynamic Huffman literal table missing end-of-block (256).");
        goto fail;
      }
      if (!w1_huff_build(&lit_h, all_lens, hlit, false, err, errsz) ||
          !w1_huff_build(&dist_h, all_lens + hlit, hdist, true, err, errsz))
        goto fail;
    }

    for (;;) {
      int sym = 0;
      if (!w1_huff_decode(&br, &lit_h, &sym)) {
        snprintf(err, errsz, "corrupt or truncated deflate literal/length symbol.");
        goto fail;
      }
      if (sym < 256) {
        if (out->len >= (size_t)ENLNG_DECOMPRESS_MAX_OUT) {
          snprintf(err, errsz, "decompressed output exceeds 64 MiB limit.");
          goto fail;
        }
        if (!w1_buf_push(out, (uint8_t)sym, (size_t)ENLNG_DECOMPRESS_MAX_OUT)) {
          snprintf(err, errsz, "out of memory during deflate decompression.");
          goto fail;
        }
      } else if (sym == 256) {
        break;
      } else {
        if (sym > 285) {
          snprintf(err, errsz, "invalid deflate length symbol (%d).", sym);
          goto fail;
        }
        int lidx = sym - 257;
        uint32_t lex = 0;
        if (!w1_br_read(&br, (int)len_extra[lidx], &lex)) {
          snprintf(err, errsz, "truncated deflate match length.");
          goto fail;
        }
        size_t match_len = (size_t)len_base[lidx] + (size_t)lex;
        if (dist_h.num_syms == 0) {
          snprintf(err, errsz, "deflate match encountered with empty distance tree.");
          goto fail;
        }
        int dsym = 0;
        if (!w1_huff_decode(&br, &dist_h, &dsym) || dsym >= 30) {
          snprintf(err, errsz, "invalid deflate distance symbol.");
          goto fail;
        }
        uint32_t dex = 0;
        if (!w1_br_read(&br, (int)dist_extra[dsym], &dex)) {
          snprintf(err, errsz, "truncated deflate match distance.");
          goto fail;
        }
        size_t dist = (size_t)dist_base[dsym] + (size_t)dex;
        if (dist == 0 || dist > out->len) {
          snprintf(err, errsz, "invalid deflate back-reference distance (%lu > %lu).",
                   (unsigned long)dist, (unsigned long)out->len);
          goto fail;
        }
        if (match_len > (size_t)ENLNG_DECOMPRESS_MAX_OUT - out->len) {
          snprintf(err, errsz, "decompressed output exceeds 64 MiB limit.");
          goto fail;
        }
        if (!w1_buf_reserve(out, match_len, (size_t)ENLNG_DECOMPRESS_MAX_OUT)) {
          snprintf(err, errsz, "out of memory during deflate decompression.");
          goto fail;
        }
        /* Strict byte-by-byte copy for overlapping RLE matches (zero UB). */
        for (size_t k = 0; k < match_len; k++)
          out->data[out->len + k] = out->data[out->len + k - dist];
        out->len += match_len;
      }
    }
  } while (!bfinal);

  if (consumed_out)
    *consumed_out = w1_br_bytes_consumed(&br);
  return true;

fail:
  w1_buf_free(out);
  return false;
}

typedef struct {
  W1Buf buf;
  uint32_t bitbuf;
  int bitcnt;
  size_t max_cap;
  bool oom;
} W1BitWriter;

static inline void w1_bw_put(W1BitWriter *bw, uint32_t val, int nbits) {
  if (bw->oom || nbits <= 0)
    return;
  bw->bitbuf |= (val & ((1u << nbits) - 1u)) << bw->bitcnt;
  bw->bitcnt += nbits;
  while (bw->bitcnt >= 8) {
    if (!w1_buf_push(&bw->buf, (uint8_t)(bw->bitbuf & 0xFFu), bw->max_cap)) {
      bw->oom = true;
      return;
    }
    bw->bitbuf >>= 8;
    bw->bitcnt -= 8;
  }
}

static inline void w1_bw_put_huff(W1BitWriter *bw, uint32_t code, int nbits) {
  uint32_t rev = 0;
  for (int i = 0; i < nbits; i++)
    rev = (rev << 1) | ((code >> i) & 1u);
  w1_bw_put(bw, rev, nbits);
}

static inline void w1_bw_flush(W1BitWriter *bw) {
  if (bw->oom)
    return;
  if (bw->bitcnt > 0) {
    if (!w1_buf_push(&bw->buf, (uint8_t)(bw->bitbuf & 0xFFu), bw->max_cap)) {
      bw->oom = true;
      return;
    }
    bw->bitbuf = 0;
    bw->bitcnt = 0;
  }
}

static inline void w1_emit_fixed_lit(W1BitWriter *bw, uint8_t b) {
  if (b <= 143u)
    w1_bw_put_huff(bw, 0x30u + (uint32_t)b, 8);
  else
    w1_bw_put_huff(bw, 0x190u + (uint32_t)(b - 144u), 9);
}

static inline void w1_emit_fixed_match(W1BitWriter *bw, size_t len, size_t dist) {
  static const uint16_t len_base[29] = {
    3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31,
    35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258
  };
  static const uint8_t len_extra[29] = {
    0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2,
    3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0
  };
  static const uint16_t dist_base[30] = {
    1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193,
    257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577
  };
  static const uint8_t dist_extra[30] = {
    0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6,
    7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13
  };
  int lidx = 28;
  while (lidx > 0 && len < (size_t)len_base[lidx])
    lidx--;
  int sym = 257 + lidx;
  if (sym <= 279)
    w1_bw_put_huff(bw, (uint32_t)(sym - 256), 7);
  else
    w1_bw_put_huff(bw, 0xC0u + (uint32_t)(sym - 280), 8);
  if (len_extra[lidx] > 0)
    w1_bw_put(bw, (uint32_t)(len - (size_t)len_base[lidx]), (int)len_extra[lidx]);

  int didx = 29;
  while (didx > 0 && dist < (size_t)dist_base[didx])
    didx--;
  w1_bw_put_huff(bw, (uint32_t)didx, 5);
  if (dist_extra[didx] > 0)
    w1_bw_put(bw, (uint32_t)(dist - (size_t)dist_base[didx]), (int)dist_extra[didx]);
}

static inline bool w1_deflate_compress_raw(const uint8_t *in, size_t in_len,
                                           W1Buf *out, char *err, size_t errsz) {
  memset(out, 0, sizeof(*out));
  size_t max_cap = (size_t)ENLNG_BYTES_MAX_CAP;
  size_t stored_blocks = (in_len == 0) ? 1u : (in_len + 65534u) / 65535u;
  size_t stored_len = in_len + stored_blocks * 5u;

  W1BitWriter bw;
  memset(&bw, 0, sizeof(bw));
  bw.max_cap = max_cap;

  /* BFINAL=1, BTYPE=01 (fixed Huffman) */
  w1_bw_put(&bw, 1u, 1);
  w1_bw_put(&bw, 1u, 2);

  if (in_len > 0 && in) {
    enum { W1_WIN = 32768, W1_WMASK = 32767, W1_HSIZE = 32768, W1_HMASK = 32767, W1_MAXCHAIN = 64 };
    int32_t *head = (int32_t *)malloc(sizeof(int32_t) * W1_HSIZE);
    int32_t *prev = (int32_t *)malloc(sizeof(int32_t) * W1_WIN);
    if (!head || !prev) {
      free(head);
      free(prev);
      w1_buf_free(&bw.buf);
      snprintf(err, errsz, "out of memory allocating LZ77 window.");
      return false;
    }
    for (size_t i = 0; i < W1_HSIZE; i++) head[i] = -1;
    for (size_t i = 0; i < W1_WIN; i++) prev[i] = -1;

    size_t pos = 0;
    while (pos < in_len && !bw.oom) {
      size_t best_len = 0;
      size_t best_dist = 0;
      if (pos + 2u < in_len) {
        uint32_t h = (((uint32_t)in[pos] << 10) ^ ((uint32_t)in[pos + 1] << 5) ^ (uint32_t)in[pos + 2]) & W1_HMASK;
        int32_t cur = head[h];
        prev[pos & W1_WMASK] = cur;
        head[h] = (int32_t)pos;

        size_t max_m = in_len - pos;
        if (max_m > 258u) max_m = 258u;
        int chain = 0;
        while (cur >= 0 && chain < W1_MAXCHAIN) {
          size_t cpos = (size_t)cur;
          size_t dist = pos - cpos;
          if (dist > W1_WIN)
            break;
          if (in[cpos] == in[pos] && in[cpos + 1] == in[pos + 1] && in[cpos + 2] == in[pos + 2]) {
            size_t mlen = 3u;
            while (mlen < max_m && in[cpos + mlen] == in[pos + mlen])
              mlen++;
            if (mlen > best_len) {
              best_len = mlen;
              best_dist = dist;
              if (best_len == 258u)
                break;
            }
          }
          cur = prev[cpos & W1_WMASK];
          chain++;
        }
      }
      if (best_len >= 3u) {
        w1_emit_fixed_match(&bw, best_len, best_dist);
        for (size_t k = 1; k < best_len; k++) {
          size_t p = pos + k;
          if (p + 2u < in_len) {
            uint32_t h2 = (((uint32_t)in[p] << 10) ^ ((uint32_t)in[p + 1] << 5) ^ (uint32_t)in[p + 2]) & W1_HMASK;
            prev[p & W1_WMASK] = head[h2];
            head[h2] = (int32_t)p;
          }
        }
        pos += best_len;
      } else {
        w1_emit_fixed_lit(&bw, in[pos]);
        pos++;
      }
    }
    free(head);
    free(prev);
  }

  /* EOB = 256 (7 bits of 0) */
  w1_bw_put_huff(&bw, 0u, 7);
  w1_bw_flush(&bw);

  if (!bw.oom && bw.buf.len <= stored_len) {
    *out = bw.buf;
    return true;
  }

  /* Automatic stored-block (BTYPE=00) fallback when fixed Huffman expands past stored size */
  w1_buf_free(&bw.buf);
  W1Buf stored = {NULL, 0, 0};
  if (!w1_buf_reserve(&stored, stored_len, max_cap)) {
    snprintf(err, errsz, "out of memory building stored deflate blocks.");
    return false;
  }
  if (in_len == 0) {
    uint8_t blk[5] = {0x01u, 0x00u, 0x00u, 0xFFu, 0xFFu};
    w1_buf_append(&stored, blk, 5u, max_cap);
  } else {
    size_t off = 0;
    while (off < in_len) {
      size_t chunk = in_len - off;
      if (chunk > 65535u) chunk = 65535u;
      bool last = (off + chunk == in_len);
      uint16_t len16 = (uint16_t)chunk;
      uint16_t nlen16 = (uint16_t)(~len16);
      w1_buf_push(&stored, last ? 0x01u : 0x00u, max_cap);
      w1_buf_put_u16_le(&stored, len16, max_cap);
      w1_buf_put_u16_le(&stored, nlen16, max_cap);
      w1_buf_append(&stored, in + off, chunk, max_cap);
      off += chunk;
    }
  }
  *out = stored;
  return true;
}

static inline EnlngVal enlng_builtin_deflate_compress(EnlngVal data_val) {
  const uint8_t *p = NULL;
  size_t len = 0;
  enlng_as_byte_slice("deflate_compress", data_val, &p, &len);
  W1Buf out;
  char err[256];
  if (!w1_deflate_compress_raw(p, len, &out, err, sizeof(err))) {
    char msg[300];
    snprintf(msg, sizeof(msg), "deflate_compress: %s", err);
    enlng_throw(msg);
  }
  return w1_bytes_from_w1buf(&out);
}

static inline EnlngVal enlng_builtin_deflate_decompress(EnlngVal data_val) {
  const uint8_t *p = NULL;
  size_t len = 0;
  enlng_as_byte_slice("deflate_decompress", data_val, &p, &len);
  W1Buf out;
  char err[256];
  size_t consumed = 0;
  if (!w1_deflate_decompress_raw(p, len, &out, &consumed, err, sizeof(err))) {
    char msg[300];
    snprintf(msg, sizeof(msg), "deflate_decompress: %s", err);
    enlng_throw(msg);
  }
  return w1_bytes_from_w1buf(&out);
}

/* =====================================================================
 * 2. RFC 1952 GZIP
 * ===================================================================== */

static inline EnlngVal enlng_builtin_gzip_compress(EnlngVal data_val) {
  const uint8_t *p = NULL;
  size_t len = 0;
  enlng_as_byte_slice("gzip_compress", data_val, &p, &len);
  W1Buf defl;
  char err[256];
  if (!w1_deflate_compress_raw(p, len, &defl, err, sizeof(err))) {
    char msg[300];
    snprintf(msg, sizeof(msg), "gzip_compress: %s", err);
    enlng_throw(msg);
  }
  W1Buf out = {NULL, 0, 0};
  uint8_t hdr[10] = {0x1Fu, 0x8Bu, 0x08u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0xFFu};
  uint32_t crc = enlng_crc32_raw(p, len);
  uint32_t isize = (uint32_t)(len & 0xFFFFFFFFu);
  if (!w1_buf_append(&out, hdr, 10u, (size_t)ENLNG_BYTES_MAX_CAP) ||
      !w1_buf_append(&out, defl.data, defl.len, (size_t)ENLNG_BYTES_MAX_CAP) ||
      !w1_buf_put_u32_le(&out, crc, (size_t)ENLNG_BYTES_MAX_CAP) ||
      !w1_buf_put_u32_le(&out, isize, (size_t)ENLNG_BYTES_MAX_CAP)) {
    w1_buf_free(&defl);
    w1_buf_free(&out);
    enlng_throw("gzip_compress: out of memory.");
  }
  w1_buf_free(&defl);
  return w1_bytes_from_w1buf(&out);
}

static inline EnlngVal enlng_builtin_gzip_decompress(EnlngVal data_val) {
  const uint8_t *p = NULL;
  size_t len = 0;
  enlng_as_byte_slice("gzip_decompress", data_val, &p, &len);
  if (len < 18u)
    enlng_throw("gzip_decompress: truncated gzip stream.");
  if (p[0] != 0x1Fu || p[1] != 0x8Bu || p[2] != 0x08u)
    enlng_throw("gzip_decompress: invalid gzip magic or compression method.");
  uint8_t flg = p[3];
  if ((flg & 0xE0u) != 0u)
    enlng_throw("gzip_decompress: reserved gzip header flags set.");

  size_t pos = 10u;
  if (flg & 0x04u) { /* FEXTRA */
    if (pos + 2u > len)
      enlng_throw("gzip_decompress: truncated FEXTRA length.");
    uint16_t xlen = w1_rd_u16_le(p + pos);
    pos += 2u;
    if ((size_t)xlen > len - pos)
      enlng_throw("gzip_decompress: truncated FEXTRA field.");
    pos += (size_t)xlen;
  }
  if (flg & 0x08u) { /* FNAME */
    while (pos < len && p[pos] != 0u) pos++;
    if (pos >= len)
      enlng_throw("gzip_decompress: unterminated FNAME in gzip header.");
    pos++;
  }
  if (flg & 0x10u) { /* FCOMMENT */
    while (pos < len && p[pos] != 0u) pos++;
    if (pos >= len)
      enlng_throw("gzip_decompress: unterminated FCOMMENT in gzip header.");
    pos++;
  }
  if (flg & 0x02u) { /* FHCRC */
    if (pos + 2u > len)
      enlng_throw("gzip_decompress: truncated FHCRC.");
    uint16_t want_hcrc = (uint16_t)(enlng_crc32_raw(p, pos) & 0xFFFFu);
    uint16_t got_hcrc = w1_rd_u16_le(p + pos);
    if (want_hcrc != got_hcrc)
      enlng_throw("gzip_decompress: gzip header CRC16 mismatch.");
    pos += 2u;
  }
  if (len - pos < 8u)
    enlng_throw("gzip_decompress: missing gzip trailer.");

  size_t comp_len = len - pos - 8u;
  W1Buf out;
  char err[256];
  size_t consumed = 0;
  if (!w1_deflate_decompress_raw(p + pos, comp_len, &out, &consumed, err, sizeof(err))) {
    char msg[300];
    snprintf(msg, sizeof(msg), "gzip_decompress: %s", err);
    enlng_throw(msg);
  }
  if (consumed != comp_len) {
    w1_buf_free(&out);
    enlng_throw("gzip_decompress: trailing bytes after compressed stream.");
  }
  const uint8_t *trl = p + pos + consumed;
  uint32_t want_crc = w1_rd_u32_le(trl);
  uint32_t want_isize = w1_rd_u32_le(trl + 4);
  uint32_t got_crc = enlng_crc32_raw(out.data, out.len);
  uint32_t got_isize = (uint32_t)(out.len & 0xFFFFFFFFu);
  if (got_crc != want_crc) {
    w1_buf_free(&out);
    enlng_throw("gzip_decompress: CRC32 verification failed.");
  }
  if (got_isize != want_isize) {
    w1_buf_free(&out);
    enlng_throw("gzip_decompress: ISIZE verification failed.");
  }
  return w1_bytes_from_w1buf(&out);
}

/* =====================================================================
 * 3. PKZIP Archive (zip_create, zip_list, zip_read)
 * ===================================================================== */

static inline bool w1_zip_valid_name(const char *name, size_t nlen) {
  if (!name || nlen == 0 || nlen > 65535u)
    return false;
  if (memchr(name, '\0', nlen) != NULL)
    return false;
  if (name[0] == '/' || name[0] == '\\')
    return false;
  if (nlen >= 2u && name[1] == ':')
    return false;
  size_t start = 0;
  for (size_t i = 0; i <= nlen; i++) {
    if (i == nlen || name[i] == '/' || name[i] == '\\') {
      size_t slen = i - start;
      if (slen == 2u && name[start] == '.' && name[start + 1u] == '.')
        return false;
      start = i + 1u;
    }
  }
  return true;
}

static inline bool w1_zip_read_all_file(const char *fn, const char *path,
                                        W1Buf *out, char *err, size_t errsz) {
  memset(out, 0, sizeof(*out));
  FILE *f = fopen(path, "rb");
  if (!f) {
    snprintf(err, errsz, "%s: could not open file '%s'.", fn, path);
    return false;
  }
  uint8_t chunk[8192];
  size_t n;
  while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) {
    if (!w1_buf_append(out, chunk, n, (size_t)ENLNG_BYTES_MAX_CAP)) {
      fclose(f);
      w1_buf_free(out);
      snprintf(err, errsz, "%s: file exceeds 256 MB limit or out of memory.", fn);
      return false;
    }
  }
  if (ferror(f)) {
    fclose(f);
    w1_buf_free(out);
    snprintf(err, errsz, "%s: error reading '%s'.", fn, path);
    return false;
  }
  fclose(f);
  return true;
}

static inline bool w1_zip_find_eocd(const uint8_t *buf, size_t len, size_t *eocd_off) {
  if (len < 22u)
    return false;
  size_t min_off = (len > 22u + 65535u) ? (len - 22u - 65535u) : 0u;
  size_t off = len - 22u;
  for (;;) {
    if (buf[off] == 0x50u && buf[off + 1u] == 0x4Bu &&
        buf[off + 2u] == 0x05u && buf[off + 3u] == 0x06u) {
      uint16_t clen = w1_rd_u16_le(buf + off + 20u);
      if (off + 22u + (size_t)clen == len) {
        *eocd_off = off;
        return true;
      }
    }
    if (off == min_off)
      break;
    off--;
  }
  return false;
}

static inline EnlngVal enlng_builtin_zip_create(EnlngVal path_val, EnlngVal entries_val) {
  const char *path = enlng_need_text("zip_create", path_val);
  EnlngMap *m = w1_need_map("zip_create", entries_val);
  if (m->count > 65535)
    enlng_throw("zip_create: too many entries (max 65535).");

  /* Pass 1: validate ALL names & payload types BEFORE touching disk */
  for (int i = 0; i < m->capacity; i++) {
    EnlngMapEntry *e = &m->entries[i];
    if (e->state != ENLNG_MAP_OCCUPIED)
      continue;
    const char *ename = enlng_entry_key(e);
    if (!w1_zip_valid_name(ename, (size_t)e->key_len)) {
      char msg[320];
      snprintf(msg, sizeof(msg), "zip_create: unsafe or invalid archive entry name '%s'.",
               ename ? ename : "");
      enlng_throw(msg);
    }
    const uint8_t *dummy_p = NULL;
    size_t dummy_l = 0;
    enlng_as_byte_slice("zip_create", e->val, &dummy_p, &dummy_l);
    if (dummy_l > 0xFFFFFFFFu)
      enlng_throw("zip_create: entry exceeds 4 GiB ZIP32 limit.");
  }

  FILE *f = fopen(path, "wb");
  if (!f) {
    char msg[320];
    snprintf(msg, sizeof(msg), "zip_create: could not create file '%s'.", path);
    enlng_throw(msg);
  }

  W1Buf cd = {NULL, 0, 0};
  uint64_t offset = 0;
  uint16_t count16 = 0;
  char err[256];
  err[0] = '\0';

  for (int i = 0; i < m->capacity; i++) {
    EnlngMapEntry *e = &m->entries[i];
    if (e->state != ENLNG_MAP_OCCUPIED)
      continue;
    const char *ename = enlng_entry_key(e);
    uint16_t nlen = (uint16_t)e->key_len;
    const uint8_t *raw = NULL;
    size_t raw_len = 0;
    enlng_as_byte_slice("zip_create", e->val, &raw, &raw_len);

    uint32_t crc = enlng_crc32_raw(raw, raw_len);
    W1Buf comp = {NULL, 0, 0};
    uint16_t method = 0u;
    const uint8_t *payload = raw;
    size_t comp_len = raw_len;

    if (raw_len > 0u) {
      if (!w1_deflate_compress_raw(raw, raw_len, &comp, err, sizeof(err))) {
        fclose(f);
        w1_buf_free(&cd);
        char msg[300];
        snprintf(msg, sizeof(msg), "zip_create: %s", err);
        enlng_throw(msg);
      }
      if (comp.len < raw_len) {
        method = 8u;
        payload = comp.data;
        comp_len = comp.len;
      }
    }

    if (offset > 0xFFFFFFFFu || comp_len > 0xFFFFFFFFu ||
        offset + 30u + (uint64_t)nlen + (uint64_t)comp_len > 0xFFFFFFFFu) {
      w1_buf_free(&comp);
      w1_buf_free(&cd);
      fclose(f);
      enlng_throw("zip_create: archive exceeds 4 GiB ZIP32 offset limit.");
    }

    W1Buf lfh = {NULL, 0, 0};
    if (!w1_buf_put_u32_le(&lfh, 0x04034B50u, 65536u + 64u) ||
        !w1_buf_put_u16_le(&lfh, 20u, 65536u + 64u) ||
        !w1_buf_put_u16_le(&lfh, 0u, 65536u + 64u) ||
        !w1_buf_put_u16_le(&lfh, method, 65536u + 64u) ||
        !w1_buf_put_u16_le(&lfh, 0u, 65536u + 64u) ||
        !w1_buf_put_u16_le(&lfh, 0x5421u, 65536u + 64u) ||
        !w1_buf_put_u32_le(&lfh, crc, 65536u + 64u) ||
        !w1_buf_put_u32_le(&lfh, (uint32_t)comp_len, 65536u + 64u) ||
        !w1_buf_put_u32_le(&lfh, (uint32_t)raw_len, 65536u + 64u) ||
        !w1_buf_put_u16_le(&lfh, nlen, 65536u + 64u) ||
        !w1_buf_put_u16_le(&lfh, 0u, 65536u + 64u) ||
        !w1_buf_append(&lfh, ename, (size_t)nlen, 65536u + 64u)) {
      w1_buf_free(&lfh);
      w1_buf_free(&comp);
      w1_buf_free(&cd);
      fclose(f);
      enlng_throw("zip_create: out of memory.");
    }

    bool wok = (fwrite(lfh.data, 1u, lfh.len, f) == lfh.len) &&
               (comp_len == 0u || fwrite(payload, 1u, comp_len, f) == comp_len);
    w1_buf_free(&lfh);
    w1_buf_free(&comp);
    if (!wok) {
      w1_buf_free(&cd);
      fclose(f);
      enlng_throw("zip_create: write failed.");
    }

    if (!w1_buf_put_u32_le(&cd, 0x02014B50u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, 20u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, 20u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, 0u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, method, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, 0u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, 0x5421u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u32_le(&cd, crc, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u32_le(&cd, (uint32_t)comp_len, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u32_le(&cd, (uint32_t)raw_len, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, nlen, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, 0u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, 0u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, 0u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u16_le(&cd, 0u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u32_le(&cd, 0u, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_put_u32_le(&cd, (uint32_t)offset, (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_buf_append(&cd, ename, (size_t)nlen, (size_t)ENLNG_BYTES_MAX_CAP)) {
      w1_buf_free(&cd);
      fclose(f);
      enlng_throw("zip_create: out of memory writing central directory.");
    }

    offset += 30u + (uint64_t)nlen + (uint64_t)comp_len;
    count16++;
  }

  if (offset > 0xFFFFFFFFu || cd.len > 0xFFFFFFFFu) {
    w1_buf_free(&cd);
    fclose(f);
    enlng_throw("zip_create: central directory exceeds ZIP32 limits.");
  }

  W1Buf eocd = {NULL, 0, 0};
  w1_buf_put_u32_le(&eocd, 0x06054B50u, 64u);
  w1_buf_put_u16_le(&eocd, 0u, 64u);
  w1_buf_put_u16_le(&eocd, 0u, 64u);
  w1_buf_put_u16_le(&eocd, count16, 64u);
  w1_buf_put_u16_le(&eocd, count16, 64u);
  w1_buf_put_u32_le(&eocd, (uint32_t)cd.len, 64u);
  w1_buf_put_u32_le(&eocd, (uint32_t)offset, 64u);
  w1_buf_put_u16_le(&eocd, 0u, 64u);

  bool ok_end = (cd.len == 0u || fwrite(cd.data, 1u, cd.len, f) == cd.len) &&
                (fwrite(eocd.data, 1u, eocd.len, f) == eocd.len);
  w1_buf_free(&cd);
  w1_buf_free(&eocd);
  if (fclose(f) != 0 || !ok_end)
    enlng_throw("zip_create: failed writing zip trailer.");
  return enlng_make_bool(true);
}

static inline EnlngVal enlng_builtin_zip_list(EnlngVal path_val) {
  const char *path = enlng_need_text("zip_list", path_val);
  W1Buf zip;
  char err[256];
  if (!w1_zip_read_all_file("zip_list", path, &zip, err, sizeof(err)))
    enlng_throw(err);

  size_t eocd_off = 0;
  EnlngList *names = enlng_list_create();
  if (w1_zip_find_eocd(zip.data, zip.len, &eocd_off)) {
    uint16_t total = w1_rd_u16_le(zip.data + eocd_off + 10u);
    uint32_t cd_size = w1_rd_u32_le(zip.data + eocd_off + 12u);
    uint32_t cd_off = w1_rd_u32_le(zip.data + eocd_off + 16u);
    if ((size_t)cd_off > zip.len || (size_t)cd_size > zip.len - (size_t)cd_off) {
      w1_buf_free(&zip);
      enlng_throw("zip_list: corrupt central directory bounds.");
    }
    size_t pos = (size_t)cd_off;
    size_t end = pos + (size_t)cd_size;
    for (uint16_t i = 0; i < total; i++) {
      if (pos + 46u > end || w1_rd_u32_le(zip.data + pos) != 0x02014B50u) {
        w1_buf_free(&zip);
        enlng_throw("zip_list: corrupt central directory header.");
      }
      uint16_t nlen = w1_rd_u16_le(zip.data + pos + 28u);
      uint16_t xlen = w1_rd_u16_le(zip.data + pos + 30u);
      uint16_t clen = w1_rd_u16_le(zip.data + pos + 32u);
      size_t rec = 46u + (size_t)nlen + (size_t)xlen + (size_t)clen;
      if (rec > end - pos) {
        w1_buf_free(&zip);
        enlng_throw("zip_list: truncated central directory entry.");
      }
      enlng_list_push(names, enlng_make_string_len((const char *)(zip.data + pos + 46u), (size_t)nlen));
      pos += rec;
    }
    w1_buf_free(&zip);
    return enlng_make_list(names);
  }

  /* Fallback: Local File Header scan */
  size_t pos = 0;
  while (pos + 30u <= zip.len && w1_rd_u32_le(zip.data + pos) == 0x04034B50u) {
    uint16_t flags = w1_rd_u16_le(zip.data + pos + 6u);
    uint32_t csz = w1_rd_u32_le(zip.data + pos + 18u);
    uint16_t nlen = w1_rd_u16_le(zip.data + pos + 26u);
    uint16_t xlen = w1_rd_u16_le(zip.data + pos + 28u);
    size_t hdr = 30u + (size_t)nlen + (size_t)xlen;
    if (hdr > zip.len - pos || (flags & 0x08u) != 0u || (size_t)csz > zip.len - pos - hdr) {
      w1_buf_free(&zip);
      enlng_throw("zip_list: invalid or unsupported local file header.");
    }
    enlng_list_push(names, enlng_make_string_len((const char *)(zip.data + pos + 30u), (size_t)nlen));
    pos += hdr + (size_t)csz;
  }
  if (names->count == 0 && zip.len > 0) {
    w1_buf_free(&zip);
    enlng_throw("zip_list: invalid zip archive.");
  }
  w1_buf_free(&zip);
  return enlng_make_list(names);
}

static inline EnlngVal enlng_builtin_zip_read(EnlngVal path_val, EnlngVal name_val) {
  const char *path = enlng_need_text("zip_read", path_val);
  const char *req_name = enlng_need_text("zip_read", name_val);
  size_t req_len = enlng_str_val_len(name_val);
  if (!w1_zip_valid_name(req_name, req_len)) {
    char msg[320];
    snprintf(msg, sizeof(msg), "zip_read: unsafe or invalid archive entry name '%s'.", req_name);
    enlng_throw(msg);
  }

  W1Buf zip;
  char err[256];
  if (!w1_zip_read_all_file("zip_read", path, &zip, err, sizeof(err)))
    enlng_throw(err);

  bool found = false;
  uint16_t flags = 0, method = 0;
  uint32_t want_crc = 0, comp_sz = 0, uncomp_sz = 0;
  size_t data_off = 0;

  size_t eocd_off = 0;
  if (w1_zip_find_eocd(zip.data, zip.len, &eocd_off)) {
    uint16_t total = w1_rd_u16_le(zip.data + eocd_off + 10u);
    uint32_t cd_size = w1_rd_u32_le(zip.data + eocd_off + 12u);
    uint32_t cd_off = w1_rd_u32_le(zip.data + eocd_off + 16u);
    if ((size_t)cd_off > zip.len || (size_t)cd_size > zip.len - (size_t)cd_off) {
      w1_buf_free(&zip);
      enlng_throw("zip_read: corrupt central directory bounds.");
    }
    size_t pos = (size_t)cd_off;
    size_t end = pos + (size_t)cd_size;
    for (uint16_t i = 0; i < total; i++) {
      if (pos + 46u > end || w1_rd_u32_le(zip.data + pos) != 0x02014B50u) {
        w1_buf_free(&zip);
        enlng_throw("zip_read: corrupt central directory entry.");
      }
      uint16_t nlen = w1_rd_u16_le(zip.data + pos + 28u);
      uint16_t xlen = w1_rd_u16_le(zip.data + pos + 30u);
      uint16_t clen = w1_rd_u16_le(zip.data + pos + 32u);
      size_t rec = 46u + (size_t)nlen + (size_t)xlen + (size_t)clen;
      if (rec > end - pos) {
        w1_buf_free(&zip);
        enlng_throw("zip_read: truncated central directory entry.");
      }
      if ((size_t)nlen == req_len && memcmp(zip.data + pos + 46u, req_name, req_len) == 0) {
        flags = w1_rd_u16_le(zip.data + pos + 8u);
        method = w1_rd_u16_le(zip.data + pos + 10u);
        want_crc = w1_rd_u32_le(zip.data + pos + 16u);
        comp_sz = w1_rd_u32_le(zip.data + pos + 20u);
        uncomp_sz = w1_rd_u32_le(zip.data + pos + 24u);
        uint32_t lfh_off = w1_rd_u32_le(zip.data + pos + 42u);
        if ((size_t)lfh_off + 30u > zip.len || w1_rd_u32_le(zip.data + lfh_off) != 0x04034B50u) {
          w1_buf_free(&zip);
          enlng_throw("zip_read: invalid local file header offset.");
        }
        uint16_t lfh_nlen = w1_rd_u16_le(zip.data + lfh_off + 26u);
        uint16_t lfh_xlen = w1_rd_u16_le(zip.data + lfh_off + 28u);
        size_t hdr = 30u + (size_t)lfh_nlen + (size_t)lfh_xlen;
        if (hdr > zip.len - (size_t)lfh_off) {
          w1_buf_free(&zip);
          enlng_throw("zip_read: truncated local file header.");
        }
        data_off = (size_t)lfh_off + hdr;
        found = true;
        break;
      }
      pos += rec;
    }
  } else {
    /* Fallback: Local File Header scan */
    size_t pos = 0;
    while (pos + 30u <= zip.len && w1_rd_u32_le(zip.data + pos) == 0x04034B50u) {
      uint16_t lflags = w1_rd_u16_le(zip.data + pos + 6u);
      uint16_t lmethod = w1_rd_u16_le(zip.data + pos + 8u);
      uint32_t lcrc = w1_rd_u32_le(zip.data + pos + 14u);
      uint32_t lcsz = w1_rd_u32_le(zip.data + pos + 18u);
      uint32_t lusz = w1_rd_u32_le(zip.data + pos + 22u);
      uint16_t nlen = w1_rd_u16_le(zip.data + pos + 26u);
      uint16_t xlen = w1_rd_u16_le(zip.data + pos + 28u);
      size_t hdr = 30u + (size_t)nlen + (size_t)xlen;
      if (hdr > zip.len - pos || (lflags & 0x08u) != 0u || (size_t)lcsz > zip.len - pos - hdr) {
        w1_buf_free(&zip);
        enlng_throw("zip_read: corrupt local file header.");
      }
      if ((size_t)nlen == req_len && memcmp(zip.data + pos + 30u, req_name, req_len) == 0) {
        flags = lflags;
        method = lmethod;
        want_crc = lcrc;
        comp_sz = lcsz;
        uncomp_sz = lusz;
        data_off = pos + hdr;
        found = true;
        break;
      }
      pos += hdr + (size_t)lcsz;
    }
  }

  if (!found) {
    w1_buf_free(&zip);
    char msg[320];
    snprintf(msg, sizeof(msg), "zip_read: entry '%s' not found.", req_name);
    enlng_throw(msg);
  }
  if (flags & 0x01u) {
    w1_buf_free(&zip);
    enlng_throw("zip_read: encrypted zip entries are not supported.");
  }
  if ((size_t)comp_sz > zip.len - data_off) {
    w1_buf_free(&zip);
    enlng_throw("zip_read: compressed entry extends past end of archive.");
  }
  if ((uint64_t)uncomp_sz > (uint64_t)ENLNG_DECOMPRESS_MAX_OUT) {
    w1_buf_free(&zip);
    enlng_throw("zip_read: entry uncompressed size exceeds 64 MiB limit.");
  }

  W1Buf out = {NULL, 0, 0};
  if (method == 0u) {
    if (comp_sz != uncomp_sz) {
      w1_buf_free(&zip);
      enlng_throw("zip_read: stored entry size mismatch.");
    }
    if (!w1_buf_append(&out, zip.data + data_off, (size_t)comp_sz, (size_t)ENLNG_DECOMPRESS_MAX_OUT)) {
      w1_buf_free(&zip);
      w1_buf_free(&out);
      enlng_throw("zip_read: out of memory.");
    }
  } else if (method == 8u) {
    size_t consumed = 0;
    if (!w1_deflate_decompress_raw(zip.data + data_off, (size_t)comp_sz, &out, &consumed, err, sizeof(err))) {
      w1_buf_free(&zip);
      char msg[300];
      snprintf(msg, sizeof(msg), "zip_read: %s", err);
      enlng_throw(msg);
    }
    if (consumed != (size_t)comp_sz || out.len != (size_t)uncomp_sz) {
      w1_buf_free(&zip);
      w1_buf_free(&out);
      enlng_throw("zip_read: uncompressed size mismatch.");
    }
  } else {
    w1_buf_free(&zip);
    char msg[128];
    snprintf(msg, sizeof(msg), "zip_read: unsupported compression method %u.", (unsigned)method);
    enlng_throw(msg);
  }

  w1_buf_free(&zip);
  uint32_t got_crc = enlng_crc32_raw(out.data, out.len);
  if (got_crc != want_crc) {
    w1_buf_free(&out);
    enlng_throw("zip_read: CRC32 verification failed.");
  }
  return w1_bytes_from_w1buf(&out);
}

/* =====================================================================
 * 4. RFC 4180 CSV Audit (v2 Strict Helpers)
 *    Audit findings on legacy enlng_builtin_parse_csv / to_csv:
 *    - Legacy parse_csv silently drops an unclosed quoted field at EOF
 *      instead of throwing an error.
 *    - Legacy parse_csv accepts quotes inside unquoted fields and
 *      trailing characters after a closing quote.
 *    - Legacy parse_csv uses NUL-terminated enlng_buf_add / strlen.
 *    Below are strict RFC 4180 v2 helpers ready for splicing/replacement.
 * ===================================================================== */

static inline EnlngVal enlng_builtin_parse_csv(EnlngVal text) {
  const char *s = enlng_need_text("parse_csv", text);
  size_t slen = enlng_str_val_len(text);
  EnlngList *rows = enlng_list_create();
  EnlngList *row = enlng_list_create();
  W1Buf cell = {NULL, 0, 0};
  bool quoted = false, after_close = false, any = false;

  for (size_t i = 0; i <= slen; i++) {
    bool eof = (i == slen);
    char c = eof ? '\0' : s[i];
    if (quoted) {
      if (eof) {
        w1_buf_free(&cell);
        enlng_throw("parse_csv: unterminated quoted CSV field.");
      }
      if (c == '"') {
        if (i + 1u < slen && s[i + 1u] == '"') {
          if (!w1_buf_push(&cell, '"', (size_t)ENLNG_BYTES_MAX_CAP)) {
            w1_buf_free(&cell);
            enlng_throw("parse_csv: out of memory.");
          }
          i++;
        } else {
          quoted = false;
          after_close = true;
        }
      } else {
        if (!w1_buf_push(&cell, (uint8_t)c, (size_t)ENLNG_BYTES_MAX_CAP)) {
          w1_buf_free(&cell);
          enlng_throw("parse_csv: out of memory.");
        }
      }
      continue;
    }

    if (eof || c == ',' || c == '\n' || c == '\r') {
      if (c == '\r' && i + 1u < slen && s[i + 1u] == '\n')
        continue;
      if (eof && !any && cell.len == 0 && row->count == 0)
        break;
      enlng_list_push(row, enlng_make_string_len((const char *)(cell.data ? cell.data : (const uint8_t *)""), cell.len));
      cell.len = 0;
      any = false;
      after_close = false;
      if (c != ',') {
        enlng_list_push(rows, enlng_make_list(row));
        if (!eof)
          row = enlng_list_create();
      }
      if (eof)
        break;
    } else if (c == '"') {
      if (any || cell.len > 0 || after_close) {
        w1_buf_free(&cell);
        enlng_throw("parse_csv: unexpected quote in unquoted CSV field.");
      }
      quoted = true;
      any = true;
    } else {
      if (after_close) {
        w1_buf_free(&cell);
        enlng_throw("parse_csv: unexpected character after closing quote.");
      }
      if (!w1_buf_push(&cell, (uint8_t)c, (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&cell);
        enlng_throw("parse_csv: out of memory.");
      }
      any = true;
    }
  }
  w1_buf_free(&cell);
  return enlng_make_list(rows);
}

static inline EnlngVal enlng_builtin_to_csv(EnlngVal rows) {
  EnlngList *l = enlng_need_list("to_csv", rows);
  W1Buf b = {NULL, 0, 0};
  for (int i = 0; i < l->count; i++) {
    EnlngList *r = enlng_need_list("to_csv (each row)", l->items[i]);
    for (int j = 0; j < r->count; j++) {
      if (j > 0 && !w1_buf_push(&b, ',', (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&b);
        enlng_throw("to_csv: out of memory.");
      }
      EnlngBuf c = {NULL, 0, 0};
      enlng_buf_add(&c, "");
      enlng_buf_val(&c, r->items[j]);
      if (strpbrk(c.s, ",\"\n\r")) {
        bool ok = w1_buf_push(&b, '"', (size_t)ENLNG_BYTES_MAX_CAP);
        for (const char *q = c.s; ok && *q; q++) {
          if (*q == '"')
            ok = w1_buf_append(&b, "\"\"", 2u, (size_t)ENLNG_BYTES_MAX_CAP);
          else
            ok = w1_buf_push(&b, (uint8_t)*q, (size_t)ENLNG_BYTES_MAX_CAP);
        }
        ok = ok && w1_buf_push(&b, '"', (size_t)ENLNG_BYTES_MAX_CAP);
        if (!ok) {
          free(c.s);
          w1_buf_free(&b);
          enlng_throw("to_csv: out of memory.");
        }
      } else if (!w1_buf_puts(&b, c.s, (size_t)ENLNG_BYTES_MAX_CAP)) {
        free(c.s);
        w1_buf_free(&b);
        enlng_throw("to_csv: out of memory.");
      }
      free(c.s);
    }
    if (!w1_buf_push(&b, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
      w1_buf_free(&b);
      enlng_throw("to_csv: out of memory.");
    }
  }
  EnlngVal v = enlng_make_string_len((const char *)(b.data ? b.data : (const uint8_t *)""), b.len);
  w1_buf_free(&b);
  return v;
}

/* =====================================================================
 * 5. TOML 1.0 Parser & Deterministic Serializer
 * ===================================================================== */

typedef struct {
  const char *s;
  size_t len;
  size_t pos;
  int line;
  EnlngMap **explicit_tables;
  int n_explicit;
  int cap_explicit;
} W1Toml;

static inline void w1_toml_free_ctx(W1Toml *t) {
  free(t->explicit_tables);
  t->explicit_tables = NULL;
  t->n_explicit = 0;
  t->cap_explicit = 0;
}

static inline void w1_toml_fail(W1Toml *t, const char *msg) {
  int line = t->line;
  w1_toml_free_ctx(t);
  char buf[320];
  snprintf(buf, sizeof(buf), "parse_toml (line %d): %s", line, msg);
  enlng_throw(buf);
}

static inline bool w1_toml_is_explicit(const W1Toml *t, const EnlngMap *m) {
  for (int i = 0; i < t->n_explicit; i++) {
    if (t->explicit_tables[i] == m)
      return true;
  }
  return false;
}

static inline void w1_toml_mark_explicit(W1Toml *t, EnlngMap *m) {
  if (w1_toml_is_explicit(t, m))
    return;
  if (t->n_explicit >= t->cap_explicit) {
    int ncap = t->cap_explicit ? t->cap_explicit * 2 : 32;
    EnlngMap **p = (EnlngMap **)realloc(t->explicit_tables, sizeof(EnlngMap *) * (size_t)ncap);
    if (!p)
      w1_toml_fail(t, "out of memory.");
    t->explicit_tables = p;
    t->cap_explicit = ncap;
  }
  t->explicit_tables[t->n_explicit++] = m;
}

static inline void w1_toml_skip_ws(W1Toml *t) {
  while (t->pos < t->len && (t->s[t->pos] == ' ' || t->s[t->pos] == '\t'))
    t->pos++;
}

static inline void w1_toml_skip_ws_nl_comments(W1Toml *t) {
  while (t->pos < t->len) {
    char c = t->s[t->pos];
    if (c == ' ' || c == '\t' || c == '\r') {
      t->pos++;
    } else if (c == '\n') {
      t->pos++;
      t->line++;
    } else if (c == '#') {
      while (t->pos < t->len && t->s[t->pos] != '\n')
        t->pos++;
    } else {
      break;
    }
  }
}

static inline void w1_toml_skip_line_end(W1Toml *t) {
  w1_toml_skip_ws(t);
  if (t->pos < t->len && t->s[t->pos] == '#') {
    while (t->pos < t->len && t->s[t->pos] != '\n')
      t->pos++;
  }
  if (t->pos >= t->len)
    return;
  if (t->s[t->pos] == '\r')
    t->pos++;
  if (t->pos < t->len && t->s[t->pos] == '\n') {
    t->pos++;
    t->line++;
    return;
  }
  if (t->pos < t->len)
    w1_toml_fail(t, "unexpected trailing token on line.");
}

static inline bool w1_toml_is_bare(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
         (c >= '0' && c <= '9') || c == '_' || c == '-';
}

static inline int w1_hex_val(unsigned char c) {
  if (c >= '0' && c <= '9') return (int)(c - '0');
  if (c >= 'a' && c <= 'f') return 10 + (int)(c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (int)(c - 'A');
  return -1;
}

static inline char *w1_toml_read_basic_str(W1Toml *t, bool multiline, size_t *out_len) {
  W1Buf b = {NULL, 0, 0};
  if (multiline) {
    t->pos += 3u;
    if (t->pos < t->len && t->s[t->pos] == '\r' && t->pos + 1u < t->len && t->s[t->pos + 1u] == '\n') {
      t->pos += 2u;
      t->line++;
    } else if (t->pos < t->len && t->s[t->pos] == '\n') {
      t->pos++;
      t->line++;
    }
  } else {
    t->pos++;
  }

  for (;;) {
    if (t->pos >= t->len) {
      w1_buf_free(&b);
      w1_toml_fail(t, "unterminated basic string.");
    }
    unsigned char c = (unsigned char)t->s[t->pos];
    if (multiline) {
      if (t->pos + 2u < t->len && t->s[t->pos] == '"' && t->s[t->pos + 1u] == '"' && t->s[t->pos + 2u] == '"') {
        size_t q = 0;
        while (t->pos + q < t->len && t->s[t->pos + q] == '"' && q < 5u)
          q++;
        for (size_t k = 3u; k < q; k++) {
          if (!w1_buf_push(&b, '"', (size_t)ENLNG_BYTES_MAX_CAP)) {
            w1_buf_free(&b);
            w1_toml_fail(t, "out of memory.");
          }
        }
        t->pos += q;
        break;
      }
      if (c == '\n')
        t->line++;
    } else {
      if (c == '"') {
        t->pos++;
        break;
      }
      if (c == '\n' || c == '\r') {
        w1_buf_free(&b);
        w1_toml_fail(t, "unescaped newline in single-line string.");
      }
    }

    if (c == '\\') {
      t->pos++;
      if (t->pos >= t->len) {
        w1_buf_free(&b);
        w1_toml_fail(t, "incomplete escape sequence.");
      }
      unsigned char e = (unsigned char)t->s[t->pos++];
      if (multiline && (e == ' ' || e == '\t' || e == '\r' || e == '\n')) {
        if (e == '\n')
          t->line++;
        else if (e != '\r') {
          while (t->pos < t->len && (t->s[t->pos] == ' ' || t->s[t->pos] == '\t'))
            t->pos++;
          if (t->pos < t->len && t->s[t->pos] == '\r')
            t->pos++;
          if (t->pos >= t->len || t->s[t->pos] != '\n') {
            w1_buf_free(&b);
            w1_toml_fail(t, "invalid line-ending backslash in multiline string.");
          }
          t->pos++;
          t->line++;
        } else {
          if (t->pos >= t->len || t->s[t->pos] != '\n') {
            w1_buf_free(&b);
            w1_toml_fail(t, "invalid line-ending backslash.");
          }
          t->pos++;
          t->line++;
        }
        while (t->pos < t->len) {
          char nc = t->s[t->pos];
          if (nc == ' ' || nc == '\t' || nc == '\r')
            t->pos++;
          else if (nc == '\n') {
            t->pos++;
            t->line++;
          } else
            break;
        }
        continue;
      }
      uint8_t ch = 0;
      switch (e) {
      case '"': ch = '"'; break;
      case '\\': ch = '\\'; break;
      case 'b': ch = '\b'; break;
      case 'f': ch = '\f'; break;
      case 'n': ch = '\n'; break;
      case 'r': ch = '\r'; break;
      case 't': ch = '\t'; break;
      case 'u':
      case 'U': {
        int nd = (e == 'u') ? 4 : 8;
        if (t->pos + (size_t)nd > t->len) {
          w1_buf_free(&b);
          w1_toml_fail(t, "truncated unicode escape.");
        }
        int64_t cp = 0;
        for (int k = 0; k < nd; k++) {
          int hv = w1_hex_val((unsigned char)t->s[t->pos++]);
          if (hv < 0) {
            w1_buf_free(&b);
            w1_toml_fail(t, "invalid hex digit in unicode escape.");
          }
          cp = (cp << 4) | hv;
        }
        if (cp < 0 || cp > 0x10FFFF || (cp >= 0xD800 && cp <= 0xDFFF)) {
          w1_buf_free(&b);
          w1_toml_fail(t, "invalid unicode scalar value.");
        }
        char u8[4];
        int n = enlng_u8_encode(cp, u8);
        if (!w1_buf_append(&b, u8, (size_t)n, (size_t)ENLNG_BYTES_MAX_CAP)) {
          w1_buf_free(&b);
          w1_toml_fail(t, "out of memory.");
        }
        continue;
      }
      default:
        w1_buf_free(&b);
        w1_toml_fail(t, "invalid escape sequence in string.");
      }
      if (!w1_buf_push(&b, ch, (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&b);
        w1_toml_fail(t, "out of memory.");
      }
    } else {
      if (c < 0x20 && c != '\t' && !(multiline && (c == '\n' || c == '\r'))) {
        w1_buf_free(&b);
        w1_toml_fail(t, "unescaped control character in string.");
      }
      if (!w1_buf_push(&b, c, (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&b);
        w1_toml_fail(t, "out of memory.");
      }
      t->pos++;
    }
  }
  if (!w1_buf_push(&b, '\0', (size_t)ENLNG_BYTES_MAX_CAP)) {
    w1_buf_free(&b);
    w1_toml_fail(t, "out of memory.");
  }
  *out_len = b.len - 1u;
  return (char *)b.data;
}

static inline char *w1_toml_read_literal_str(W1Toml *t, bool multiline, size_t *out_len) {
  W1Buf b = {NULL, 0, 0};
  if (multiline) {
    t->pos += 3u;
    if (t->pos < t->len && t->s[t->pos] == '\r' && t->pos + 1u < t->len && t->s[t->pos + 1u] == '\n') {
      t->pos += 2u;
      t->line++;
    } else if (t->pos < t->len && t->s[t->pos] == '\n') {
      t->pos++;
      t->line++;
    }
  } else {
    t->pos++;
  }
  for (;;) {
    if (t->pos >= t->len) {
      w1_buf_free(&b);
      w1_toml_fail(t, "unterminated literal string.");
    }
    unsigned char c = (unsigned char)t->s[t->pos];
    if (multiline) {
      if (t->pos + 2u < t->len && t->s[t->pos] == '\'' && t->s[t->pos + 1u] == '\'' && t->s[t->pos + 2u] == '\'') {
        size_t q = 0;
        while (t->pos + q < t->len && t->s[t->pos + q] == '\'' && q < 5u)
          q++;
        for (size_t k = 3u; k < q; k++) {
          if (!w1_buf_push(&b, '\'', (size_t)ENLNG_BYTES_MAX_CAP)) {
            w1_buf_free(&b);
            w1_toml_fail(t, "out of memory.");
          }
        }
        t->pos += q;
        break;
      }
      if (c == '\n')
        t->line++;
    } else {
      if (c == '\'') {
        t->pos++;
        break;
      }
      if (c == '\n' || c == '\r') {
        w1_buf_free(&b);
        w1_toml_fail(t, "newline in single-line literal string.");
      }
    }
    if (!w1_buf_push(&b, c, (size_t)ENLNG_BYTES_MAX_CAP)) {
      w1_buf_free(&b);
      w1_toml_fail(t, "out of memory.");
    }
    t->pos++;
  }
  if (!w1_buf_push(&b, '\0', (size_t)ENLNG_BYTES_MAX_CAP)) {
    w1_buf_free(&b);
    w1_toml_fail(t, "out of memory.");
  }
  *out_len = b.len - 1u;
  return (char *)b.data;
}

typedef struct {
  char *segs[ENLNG_FMT_MAX_DEPTH];
  size_t lens[ENLNG_FMT_MAX_DEPTH];
  int count;
} W1TomlKeyPath;

static inline void w1_toml_free_keypath(W1TomlKeyPath *kp) {
  for (int i = 0; i < kp->count; i++)
    free(kp->segs[i]);
  kp->count = 0;
}

static inline void w1_toml_parse_keypath(W1Toml *t, W1TomlKeyPath *kp) {
  kp->count = 0;
  for (;;) {
    w1_toml_skip_ws(t);
    if (kp->count >= ENLNG_FMT_MAX_DEPTH) {
      w1_toml_free_keypath(kp);
      w1_toml_fail(t, "key path exceeds maximum depth (64).");
    }
    char *seg = NULL;
    size_t slen = 0;
    if (t->pos < t->len && t->s[t->pos] == '"') {
      seg = w1_toml_read_basic_str(t, false, &slen);
    } else if (t->pos < t->len && t->s[t->pos] == '\'') {
      seg = w1_toml_read_literal_str(t, false, &slen);
    } else {
      size_t start = t->pos;
      while (t->pos < t->len && w1_toml_is_bare((unsigned char)t->s[t->pos]))
        t->pos++;
      slen = t->pos - start;
      if (slen == 0) {
        w1_toml_free_keypath(kp);
        w1_toml_fail(t, "expected key.");
      }
      seg = (char *)malloc(slen + 1u);
      if (!seg) {
        w1_toml_free_keypath(kp);
        w1_toml_fail(t, "out of memory.");
      }
      memcpy(seg, t->s + start, slen);
      seg[slen] = '\0';
    }
    kp->segs[kp->count] = seg;
    kp->lens[kp->count] = slen;
    kp->count++;
    w1_toml_skip_ws(t);
    if (t->pos < t->len && t->s[t->pos] == '.') {
      t->pos++;
      continue;
    }
    break;
  }
}

static inline bool w1_toml_is_delim(char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' ||
         c == '#' || c == ',' || c == ']' || c == '}' || c == '\0';
}

static inline bool w1_toml_is_date_prefix(const char *p, size_t n) {
  return n >= 10u &&
         isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1]) &&
         isdigit((unsigned char)p[2]) && isdigit((unsigned char)p[3]) &&
         p[4] == '-' &&
         isdigit((unsigned char)p[5]) && isdigit((unsigned char)p[6]) &&
         p[7] == '-' &&
         isdigit((unsigned char)p[8]) && isdigit((unsigned char)p[9]);
}

static inline bool w1_toml_is_time_prefix(const char *p, size_t n) {
  return n >= 8u &&
         isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1]) && p[2] == ':' &&
         isdigit((unsigned char)p[3]) && isdigit((unsigned char)p[4]) && p[5] == ':' &&
         isdigit((unsigned char)p[6]) && isdigit((unsigned char)p[7]);
}

static inline bool w1_toml_parse_radix(const char *tok, size_t len, int base, int64_t *out) {
  if (len <= 2u)
    return false;
  uint64_t acc = 0;
  bool prev_us = false;
  for (size_t i = 2u; i < len; i++) {
    unsigned char c = (unsigned char)tok[i];
    if (c == '_') {
      if (i == 2u || i + 1u == len || prev_us)
        return false;
      prev_us = true;
      continue;
    }
    prev_us = false;
    int d = -1;
    if (c >= '0' && c <= '9') d = (int)(c - '0');
    else if (c >= 'a' && c <= 'f') d = 10 + (int)(c - 'a');
    else if (c >= 'A' && c <= 'F') d = 10 + (int)(c - 'A');
    if (d < 0 || d >= base)
      return false;
    if (acc > ((uint64_t)INT64_MAX - (uint64_t)d) / (uint64_t)base)
      return false;
    acc = acc * (uint64_t)base + (uint64_t)d;
  }
  *out = (int64_t)acc;
  return true;
}

static inline EnlngVal w1_toml_parse_value(W1Toml *t, int depth);

static inline EnlngVal w1_toml_parse_array(W1Toml *t, int depth) {
  if (depth >= ENLNG_FMT_MAX_DEPTH)
    w1_toml_fail(t, "array nesting depth exceeds 64.");
  t->pos++; /* '[' */
  EnlngList *l = enlng_list_create();
  for (;;) {
    w1_toml_skip_ws_nl_comments(t);
    if (t->pos >= t->len)
      w1_toml_fail(t, "unterminated array.");
    if (t->s[t->pos] == ']') {
      t->pos++;
      return enlng_make_list(l);
    }
    EnlngVal item = w1_toml_parse_value(t, depth + 1);
    enlng_list_push(l, item);
    w1_toml_skip_ws_nl_comments(t);
    if (t->pos < t->len && t->s[t->pos] == ',') {
      t->pos++;
      continue;
    }
    if (t->pos < t->len && t->s[t->pos] == ']') {
      t->pos++;
      return enlng_make_list(l);
    }
    w1_toml_fail(t, "expected ',' or ']' in array.");
  }
}

static inline EnlngVal w1_toml_parse_inline_table(W1Toml *t, int depth) {
  if (depth >= ENLNG_FMT_MAX_DEPTH)
    w1_toml_fail(t, "inline table nesting depth exceeds 64.");
  t->pos++; /* '{' */
  EnlngVal m = enlng_make_map(enlng_map_create());
  w1_toml_skip_ws(t);
  if (t->pos < t->len && t->s[t->pos] == '}') {
    t->pos++;
    return m;
  }
  for (;;) {
    w1_toml_skip_ws(t);
    if (t->pos >= t->len || t->s[t->pos] == '\n' || t->s[t->pos] == '\r')
      w1_toml_fail(t, "unterminated inline table.");
    W1TomlKeyPath kp;
    w1_toml_parse_keypath(t, &kp);
    if (depth + kp.count > ENLNG_FMT_MAX_DEPTH) {
      w1_toml_free_keypath(&kp);
      w1_toml_fail(t, "nested key path exceeds maximum depth (64).");
    }
    w1_toml_skip_ws(t);
    if (t->pos >= t->len || t->s[t->pos] != '=') {
      w1_toml_free_keypath(&kp);
      w1_toml_fail(t, "expected '=' in inline table.");
    }
    t->pos++;
    w1_toml_skip_ws(t);
    EnlngVal v = w1_toml_parse_value(t, depth + kp.count);
    EnlngVal cur = m;
    for (int i = 0; i + 1 < kp.count; i++) {
      if (enlng_map_has_len(cur, kp.segs[i], kp.lens[i])) {
        EnlngVal next = enlng_map_get_len(cur, kp.segs[i], kp.lens[i]);
        if (next.type != ENLNG_VAL_MAP) {
          w1_toml_free_keypath(&kp);
          w1_toml_fail(t, "key conflict inside inline table.");
        }
        cur = next;
      } else {
        EnlngVal sub = enlng_make_map(enlng_map_create());
        enlng_map_set_len(cur, kp.segs[i], kp.lens[i], sub);
        cur = sub;
      }
    }
    if (enlng_map_has_len(cur, kp.segs[kp.count - 1], kp.lens[kp.count - 1])) {
      w1_toml_free_keypath(&kp);
      w1_toml_fail(t, "duplicate key in inline table.");
    }
    enlng_map_set_len(cur, kp.segs[kp.count - 1], kp.lens[kp.count - 1], v);
    w1_toml_free_keypath(&kp);
    w1_toml_skip_ws(t);
    if (t->pos < t->len && t->s[t->pos] == ',') {
      t->pos++;
      continue;
    }
    if (t->pos < t->len && t->s[t->pos] == '}') {
      t->pos++;
      return m;
    }
    w1_toml_fail(t, "expected ',' or '}' in inline table.");
  }
}

static inline EnlngVal w1_toml_parse_value(W1Toml *t, int depth) {
  if (depth > ENLNG_FMT_MAX_DEPTH)
    w1_toml_fail(t, "maximum nesting depth (64) exceeded.");
  w1_toml_skip_ws(t);
  if (t->pos >= t->len)
    w1_toml_fail(t, "expected value.");
  char c = t->s[t->pos];
  if (c == '"') {
    bool ml = (t->pos + 2u < t->len && t->s[t->pos + 1u] == '"' && t->s[t->pos + 2u] == '"');
    size_t slen = 0;
    char *str = w1_toml_read_basic_str(t, ml, &slen);
    EnlngVal v = enlng_make_string_len(str, slen);
    free(str);
    return v;
  }
  if (c == '\'') {
    bool ml = (t->pos + 2u < t->len && t->s[t->pos + 1u] == '\'' && t->s[t->pos + 2u] == '\'');
    size_t slen = 0;
    char *str = w1_toml_read_literal_str(t, ml, &slen);
    EnlngVal v = enlng_make_string_len(str, slen);
    free(str);
    return v;
  }
  if (c == '[')
    return w1_toml_parse_array(t, depth);
  if (c == '{')
    return w1_toml_parse_inline_table(t, depth);

  size_t start = t->pos;
  while (t->pos < t->len && !w1_toml_is_delim(t->s[t->pos]))
    t->pos++;
  size_t tlen = t->pos - start;
  if (tlen == 0)
    w1_toml_fail(t, "unexpected character in value.");
  const char *tok = t->s + start;

  if (tlen == 4u && memcmp(tok, "true", 4u) == 0)
    return enlng_make_bool(true);
  if (tlen == 5u && memcmp(tok, "false", 5u) == 0)
    return enlng_make_bool(false);

  /* ISO-8601 date / time / datetime preserved cleanly as text */
  if (w1_toml_is_date_prefix(tok, tlen)) {
    size_t full_end = t->pos;
    if (tlen == 10u && t->pos < t->len && t->s[t->pos] == ' ') {
      size_t p2 = t->pos + 1u;
      if (p2 < t->len && w1_toml_is_time_prefix(t->s + p2, t->len - p2)) {
        while (p2 < t->len && !w1_toml_is_delim(t->s[p2]))
          p2++;
        full_end = p2;
        t->pos = p2;
      }
    }
    return enlng_make_string_len(tok, full_end - start);
  }
  if (w1_toml_is_time_prefix(tok, tlen))
    return enlng_make_string_len(tok, tlen);

  if ((tlen == 3u && memcmp(tok, "inf", 3u) == 0) || (tlen == 4u && memcmp(tok, "+inf", 4u) == 0))
    return enlng_make_float((double)INFINITY);
  if (tlen == 4u && memcmp(tok, "-inf", 4u) == 0)
    return enlng_make_float(-(double)INFINITY);
  if ((tlen == 3u && memcmp(tok, "nan", 3u) == 0) ||
      (tlen == 4u && (memcmp(tok, "+nan", 4u) == 0 || memcmp(tok, "-nan", 4u) == 0)))
    return enlng_make_float((double)NAN);

  if (tlen >= 2u && tok[0] == '0') {
    int base = 0;
    if (tok[1] == 'x') base = 16;
    else if (tok[1] == 'o') base = 8;
    else if (tok[1] == 'b') base = 2;
    if (base != 0) {
      int64_t iv = 0;
      if (!w1_toml_parse_radix(tok, tlen, base, &iv))
        w1_toml_fail(t, "invalid integer literal.");
      return enlng_make_int(iv);
    }
  }

  /* Decimal integer or float */
  char clean[256];
  size_t cl = 0;
  bool is_float = false;
  for (size_t i = 0; i < tlen; i++) {
    char ch = tok[i];
    if (ch == '_') {
      if (i == 0 || i + 1u == tlen ||
          !isdigit((unsigned char)tok[i - 1u]) || !isdigit((unsigned char)tok[i + 1u]))
        w1_toml_fail(t, "invalid underscore placement in number.");
      continue;
    }
    if (ch == '.' || ch == 'e' || ch == 'E')
      is_float = true;
    if (cl + 1u >= sizeof(clean))
      w1_toml_fail(t, "number literal too long.");
    clean[cl++] = ch;
  }
  clean[cl] = '\0';
  const char *dstart = (clean[0] == '+' || clean[0] == '-') ? clean + 1 : clean;
  if (!isdigit((unsigned char)dstart[0]))
    w1_toml_fail(t, "invalid number literal.");
  if (dstart[0] == '0' && isdigit((unsigned char)dstart[1]))
    w1_toml_fail(t, "leading zeros are not allowed in TOML numbers.");

  if (is_float) {
    for (size_t i = 0; i < cl; i++) {
      if (clean[i] == '.' && (i == 0 || !isdigit((unsigned char)clean[i - 1u]) || !isdigit((unsigned char)clean[i + 1u])))
        w1_toml_fail(t, "decimal point must have digits on both sides.");
    }
    errno = 0;
    char *end = NULL;
    double dv = strtod(clean, &end);
    if (!end || *end != '\0')
      w1_toml_fail(t, "invalid float literal.");
    return enlng_make_float(dv);
  }

  errno = 0;
  char *end = NULL;
  long long iv = strtoll(clean, &end, 10);
  if (errno != 0 || !end || *end != '\0')
    w1_toml_fail(t, "invalid or out-of-range integer literal.");
  return enlng_make_int((int64_t)iv);
}

static inline EnlngVal enlng_builtin_parse_toml(EnlngVal text_val) {
  const char *s = enlng_need_text("parse_toml", text_val);
  size_t len = enlng_str_val_len(text_val);
  W1Toml ctx;
  memset(&ctx, 0, sizeof(ctx));
  ctx.s = s;
  ctx.len = len;
  ctx.pos = 0;
  ctx.line = 1;

  EnlngVal root = enlng_make_map(enlng_map_create());
  EnlngVal cur_table = root;
  int cur_depth = 0;

  for (;;) {
    w1_toml_skip_ws_nl_comments(&ctx);
    if (ctx.pos >= ctx.len)
      break;
    if (ctx.s[ctx.pos] == '[') {
      bool is_aot = (ctx.pos + 1u < ctx.len && ctx.s[ctx.pos + 1u] == '[');
      ctx.pos += is_aot ? 2u : 1u;
      W1TomlKeyPath kp;
      w1_toml_parse_keypath(&ctx, &kp);
      if (kp.count > ENLNG_FMT_MAX_DEPTH) {
        w1_toml_free_keypath(&kp);
        w1_toml_fail(&ctx, "table nesting depth exceeds 64.");
      }
      w1_toml_skip_ws(&ctx);
      if (is_aot) {
        if (ctx.pos + 1u >= ctx.len || ctx.s[ctx.pos] != ']' || ctx.s[ctx.pos + 1u] != ']') {
          w1_toml_free_keypath(&kp);
          w1_toml_fail(&ctx, "expected ']]' after array-of-tables header.");
        }
        ctx.pos += 2u;
      } else {
        if (ctx.pos >= ctx.len || ctx.s[ctx.pos] != ']') {
          w1_toml_free_keypath(&kp);
          w1_toml_fail(&ctx, "expected ']' after table header.");
        }
        ctx.pos++;
      }
      w1_toml_skip_line_end(&ctx);

      EnlngVal cur = root;
      for (int i = 0; i + 1 < kp.count; i++) {
        if (enlng_map_has_len(cur, kp.segs[i], kp.lens[i])) {
          EnlngVal nxt = enlng_map_get_len(cur, kp.segs[i], kp.lens[i]);
          if (nxt.type == ENLNG_VAL_MAP) {
            cur = nxt;
          } else if (nxt.type == ENLNG_VAL_LIST && nxt.as.l && nxt.as.l->count > 0) {
            EnlngVal last = nxt.as.l->items[nxt.as.l->count - 1];
            if (last.type != ENLNG_VAL_MAP) {
              w1_toml_free_keypath(&kp);
              w1_toml_fail(&ctx, "array item is not a table.");
            }
            cur = last;
          } else {
            w1_toml_free_keypath(&kp);
            w1_toml_fail(&ctx, "path segment is not a table.");
          }
        } else {
          EnlngVal sub = enlng_make_map(enlng_map_create());
          enlng_map_set_len(cur, kp.segs[i], kp.lens[i], sub);
          cur = sub;
        }
      }

      const char *leaf = kp.segs[kp.count - 1];
      size_t llen = kp.lens[kp.count - 1];
      if (is_aot) {
        EnlngList *arr = NULL;
        if (enlng_map_has_len(cur, leaf, llen)) {
          EnlngVal ex = enlng_map_get_len(cur, leaf, llen);
          if (ex.type != ENLNG_VAL_LIST || !ex.as.l) {
            w1_toml_free_keypath(&kp);
            w1_toml_fail(&ctx, "redefining non-array key as array of tables.");
          }
          arr = ex.as.l;
        } else {
          arr = enlng_list_create();
          enlng_map_set_len(cur, leaf, llen, enlng_make_list(arr));
        }
        EnlngVal elem = enlng_make_map(enlng_map_create());
        enlng_list_push(arr, elem);
        cur_table = elem;
        cur_depth = kp.count;
      } else {
        if (enlng_map_has_len(cur, leaf, llen)) {
          EnlngVal ex = enlng_map_get_len(cur, leaf, llen);
          if (ex.type != ENLNG_VAL_MAP || !ex.as.m || w1_toml_is_explicit(&ctx, ex.as.m)) {
            w1_toml_free_keypath(&kp);
            w1_toml_fail(&ctx, "duplicate or conflicting table definition.");
          }
          w1_toml_mark_explicit(&ctx, ex.as.m);
          cur_table = ex;
        } else {
          EnlngMap *tm = enlng_map_create();
          EnlngVal tv = enlng_make_map(tm);
          enlng_map_set_len(cur, leaf, llen, tv);
          w1_toml_mark_explicit(&ctx, tm);
          cur_table = tv;
        }
        cur_depth = kp.count;
      }
      w1_toml_free_keypath(&kp);
      continue;
    }

    W1TomlKeyPath kp;
    w1_toml_parse_keypath(&ctx, &kp);
    if (cur_depth + kp.count > ENLNG_FMT_MAX_DEPTH) {
      w1_toml_free_keypath(&kp);
      w1_toml_fail(&ctx, "key nesting depth exceeds 64.");
    }
    w1_toml_skip_ws(&ctx);
    if (ctx.pos >= ctx.len || ctx.s[ctx.pos] != '=') {
      w1_toml_free_keypath(&kp);
      w1_toml_fail(&ctx, "expected '=' after key.");
    }
    ctx.pos++;
    w1_toml_skip_ws(&ctx);
    EnlngVal val = w1_toml_parse_value(&ctx, cur_depth + kp.count);
    w1_toml_skip_line_end(&ctx);

    EnlngVal cur = cur_table;
    for (int i = 0; i + 1 < kp.count; i++) {
      if (enlng_map_has_len(cur, kp.segs[i], kp.lens[i])) {
        EnlngVal nxt = enlng_map_get_len(cur, kp.segs[i], kp.lens[i]);
        if (nxt.type != ENLNG_VAL_MAP) {
          w1_toml_free_keypath(&kp);
          w1_toml_fail(&ctx, "dotted key conflicts with existing non-table value.");
        }
        cur = nxt;
      } else {
        EnlngVal sub = enlng_make_map(enlng_map_create());
        enlng_map_set_len(cur, kp.segs[i], kp.lens[i], sub);
        cur = sub;
      }
    }
    const char *leaf = kp.segs[kp.count - 1];
    size_t llen = kp.lens[kp.count - 1];
    if (enlng_map_has_len(cur, leaf, llen)) {
      w1_toml_free_keypath(&kp);
      w1_toml_fail(&ctx, "duplicate key assignment.");
    }
    enlng_map_set_len(cur, leaf, llen, val);
    w1_toml_free_keypath(&kp);
  }

  w1_toml_free_ctx(&ctx);
  return root;
}

typedef struct {
  const char *key;
  size_t klen;
  EnlngVal val;
} W1TomlKV;

static int w1_toml_cmp_kv(const void *a, const void *b) {
  const W1TomlKV *ka = (const W1TomlKV *)a;
  const W1TomlKV *kb = (const W1TomlKV *)b;
  size_t m = ka->klen < kb->klen ? ka->klen : kb->klen;
  int r = memcmp(ka->key, kb->key, m);
  if (r != 0) return r;
  return (ka->klen < kb->klen) ? -1 : (ka->klen > kb->klen ? 1 : 0);
}

static inline bool w1_toml_emit_str(W1Buf *out, const char *s, size_t len) {
  if (!w1_buf_push(out, '"', (size_t)ENLNG_BYTES_MAX_CAP)) return false;
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    switch (c) {
    case '"': if (!w1_buf_append(out, "\\\"", 2u, (size_t)ENLNG_BYTES_MAX_CAP)) return false; break;
    case '\\': if (!w1_buf_append(out, "\\\\", 2u, (size_t)ENLNG_BYTES_MAX_CAP)) return false; break;
    case '\b': if (!w1_buf_append(out, "\\b", 2u, (size_t)ENLNG_BYTES_MAX_CAP)) return false; break;
    case '\f': if (!w1_buf_append(out, "\\f", 2u, (size_t)ENLNG_BYTES_MAX_CAP)) return false; break;
    case '\n': if (!w1_buf_append(out, "\\n", 2u, (size_t)ENLNG_BYTES_MAX_CAP)) return false; break;
    case '\r': if (!w1_buf_append(out, "\\r", 2u, (size_t)ENLNG_BYTES_MAX_CAP)) return false; break;
    case '\t': if (!w1_buf_append(out, "\\t", 2u, (size_t)ENLNG_BYTES_MAX_CAP)) return false; break;
    default:
      if (c < 0x20u || c == 0x7Fu) {
        char u[8];
        snprintf(u, sizeof(u), "\\u%04x", (unsigned)c);
        if (!w1_buf_puts(out, u, (size_t)ENLNG_BYTES_MAX_CAP)) return false;
      } else {
        if (!w1_buf_push(out, c, (size_t)ENLNG_BYTES_MAX_CAP)) return false;
      }
    }
  }
  return w1_buf_push(out, '"', (size_t)ENLNG_BYTES_MAX_CAP);
}

static inline bool w1_toml_emit_key(W1Buf *out, const char *k, size_t len) {
  bool bare = (len > 0u);
  for (size_t i = 0; i < len; i++) {
    if (!w1_toml_is_bare((unsigned char)k[i])) {
      bare = false;
      break;
    }
  }
  if (bare)
    return w1_buf_append(out, k, len, (size_t)ENLNG_BYTES_MAX_CAP);
  return w1_toml_emit_str(out, k, len);
}

static inline bool w1_toml_is_aot(EnlngVal v) {
  if (v.type != ENLNG_VAL_LIST || !v.as.l || v.as.l->count == 0)
    return false;
  for (int i = 0; i < v.as.l->count; i++) {
    if (v.as.l->items[i].type != ENLNG_VAL_MAP || !v.as.l->items[i].as.m)
      return false;
  }
  return true;
}

static inline bool w1_toml_emit_inline(W1Buf *out, EnlngVal v, int depth, char *err, size_t errsz) {
  if (depth > ENLNG_FMT_MAX_DEPTH) {
    snprintf(err, errsz, "value exceeds maximum TOML nesting depth (64).");
    return false;
  }
  char tmp[64];
  switch (v.type) {
  case ENLNG_VAL_INT: {
    size_t nlen = 0;
    const char *ns = enlng_i64_to_str(v.as.i, tmp, &nlen);
    return w1_buf_append(out, ns, nlen, (size_t)ENLNG_BYTES_MAX_CAP);
  }
  case ENLNG_VAL_BIG:
    return w1_buf_puts(out, v.as.s ? v.as.s : "0", (size_t)ENLNG_BYTES_MAX_CAP);
  case ENLNG_VAL_FLOAT:
    if (v.as.f != v.as.f)
      return w1_buf_puts(out, "nan", (size_t)ENLNG_BYTES_MAX_CAP);
    if (v.as.f == (double)INFINITY)
      return w1_buf_puts(out, "inf", (size_t)ENLNG_BYTES_MAX_CAP);
    if (v.as.f == -(double)INFINITY)
      return w1_buf_puts(out, "-inf", (size_t)ENLNG_BYTES_MAX_CAP);
    snprintf(tmp, sizeof(tmp), "%.15g", v.as.f);
    if (strtod(tmp, NULL) != v.as.f)
      snprintf(tmp, sizeof(tmp), "%.17g", v.as.f);
    if (!strpbrk(tmp, ".eEn"))
      strcat(tmp, ".0");
    return w1_buf_puts(out, tmp, (size_t)ENLNG_BYTES_MAX_CAP);
  case ENLNG_VAL_BOOL:
    return w1_buf_puts(out, v.as.b ? "true" : "false", (size_t)ENLNG_BYTES_MAX_CAP);
  case ENLNG_VAL_STRING: {
    const char *s = v.as.s ? v.as.s : "";
    return w1_toml_emit_str(out, s, enlng_str_val_len(v));
  }
  case ENLNG_VAL_LIST: {
    if (!w1_buf_push(out, '[', (size_t)ENLNG_BYTES_MAX_CAP)) return false;
    for (int i = 0; v.as.l && i < v.as.l->count; i++) {
      if (i > 0 && !w1_buf_puts(out, ", ", (size_t)ENLNG_BYTES_MAX_CAP)) return false;
      if (!w1_toml_emit_inline(out, v.as.l->items[i], depth + 1, err, errsz)) return false;
    }
    return w1_buf_push(out, ']', (size_t)ENLNG_BYTES_MAX_CAP);
  }
  case ENLNG_VAL_MAP: {
    if (!w1_buf_push(out, '{', (size_t)ENLNG_BYTES_MAX_CAP)) return false;
    int cnt = v.as.m ? v.as.m->count : 0;
    W1TomlKV *kvs = cnt > 0 ? (W1TomlKV *)malloc(sizeof(W1TomlKV) * (size_t)cnt) : NULL;
    if (cnt > 0 && !kvs) {
      snprintf(err, errsz, "out of memory.");
      return false;
    }
    int n = 0;
    for (int i = 0; v.as.m && i < v.as.m->capacity; i++) {
      EnlngMapEntry *e = &v.as.m->entries[i];
      if (e->state == ENLNG_MAP_OCCUPIED) {
        kvs[n].key = enlng_entry_key(e);
        kvs[n].klen = (size_t)e->key_len;
        kvs[n].val = e->val;
        n++;
      }
    }
    if (n > 1)
      qsort(kvs, (size_t)n, sizeof(W1TomlKV), w1_toml_cmp_kv);
    for (int i = 0; i < n; i++) {
      if (i > 0 && !w1_buf_puts(out, ", ", (size_t)ENLNG_BYTES_MAX_CAP)) {
        free(kvs);
        return false;
      }
      if (!w1_toml_emit_key(out, kvs[i].key, kvs[i].klen) ||
          !w1_buf_puts(out, " = ", (size_t)ENLNG_BYTES_MAX_CAP) ||
          !w1_toml_emit_inline(out, kvs[i].val, depth + 1, err, errsz)) {
        free(kvs);
        return false;
      }
    }
    free(kvs);
    return w1_buf_push(out, '}', (size_t)ENLNG_BYTES_MAX_CAP);
  }
  default:
    snprintf(err, errsz, "TOML cannot serialize value of kind '%s'.", enlng_kind(v));
    return false;
  }
}

static inline bool w1_toml_emit_table(W1Buf *out, EnlngMap *m, const char *prefix,
                                      int depth, bool *wrote_any, char *err, size_t errsz) {
  if (depth > ENLNG_FMT_MAX_DEPTH) {
    snprintf(err, errsz, "table nesting exceeds maximum depth (64).");
    return false;
  }
  int cnt = m ? m->count : 0;
  W1TomlKV *kvs = cnt > 0 ? (W1TomlKV *)malloc(sizeof(W1TomlKV) * (size_t)cnt) : NULL;
  if (cnt > 0 && !kvs) {
    snprintf(err, errsz, "out of memory.");
    return false;
  }
  int n = 0;
  for (int i = 0; m && i < m->capacity; i++) {
    EnlngMapEntry *e = &m->entries[i];
    if (e->state == ENLNG_MAP_OCCUPIED) {
      kvs[n].key = enlng_entry_key(e);
      kvs[n].klen = (size_t)e->key_len;
      kvs[n].val = e->val;
      n++;
    }
  }
  if (n > 1)
    qsort(kvs, (size_t)n, sizeof(W1TomlKV), w1_toml_cmp_kv);

  /* Pass 1: scalar & non-AoT array key-values */
  for (int i = 0; i < n; i++) {
    EnlngVal val = kvs[i].val;
    if (val.type == ENLNG_VAL_MAP || w1_toml_is_aot(val))
      continue;
    if (!w1_toml_emit_key(out, kvs[i].key, kvs[i].klen) ||
        !w1_buf_puts(out, " = ", (size_t)ENLNG_BYTES_MAX_CAP) ||
        !w1_toml_emit_inline(out, val, depth + 1, err, errsz) ||
        !w1_buf_push(out, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
      free(kvs);
      return false;
    }
    *wrote_any = true;
  }

  /* Pass 2: sub-tables [prefix.key] and array-of-tables [[prefix.key]] */
  for (int i = 0; i < n; i++) {
    EnlngVal val = kvs[i].val;
    if (val.type != ENLNG_VAL_MAP && !w1_toml_is_aot(val))
      continue;
    W1Buf next_pfx = {NULL, 0, 0};
    if (prefix && prefix[0] != '\0') {
      if (!w1_buf_puts(&next_pfx, prefix, 65536u) ||
          !w1_buf_push(&next_pfx, '.', 65536u)) {
        w1_buf_free(&next_pfx);
        free(kvs);
        return false;
      }
    }
    if (!w1_toml_emit_key(&next_pfx, kvs[i].key, kvs[i].klen) ||
        !w1_buf_push(&next_pfx, '\0', 65536u)) {
      w1_buf_free(&next_pfx);
      free(kvs);
      return false;
    }
    const char *np = (const char *)next_pfx.data;

    if (val.type == ENLNG_VAL_MAP) {
      if (*wrote_any && !w1_buf_push(out, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&next_pfx);
        free(kvs);
        return false;
      }
      if (!w1_buf_push(out, '[', (size_t)ENLNG_BYTES_MAX_CAP) ||
          !w1_buf_puts(out, np, (size_t)ENLNG_BYTES_MAX_CAP) ||
          !w1_buf_puts(out, "]\n", (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&next_pfx);
        free(kvs);
        return false;
      }
      *wrote_any = true;
      if (!w1_toml_emit_table(out, val.as.m, np, depth + 1, wrote_any, err, errsz)) {
        w1_buf_free(&next_pfx);
        free(kvs);
        return false;
      }
    } else {
      EnlngList *arr = val.as.l;
      for (int k = 0; k < arr->count; k++) {
        if (*wrote_any && !w1_buf_push(out, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
          w1_buf_free(&next_pfx);
          free(kvs);
          return false;
        }
        if (!w1_buf_puts(out, "[[", (size_t)ENLNG_BYTES_MAX_CAP) ||
            !w1_buf_puts(out, np, (size_t)ENLNG_BYTES_MAX_CAP) ||
            !w1_buf_puts(out, "]]\n", (size_t)ENLNG_BYTES_MAX_CAP)) {
          w1_buf_free(&next_pfx);
          free(kvs);
          return false;
        }
        *wrote_any = true;
        if (!w1_toml_emit_table(out, arr->items[k].as.m, np, depth + 1, wrote_any, err, errsz)) {
          w1_buf_free(&next_pfx);
          free(kvs);
          return false;
        }
      }
    }
    w1_buf_free(&next_pfx);
  }
  free(kvs);
  return true;
}

static inline EnlngVal enlng_builtin_to_toml(EnlngVal map_val) {
  EnlngMap *m = w1_need_map("to_toml", map_val);
  W1Buf out = {NULL, 0, 0};
  bool wrote_any = false;
  char err[256];
  err[0] = '\0';
  if (!w1_toml_emit_table(&out, m, "", 0, &wrote_any, err, sizeof(err))) {
    w1_buf_free(&out);
    char msg[300];
    snprintf(msg, sizeof(msg), "to_toml: %s", err[0] ? err : "serialization failed.");
    enlng_throw(msg);
  }
  EnlngVal res = enlng_make_string_len((const char *)(out.data ? out.data : (const uint8_t *)""), out.len);
  w1_buf_free(&out);
  return res;
}

/* =====================================================================
 * 6. Practical YAML Subset Parser (parse_yaml)
 * ===================================================================== */

typedef struct {
  size_t off;    /* byte offset of line start in s */
  size_t len;    /* byte length excluding \r and \n */
  int indent;    /* leading spaces */
  int line_no;
  bool blank;    /* only whitespace or comment */
} W1YLine;

typedef struct {
  const char *s;
  size_t len;
  W1YLine *lines;
  int nlines;
  int cur;
} W1Yaml;

static inline void w1_yaml_free(W1Yaml *y) {
  free(y->lines);
  y->lines = NULL;
  y->nlines = 0;
}

static inline void w1_yaml_fail(W1Yaml *y, int line_no, const char *msg) {
  w1_yaml_free(y);
  char buf[320];
  snprintf(buf, sizeof(buf), "parse_yaml (line %d): %s", line_no, msg);
  enlng_throw(buf);
}

static inline void w1_yaml_build_lines(W1Yaml *y) {
  int cap = 32;
  y->lines = (W1YLine *)malloc(sizeof(W1YLine) * (size_t)cap);
  if (!y->lines)
    w1_yaml_fail(y, 1, "out of memory.");
  size_t pos = 0;
  int line_no = 1;
  while (pos <= y->len) {
    if (pos == y->len && y->nlines > 0)
      break;
    size_t start = pos;
    while (pos < y->len && y->s[pos] != '\n')
      pos++;
    size_t llen = pos - start;
    if (llen > 0 && y->s[start + llen - 1u] == '\r')
      llen--;
    int indent = 0;
    size_t k = 0;
    while (k < llen && y->s[start + k] == ' ') {
      indent++;
      k++;
    }
    if (k < llen && y->s[start + k] == '\t')
      w1_yaml_fail(y, line_no, "tabs are not allowed in YAML indentation.");
    bool blank = (k >= llen || y->s[start + k] == '#');
    if (y->nlines >= cap) {
      cap *= 2;
      W1YLine *nl = (W1YLine *)realloc(y->lines, sizeof(W1YLine) * (size_t)cap);
      if (!nl)
        w1_yaml_fail(y, line_no, "out of memory.");
      y->lines = nl;
    }
    W1YLine *yl = &y->lines[y->nlines++];
    yl->off = start;
    yl->len = llen;
    yl->indent = indent;
    yl->line_no = line_no;
    yl->blank = blank;
    if (pos < y->len && y->s[pos] == '\n') {
      pos++;
      line_no++;
    } else {
      break;
    }
  }
}

static inline void w1_yaml_skip_blank(W1Yaml *y) {
  while (y->cur < y->nlines) {
    W1YLine *yl = &y->lines[y->cur];
    if (yl->blank) {
      y->cur++;
      continue;
    }
    if (yl->indent == 0 && yl->len >= 3u) {
      const char *p = y->s + yl->off;
      if ((memcmp(p, "---", 3u) == 0 || memcmp(p, "...", 3u) == 0) &&
          (yl->len == 3u || p[3] == ' ' || p[3] == '\t' || p[3] == '#')) {
        y->cur++;
        continue;
      }
    }
    break;
  }
}

static inline const char *w1_yaml_strip_comment(const char *p, size_t len, size_t *out_len) {
  while (len > 0 && (p[0] == ' ' || p[0] == '\t')) {
    p++;
    len--;
  }
  for (size_t i = 0; i < len; i++) {
    if (p[i] == '#' && (i == 0 || p[i - 1u] == ' ' || p[i - 1u] == '\t')) {
      len = i;
      break;
    }
  }
  while (len > 0 && (p[len - 1u] == ' ' || p[len - 1u] == '\t'))
    len--;
  *out_len = len;
  return p;
}

static inline EnlngVal w1_yaml_eval_plain_scalar(const char *p, size_t len) {
  if (len == 0)
    return enlng_make_null();
  if ((len == 4u && (memcmp(p, "null", 4u) == 0 || memcmp(p, "Null", 4u) == 0 || memcmp(p, "NULL", 4u) == 0)) ||
      (len == 1u && p[0] == '~'))
    return enlng_make_null();
  if (len == 4u && (memcmp(p, "true", 4u) == 0 || memcmp(p, "True", 4u) == 0 || memcmp(p, "TRUE", 4u) == 0))
    return enlng_make_bool(true);
  if (len == 5u && (memcmp(p, "false", 5u) == 0 || memcmp(p, "False", 5u) == 0 || memcmp(p, "FALSE", 5u) == 0))
    return enlng_make_bool(false);
  if ((len == 4u && (memcmp(p, ".inf", 4u) == 0 || memcmp(p, ".Inf", 4u) == 0 || memcmp(p, ".INF", 4u) == 0)) ||
      (len == 5u && (memcmp(p, "+.inf", 5u) == 0 || memcmp(p, "+.Inf", 5u) == 0 || memcmp(p, "+.INF", 5u) == 0)))
    return enlng_make_float((double)INFINITY);
  if (len == 5u && (memcmp(p, "-.inf", 5u) == 0 || memcmp(p, "-.Inf", 5u) == 0 || memcmp(p, "-.INF", 5u) == 0))
    return enlng_make_float(-(double)INFINITY);
  if (len == 4u && (memcmp(p, ".nan", 4u) == 0 || memcmp(p, ".NaN", 4u) == 0 || memcmp(p, ".NAN", 4u) == 0))
    return enlng_make_float((double)NAN);

  /* Try integer / float */
  if (len < 64u) {
    char buf[64];
    memcpy(buf, p, len);
    buf[len] = '\0';
    if (len >= 3u && buf[0] == '0' && (buf[1] == 'x' || buf[1] == 'X')) {
      errno = 0;
      char *end = NULL;
      long long iv = strtoll(buf, &end, 16);
      if (errno == 0 && end == buf + len)
        return enlng_make_int((int64_t)iv);
    } else if (len >= 3u && buf[0] == '0' && (buf[1] == 'o' || buf[1] == 'O')) {
      errno = 0;
      char *end = NULL;
      long long iv = strtoll(buf + 2, &end, 8);
      if (errno == 0 && end == buf + len)
        return enlng_make_int((int64_t)iv);
    } else if (isdigit((unsigned char)buf[0]) ||
               ((buf[0] == '+' || buf[0] == '-') && len >= 2u && isdigit((unsigned char)buf[1]))) {
      bool has_float = false;
      bool valid = true;
      for (size_t i = (buf[0] == '+' || buf[0] == '-') ? 1u : 0u; i < len; i++) {
        if (buf[i] == '.' || buf[i] == 'e' || buf[i] == 'E')
          has_float = true;
        else if (!isdigit((unsigned char)buf[i]) && buf[i] != '+' && buf[i] != '-')
          valid = false;
      }
      if (valid) {
        if (has_float) {
          char *end = NULL;
          double dv = strtod(buf, &end);
          if (end == buf + len)
            return enlng_make_float(dv);
        } else {
          errno = 0;
          char *end = NULL;
          long long iv = strtoll(buf, &end, 10);
          if (errno == 0 && end == buf + len)
            return enlng_make_int((int64_t)iv);
        }
      }
    }
  }
  return enlng_make_string_len(p, len);
}

static inline char *w1_yaml_parse_dquoted(W1Yaml *y, size_t *pos, int line_no, size_t *out_len) {
  W1Buf b = {NULL, 0, 0};
  (*pos)++; /* opening '"' */
  while (*pos < y->len) {
    unsigned char c = (unsigned char)y->s[*pos];
    if (c == '"') {
      (*pos)++;
      if (!w1_buf_push(&b, '\0', (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&b);
        w1_yaml_fail(y, line_no, "out of memory.");
      }
      *out_len = b.len - 1u;
      return (char *)b.data;
    }
    if (c == '\\') {
      (*pos)++;
      if (*pos >= y->len) {
        w1_buf_free(&b);
        w1_yaml_fail(y, line_no, "unterminated double-quoted escape.");
      }
      unsigned char e = (unsigned char)y->s[(*pos)++];
      uint8_t ch = 0;
      switch (e) {
      case '"': ch = '"'; break;
      case '\\': ch = '\\'; break;
      case '/': ch = '/'; break;
      case 'n': ch = '\n'; break;
      case 'r': ch = '\r'; break;
      case 't': ch = '\t'; break;
      case 'b': ch = '\b'; break;
      case 'f': ch = '\f'; break;
      case '0': ch = '\0'; break;
      case ' ': ch = ' '; break;
      case 'x':
      case 'u':
      case 'U': {
        int nd = (e == 'x') ? 2 : (e == 'u' ? 4 : 8);
        if (*pos + (size_t)nd > y->len) {
          w1_buf_free(&b);
          w1_yaml_fail(y, line_no, "truncated hex/unicode escape.");
        }
        int64_t cp = 0;
        for (int k = 0; k < nd; k++) {
          int hv = w1_hex_val((unsigned char)y->s[(*pos)++]);
          if (hv < 0) {
            w1_buf_free(&b);
            w1_yaml_fail(y, line_no, "invalid hex escape.");
          }
          cp = (cp << 4) | hv;
        }
        char u8[4];
        int n = enlng_u8_encode(cp, u8);
        if (!w1_buf_append(&b, u8, (size_t)n, (size_t)ENLNG_BYTES_MAX_CAP)) {
          w1_buf_free(&b);
          w1_yaml_fail(y, line_no, "out of memory.");
        }
        continue;
      }
      case '\r':
        if (*pos < y->len && y->s[*pos] == '\n') (*pos)++;
        /* fallthrough */
      case '\n':
        while (*pos < y->len && (y->s[*pos] == ' ' || y->s[*pos] == '\t')) (*pos)++;
        continue;
      default:
        ch = e;
        break;
      }
      if (!w1_buf_push(&b, ch, (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&b);
        w1_yaml_fail(y, line_no, "out of memory.");
      }
    } else {
      if (!w1_buf_push(&b, c, (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&b);
        w1_yaml_fail(y, line_no, "out of memory.");
      }
      (*pos)++;
    }
  }
  w1_buf_free(&b);
  w1_yaml_fail(y, line_no, "unterminated double-quoted string.");
  return NULL;
}

static inline char *w1_yaml_parse_squoted(W1Yaml *y, size_t *pos, int line_no, size_t *out_len) {
  W1Buf b = {NULL, 0, 0};
  (*pos)++; /* opening '\'' */
  while (*pos < y->len) {
    unsigned char c = (unsigned char)y->s[*pos];
    if (c == '\'') {
      if (*pos + 1u < y->len && y->s[*pos + 1u] == '\'') {
        if (!w1_buf_push(&b, '\'', (size_t)ENLNG_BYTES_MAX_CAP)) {
          w1_buf_free(&b);
          w1_yaml_fail(y, line_no, "out of memory.");
        }
        *pos += 2u;
        continue;
      }
      (*pos)++;
      if (!w1_buf_push(&b, '\0', (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&b);
        w1_yaml_fail(y, line_no, "out of memory.");
      }
      *out_len = b.len - 1u;
      return (char *)b.data;
    }
    if (!w1_buf_push(&b, c, (size_t)ENLNG_BYTES_MAX_CAP)) {
      w1_buf_free(&b);
      w1_yaml_fail(y, line_no, "out of memory.");
    }
    (*pos)++;
  }
  w1_buf_free(&b);
  w1_yaml_fail(y, line_no, "unterminated single-quoted string.");
  return NULL;
}

static inline void w1_yaml_flow_ws(W1Yaml *y, size_t *pos, int *line_no) {
  while (*pos < y->len) {
    char c = y->s[*pos];
    if (c == ' ' || c == '\t' || c == '\r') {
      (*pos)++;
    } else if (c == '\n') {
      (*pos)++;
      (*line_no)++;
    } else if (c == '#') {
      while (*pos < y->len && y->s[*pos] != '\n')
        (*pos)++;
    } else {
      break;
    }
  }
}

static inline EnlngVal w1_yaml_parse_flow(W1Yaml *y, size_t *pos, int *line_no, int depth) {
  if (depth > ENLNG_FMT_MAX_DEPTH)
    w1_yaml_fail(y, *line_no, "flow nesting depth exceeds 64.");
  w1_yaml_flow_ws(y, pos, line_no);
  if (*pos >= y->len)
    w1_yaml_fail(y, *line_no, "unexpected end of input in flow collection.");
  char c = y->s[*pos];
  if (c == '[') {
    (*pos)++;
    EnlngList *l = enlng_list_create();
    w1_yaml_flow_ws(y, pos, line_no);
    if (*pos < y->len && y->s[*pos] == ']') {
      (*pos)++;
      return enlng_make_list(l);
    }
    for (;;) {
      enlng_list_push(l, w1_yaml_parse_flow(y, pos, line_no, depth + 1));
      w1_yaml_flow_ws(y, pos, line_no);
      if (*pos < y->len && y->s[*pos] == ',') {
        (*pos)++;
        w1_yaml_flow_ws(y, pos, line_no);
        if (*pos < y->len && y->s[*pos] == ']') {
          (*pos)++;
          return enlng_make_list(l);
        }
        continue;
      }
      if (*pos < y->len && y->s[*pos] == ']') {
        (*pos)++;
        return enlng_make_list(l);
      }
      w1_yaml_fail(y, *line_no, "expected ',' or ']' in flow sequence.");
    }
  }
  if (c == '{') {
    (*pos)++;
    EnlngVal m = enlng_make_map(enlng_map_create());
    w1_yaml_flow_ws(y, pos, line_no);
    if (*pos < y->len && y->s[*pos] == '}') {
      (*pos)++;
      return m;
    }
    for (;;) {
      w1_yaml_flow_ws(y, pos, line_no);
      char *key = NULL;
      size_t klen = 0;
      if (*pos < y->len && y->s[*pos] == '"') {
        key = w1_yaml_parse_dquoted(y, pos, *line_no, &klen);
      } else if (*pos < y->len && y->s[*pos] == '\'') {
        key = w1_yaml_parse_squoted(y, pos, *line_no, &klen);
      } else {
        size_t ks = *pos;
        while (*pos < y->len) {
          char kc = y->s[*pos];
          if (kc == ':' && (*pos + 1u >= y->len || y->s[*pos + 1u] == ' ' || y->s[*pos + 1u] == '\t' ||
                            y->s[*pos + 1u] == ',' || y->s[*pos + 1u] == '}' || y->s[*pos + 1u] == '\n' ||
                            y->s[*pos + 1u] == '\r'))
            break;
          if (kc == ',' || kc == '}' || kc == '\n' || kc == '\r')
            break;
          (*pos)++;
        }
        size_t kl = *pos - ks;
        while (kl > 0 && (y->s[ks + kl - 1u] == ' ' || y->s[ks + kl - 1u] == '\t'))
          kl--;
        if (kl == 0)
          w1_yaml_fail(y, *line_no, "expected key in flow mapping.");
        key = (char *)malloc(kl + 1u);
        if (!key) w1_yaml_fail(y, *line_no, "out of memory.");
        memcpy(key, y->s + ks, kl);
        key[kl] = '\0';
        klen = kl;
      }
      w1_yaml_flow_ws(y, pos, line_no);
      if (*pos >= y->len || y->s[*pos] != ':') {
        free(key);
        w1_yaml_fail(y, *line_no, "expected ':' after key in flow mapping.");
      }
      (*pos)++;
      EnlngVal val = w1_yaml_parse_flow(y, pos, line_no, depth + 1);
      enlng_map_set_len(m, key, klen, val);
      free(key);
      w1_yaml_flow_ws(y, pos, line_no);
      if (*pos < y->len && y->s[*pos] == ',') {
        (*pos)++;
        w1_yaml_flow_ws(y, pos, line_no);
        if (*pos < y->len && y->s[*pos] == '}') {
          (*pos)++;
          return m;
        }
        continue;
      }
      if (*pos < y->len && y->s[*pos] == '}') {
        (*pos)++;
        return m;
      }
      w1_yaml_fail(y, *line_no, "expected ',' or '}' in flow mapping.");
    }
  }
  if (c == '"') {
    size_t slen = 0;
    char *str = w1_yaml_parse_dquoted(y, pos, *line_no, &slen);
    EnlngVal v = enlng_make_string_len(str, slen);
    free(str);
    return v;
  }
  if (c == '\'') {
    size_t slen = 0;
    char *str = w1_yaml_parse_squoted(y, pos, *line_no, &slen);
    EnlngVal v = enlng_make_string_len(str, slen);
    free(str);
    return v;
  }
  size_t start = *pos;
  while (*pos < y->len) {
    char ch = y->s[*pos];
    if (ch == ',' || ch == ']' || ch == '}' || ch == '\n' || ch == '\r')
      break;
    if (ch == '#' && *pos > start && (y->s[*pos - 1u] == ' ' || y->s[*pos - 1u] == '\t'))
      break;
    (*pos)++;
  }
  size_t plen = *pos - start;
  while (plen > 0 && (y->s[start + plen - 1u] == ' ' || y->s[start + plen - 1u] == '\t'))
    plen--;
  return w1_yaml_eval_plain_scalar(y->s + start, plen);
}

static inline void w1_yaml_sync_cur(W1Yaml *y, size_t pos) {
  while (y->cur < y->nlines && pos >= y->lines[y->cur].off + y->lines[y->cur].len) {
    if (pos == y->lines[y->cur].off + y->lines[y->cur].len && y->cur + 1 < y->nlines) {
      y->cur++;
      break;
    }
    y->cur++;
  }
}

static inline EnlngVal w1_yaml_parse_block_scalar(W1Yaml *y, int parent_indent, char mode,
                                                  const char *hdr, size_t hdr_len, int line_no) {
  bool folded = (mode == '>');
  int chomp = 0; /* 0: clip, -1: strip, +1: keep */
  int explicit_indent = 0;
  for (size_t i = 1u; i < hdr_len; i++) {
    char c = hdr[i];
    if (c == '-') chomp = -1;
    else if (c == '+') chomp = 1;
    else if (c >= '1' && c <= '9') explicit_indent = c - '0';
    else if (c == ' ' || c == '\t' || c == '#') break;
    else w1_yaml_fail(y, line_no, "invalid block scalar header indicator.");
  }

  y->cur++;
  int content_indent = explicit_indent > 0 ? parent_indent + explicit_indent : -1;
  int start_idx = y->cur;
  if (content_indent < 0) {
    for (int i = start_idx; i < y->nlines; i++) {
      if (!y->lines[i].blank) {
        if (y->lines[i].indent > parent_indent)
          content_indent = y->lines[i].indent;
        break;
      }
    }
  }
  if (content_indent <= parent_indent) {
    /* Empty block scalar */
    while (y->cur < y->nlines && y->lines[y->cur].blank)
      y->cur++;
    return enlng_make_string("");
  }

  W1Buf out = {NULL, 0, 0};
  int trailing_blanks = 0;
  bool have_nonblank = false;
  bool prev_was_plain = false;

  while (y->cur < y->nlines) {
    W1YLine *yl = &y->lines[y->cur];
    if (yl->blank) {
      /* Check if this blank line contains spaces beyond content_indent */
      if ((int)yl->len > content_indent && y->s[yl->off + (size_t)content_indent] != '#') {
        /* falls through as content */
      } else {
        trailing_blanks++;
        y->cur++;
        continue;
      }
    }
    if (yl->indent < content_indent)
      break;

    if (have_nonblank) {
      if (folded) {
        bool cur_indented = (yl->indent > content_indent);
        if (trailing_blanks > 0) {
          for (int b = 0; b < trailing_blanks; b++) {
            if (!w1_buf_push(&out, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
              w1_buf_free(&out);
              w1_yaml_fail(y, yl->line_no, "out of memory.");
            }
          }
          if (cur_indented && !w1_buf_push(&out, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
            w1_buf_free(&out);
            w1_yaml_fail(y, yl->line_no, "out of memory.");
          }
        } else if (prev_was_plain && !cur_indented) {
          if (!w1_buf_push(&out, ' ', (size_t)ENLNG_BYTES_MAX_CAP)) {
            w1_buf_free(&out);
            w1_yaml_fail(y, yl->line_no, "out of memory.");
          }
        } else {
          if (!w1_buf_push(&out, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
            w1_buf_free(&out);
            w1_yaml_fail(y, yl->line_no, "out of memory.");
          }
        }
      } else {
        for (int b = 0; b < trailing_blanks + 1; b++) {
          if (!w1_buf_push(&out, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
            w1_buf_free(&out);
            w1_yaml_fail(y, yl->line_no, "out of memory.");
          }
        }
      }
    } else {
      for (int b = 0; b < trailing_blanks; b++) {
        if (!w1_buf_push(&out, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
          w1_buf_free(&out);
          w1_yaml_fail(y, yl->line_no, "out of memory.");
        }
      }
    }

    trailing_blanks = 0;
    have_nonblank = true;
    prev_was_plain = (yl->indent == content_indent);
    size_t slice_off = yl->off + (size_t)content_indent;
    size_t slice_len = yl->len - (size_t)content_indent;
    if (!w1_buf_append(&out, y->s + slice_off, slice_len, (size_t)ENLNG_BYTES_MAX_CAP)) {
      w1_buf_free(&out);
      w1_yaml_fail(y, yl->line_no, "out of memory.");
    }
    y->cur++;
  }

  if (have_nonblank) {
    if (chomp == 0) {
      if (!w1_buf_push(&out, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
        w1_buf_free(&out);
        w1_yaml_fail(y, line_no, "out of memory.");
      }
    } else if (chomp > 0) {
      for (int b = 0; b < trailing_blanks + 1; b++) {
        if (!w1_buf_push(&out, '\n', (size_t)ENLNG_BYTES_MAX_CAP)) {
          w1_buf_free(&out);
          w1_yaml_fail(y, line_no, "out of memory.");
        }
      }
    }
  }
  EnlngVal v = enlng_make_string_len((const char *)(out.data ? out.data : (const uint8_t *)""), out.len);
  w1_buf_free(&out);
  return v;
}

static inline bool w1_yaml_find_colon(const char *p, size_t len, size_t *colon_pos, size_t *k_end) {
  if (len == 0)
    return false;
  if (p[0] == '"' || p[0] == '\'') {
    char q = p[0];
    size_t i = 1u;
    while (i < len) {
      if (q == '"' && p[i] == '\\' && i + 1u < len) {
        i += 2u;
        continue;
      }
      if (q == '\'' && p[i] == '\'' && i + 1u < len && p[i + 1u] == '\'') {
        i += 2u;
        continue;
      }
      if (p[i] == q) {
        i++;
        break;
      }
      i++;
    }
    while (i < len && (p[i] == ' ' || p[i] == '\t')) i++;
    if (i < len && p[i] == ':' && (i + 1u == len || p[i + 1u] == ' ' || p[i + 1u] == '\t')) {
      *colon_pos = i;
      *k_end = i;
      return true;
    }
    return false;
  }
  for (size_t i = 0; i < len; i++) {
    if (p[i] == '#' && (i == 0 || p[i - 1u] == ' ' || p[i - 1u] == '\t'))
      return false;
    if (p[i] == ':' && (i + 1u == len || p[i + 1u] == ' ' || p[i + 1u] == '\t')) {
      *colon_pos = i;
      *k_end = i;
      return true;
    }
  }
  return false;
}

static inline bool w1_yaml_is_seq_line(const W1Yaml *y, const W1YLine *yl) {
  if (yl->blank) return false;
  size_t k = yl->off + (size_t)yl->indent;
  if (k >= yl->off + yl->len || y->s[k] != '-')
    return false;
  return (k + 1u == yl->off + yl->len || y->s[k + 1u] == ' ' || y->s[k + 1u] == '\t');
}

static inline EnlngVal w1_yaml_parse_node(W1Yaml *y, int depth);

static inline EnlngVal w1_yaml_parse_inline_val(W1Yaml *y, size_t abs_off, size_t len,
                                                int parent_indent, int line_no, int depth) {
  size_t trim_len = 0;
  const char *val_p = w1_yaml_strip_comment(y->s + abs_off, len, &trim_len);
  if (trim_len == 0) {
    y->cur++;
    w1_yaml_skip_blank(y);
    if (y->cur < y->nlines) {
      W1YLine *nxt = &y->lines[y->cur];
      if (nxt->indent > parent_indent || (nxt->indent == parent_indent && w1_yaml_is_seq_line(y, nxt)))
        return w1_yaml_parse_node(y, depth + 1);
    }
    return enlng_make_null();
  }
  if ((val_p[0] == '|' || val_p[0] == '>') && (trim_len == 1u || val_p[1] == '-' || val_p[1] == '+' ||
      (val_p[1] >= '1' && val_p[1] <= '9') || val_p[1] == ' ' || val_p[1] == '\t')) {
    return w1_yaml_parse_block_scalar(y, parent_indent, val_p[0], val_p, trim_len, line_no);
  }
  if (val_p[0] == '[' || val_p[0] == '{') {
    size_t fpos = (size_t)(val_p - y->s);
    int fline = line_no;
    EnlngVal fv = w1_yaml_parse_flow(y, &fpos, &fline, depth + 1);
    while (fpos < y->len && (y->s[fpos] == ' ' || y->s[fpos] == '\t')) fpos++;
    if (fpos < y->len && y->s[fpos] == '#') {
      while (fpos < y->len && y->s[fpos] != '\n') fpos++;
    }
    if (fpos < y->len && y->s[fpos] != '\n' && y->s[fpos] != '\r')
      w1_yaml_fail(y, fline, "unexpected trailing token after flow collection.");
    w1_yaml_sync_cur(y, fpos);
    if (y->cur < y->nlines && fpos >= y->lines[y->cur].off)
      y->cur++;
    return fv;
  }
  if (val_p[0] == '"' || val_p[0] == '\'') {
    size_t qpos = (size_t)(val_p - y->s);
    size_t slen = 0;
    char *str = (val_p[0] == '"') ? w1_yaml_parse_dquoted(y, &qpos, line_no, &slen)
                                  : w1_yaml_parse_squoted(y, &qpos, line_no, &slen);
    while (qpos < y->len && (y->s[qpos] == ' ' || y->s[qpos] == '\t')) qpos++;
    if (qpos < y->len && y->s[qpos] == '#') {
      while (qpos < y->len && y->s[qpos] != '\n') qpos++;
    }
    if (qpos < y->len && y->s[qpos] != '\n' && y->s[qpos] != '\r') {
      free(str);
      w1_yaml_fail(y, line_no, "unexpected trailing token after quoted string.");
    }
    EnlngVal sv = enlng_make_string_len(str, slen);
    free(str);
    w1_yaml_sync_cur(y, qpos);
    if (y->cur < y->nlines && qpos >= y->lines[y->cur].off)
      y->cur++;
    return sv;
  }
  y->cur++;
  return w1_yaml_eval_plain_scalar(val_p, trim_len);
}

static inline char *w1_yaml_extract_key(W1Yaml *y, size_t abs_off, size_t k_end, int line_no, size_t *out_len) {
  const char *p = y->s + abs_off;
  if (p[0] == '"' || p[0] == '\'') {
    size_t qpos = abs_off;
    return (p[0] == '"') ? w1_yaml_parse_dquoted(y, &qpos, line_no, out_len)
                         : w1_yaml_parse_squoted(y, &qpos, line_no, out_len);
  }
  while (k_end > 0 && (p[k_end - 1u] == ' ' || p[k_end - 1u] == '\t'))
    k_end--;
  if (k_end == 0)
    w1_yaml_fail(y, line_no, "empty mapping key.");
  char *key = (char *)malloc(k_end + 1u);
  if (!key) w1_yaml_fail(y, line_no, "out of memory.");
  memcpy(key, p, k_end);
  key[k_end] = '\0';
  *out_len = k_end;
  return key;
}

static inline EnlngVal w1_yaml_parse_map_at(W1Yaml *y, int map_indent, int depth) {
  if (depth > ENLNG_FMT_MAX_DEPTH)
    w1_yaml_fail(y, y->lines[y->cur].line_no, "YAML mapping nesting depth exceeds 64.");
  EnlngVal m = enlng_make_map(enlng_map_create());
  for (;;) {
    w1_yaml_skip_blank(y);
    if (y->cur >= y->nlines)
      break;
    W1YLine *yl = &y->lines[y->cur];
    if (yl->indent < map_indent)
      break;
    if (yl->indent > map_indent)
      w1_yaml_fail(y, yl->line_no, "unexpected indentation in mapping.");
    if (w1_yaml_is_seq_line(y, yl))
      break;
    size_t content_off = yl->off + (size_t)yl->indent;
    size_t content_len = yl->len - (size_t)yl->indent;
    size_t colon = 0, k_end = 0;
    if (!w1_yaml_find_colon(y->s + content_off, content_len, &colon, &k_end))
      w1_yaml_fail(y, yl->line_no, "expected 'key: value' in mapping.");
    size_t klen = 0;
    char *key = w1_yaml_extract_key(y, content_off, k_end, yl->line_no, &klen);
    EnlngVal val = w1_yaml_parse_inline_val(y, content_off + colon + 1u,
                                            content_len - (colon + 1u),
                                            map_indent, yl->line_no, depth);
    enlng_map_set_len(m, key, klen, val);
    free(key);
  }
  return m;
}

static inline EnlngVal w1_yaml_parse_seq_at(W1Yaml *y, int seq_indent, int depth) {
  if (depth > ENLNG_FMT_MAX_DEPTH)
    w1_yaml_fail(y, y->lines[y->cur].line_no, "YAML sequence nesting depth exceeds 64.");
  EnlngList *l = enlng_list_create();
  for (;;) {
    w1_yaml_skip_blank(y);
    if (y->cur >= y->nlines)
      break;
    W1YLine *yl = &y->lines[y->cur];
    if (yl->indent < seq_indent)
      break;
    if (yl->indent > seq_indent)
      w1_yaml_fail(y, yl->line_no, "unexpected indentation in sequence.");
    if (!w1_yaml_is_seq_line(y, yl))
      break;

    size_t after_dash_off = yl->off + (size_t)yl->indent + 1u;
    size_t after_dash_len = yl->len - (size_t)yl->indent - 1u;
    size_t skip = 0;
    while (skip < after_dash_len && (y->s[after_dash_off + skip] == ' ' || y->s[after_dash_off + skip] == '\t'))
      skip++;
    size_t item_off = after_dash_off + skip;
    size_t item_len = after_dash_len - skip;
    int item_col = yl->indent + 1 + (int)skip;

    size_t trim_len = 0;
    const char *stripped = w1_yaml_strip_comment(y->s + item_off, item_len, &trim_len);
    if (trim_len == 0) {
      y->cur++;
      w1_yaml_skip_blank(y);
      if (y->cur < y->nlines && y->lines[y->cur].indent > seq_indent) {
        enlng_list_push(l, w1_yaml_parse_node(y, depth + 1));
      } else {
        enlng_list_push(l, enlng_make_null());
      }
      continue;
    }

    size_t colon = 0, k_end = 0;
    if (w1_yaml_find_colon(y->s + item_off, item_len, &colon, &k_end)) {
      if (depth + 1 > ENLNG_FMT_MAX_DEPTH)
        w1_yaml_fail(y, yl->line_no, "YAML map-in-sequence nesting depth exceeds 64.");
      EnlngVal m = enlng_make_map(enlng_map_create());
      size_t klen = 0;
      char *key = w1_yaml_extract_key(y, item_off, k_end, yl->line_no, &klen);
      EnlngVal val = w1_yaml_parse_inline_val(y, item_off + colon + 1u,
                                              item_len - (colon + 1u),
                                              item_col, yl->line_no, depth + 1);
      enlng_map_set_len(m, key, klen, val);
      free(key);

      /* Merge subsequent sibling keys at item_col into the same map */
      for (;;) {
        w1_yaml_skip_blank(y);
        if (y->cur >= y->nlines)
          break;
        W1YLine *ny = &y->lines[y->cur];
        if (ny->indent != item_col || w1_yaml_is_seq_line(y, ny))
          break;
        size_t noff = ny->off + (size_t)ny->indent;
        size_t nlen = ny->len - (size_t)ny->indent;
        size_t nc = 0, nk = 0;
        if (!w1_yaml_find_colon(y->s + noff, nlen, &nc, &nk))
          w1_yaml_fail(y, ny->line_no, "expected 'key: value' inside sequence map item.");
        size_t nklen = 0;
        char *nkey = w1_yaml_extract_key(y, noff, nk, ny->line_no, &nklen);
        EnlngVal nval = w1_yaml_parse_inline_val(y, noff + nc + 1u, nlen - (nc + 1u),
                                                 item_col, ny->line_no, depth + 1);
        enlng_map_set_len(m, nkey, nklen, nval);
        free(nkey);
      }
      enlng_list_push(l, m);
    } else if (stripped[0] == '-' && (trim_len == 1u || stripped[1] == ' ' || stripped[1] == '\t')) {
      w1_yaml_fail(y, yl->line_no, "compact nested '- -' sequences are not supported; indent on next line.");
    } else {
      EnlngVal iv = w1_yaml_parse_inline_val(y, item_off, item_len, seq_indent, yl->line_no, depth);
      enlng_list_push(l, iv);
    }
  }
  return enlng_make_list(l);
}

static inline EnlngVal w1_yaml_parse_node(W1Yaml *y, int depth) {
  w1_yaml_skip_blank(y);
  if (y->cur >= y->nlines)
    return enlng_make_null();
  W1YLine *yl = &y->lines[y->cur];
  if (w1_yaml_is_seq_line(y, yl))
    return w1_yaml_parse_seq_at(y, yl->indent, depth);
  size_t off = yl->off + (size_t)yl->indent;
  size_t len = yl->len - (size_t)yl->indent;
  size_t colon = 0, k_end = 0;
  if (w1_yaml_find_colon(y->s + off, len, &colon, &k_end))
    return w1_yaml_parse_map_at(y, yl->indent, depth);
  return w1_yaml_parse_inline_val(y, off, len, yl->indent, yl->line_no, depth);
}

static inline EnlngVal enlng_builtin_parse_yaml(EnlngVal text_val) {
  const char *s = enlng_need_text("parse_yaml", text_val);
  size_t len = enlng_str_val_len(text_val);
  W1Yaml y;
  memset(&y, 0, sizeof(y));
  y.s = s;
  y.len = len;
  w1_yaml_build_lines(&y);
  w1_yaml_skip_blank(&y);
  if (y.cur >= y.nlines) {
    w1_yaml_free(&y);
    return enlng_make_null();
  }
  EnlngVal res = w1_yaml_parse_node(&y, 0);
  w1_yaml_skip_blank(&y);
  if (y.cur < y.nlines) {
    int bad_ln = y.lines[y.cur].line_no;
    w1_yaml_fail(&y, bad_ln, "unexpected trailing content after YAML document.");
  }
  w1_yaml_free(&y);
  return res;
}

#endif /* ENLNG_WAVE1_COMPRESS_FORMATS_INC */

/* --- Input: read_line() is null at the end of the input --- */
static inline EnlngVal enlng_builtin_read_line(void) {
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");
  char chunk[1024];
  bool got = false;
  while (fgets(chunk, sizeof(chunk), stdin)) {
    got = true;
    size_t n = strlen(chunk);
    bool done = n > 0 && chunk[n - 1] == '\n';
    while (n > 0 && (chunk[n - 1] == '\n' || chunk[n - 1] == '\r'))
      chunk[--n] = '\0';
    enlng_buf_add(&b, chunk);
    if (done)
      break;
  }
  EnlngVal v = got ? enlng_make_string(b.s) : enlng_make_null();
  free(b.s);
  return v;
}

static inline EnlngVal enlng_builtin_read_all_input(void) {
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");
  char chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof(chunk) - 1, stdin)) > 0) {
    chunk[n] = '\0';
    enlng_buf_add(&b, chunk);
  }
  EnlngVal v = enlng_make_string(b.s);
  free(b.s);
  return v;
}

/* --- Sentences of 5.6: power, taking apart, kinds, tests, bytes, network -- */
/* (enlng_call_hook is forward-defined near enlng_throw) */

/* 2 to the power of 10. Whole numbers give a whole number. */
static inline EnlngVal enlng_builtin_power(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_INT && b.type == ENLNG_VAL_INT && b.as.i >= 0) {
    int64_t r = 1, base = a.as.i, e = b.as.i;
    while (e > 0) {
      if ((e & 1) && __builtin_mul_overflow(r, base, &r))
        return enlng_big_power(a, b.as.i);
      e >>= 1;
      if (e > 0 && __builtin_mul_overflow(base, base, &base))
        return enlng_big_power(a, b.as.i);
    }
    return enlng_make_int(r);
  }
  if (a.type == ENLNG_VAL_BIG && b.type == ENLNG_VAL_INT && b.as.i >= 0)
    return enlng_big_power(a, b.as.i);
  return enlng_make_float(pow(enlng_need_num("power", a), enlng_need_num("power", b)));
}

/* --- Tests ------------------------------------------------------------- */
static int enlng_tests_passed = 0, enlng_tests_failed = 0;

static void enlng_tests_report(void) {
  if (enlng_tests_passed + enlng_tests_failed == 0)
    return;
  printf("\n%d passed, %d failed\n", enlng_tests_passed, enlng_tests_failed);
  fflush(stdout);
  if (enlng_tests_failed > 0)
    _Exit(1);
}

static inline EnlngVal enlng_builtin_test_result(EnlngVal name, EnlngVal ok,
                                                 EnlngVal msg) {
  if (enlng_tests_passed + enlng_tests_failed == 0)
    atexit(enlng_tests_report);
  char nb[64], mb[64];
  const char *n = enlng_val_to_str_buf(name, nb, sizeof(nb));
  if (enlng_is_truthy(ok)) {
    enlng_tests_passed++;
    printf("passed: %s\n", n);
  } else {
    enlng_tests_failed++;
    printf("FAILED: %s\n        %s\n", n, enlng_val_to_str_buf(msg, mb, sizeof(mb)));
  }
  fflush(stdout);
  return enlng_make_null();
}

/* stop the program */
static inline EnlngVal enlng_builtin_stop_program(void) {
  fflush(stdout);
  exit(0);
  return enlng_make_null();
}

/* --- Taking a list or map apart ----------------------------------------- */
/* remember name and age from person: part i of a list, or the key of a map */
static inline EnlngVal enlng_builtin_take_part(EnlngVal v, EnlngVal index,
                                               EnlngVal key) {
  char msg[300];
  if (v.type == ENLNG_VAL_MAP && v.as.m) {
    const char *k = key.type == ENLNG_VAL_STRING && key.as.s ? key.as.s : "";
    if (enlng_map_has(v, k))
      return enlng_map_get(v, k);
    snprintf(msg, sizeof(msg), "The map has no key '%s' to take out.", k);
    enlng_throw(msg);
  }
  if (v.type == ENLNG_VAL_LIST && v.as.l) {
    int64_t i = index.as.i;
    if (i < v.as.l->count)
      return v.as.l->items[i];
    snprintf(msg, sizeof(msg),
             "The list has %d item%s, so there is nothing for name number %lld.",
             v.as.l->count, v.as.l->count == 1 ? "" : "s", (long long)i + 1);
    enlng_throw(msg);
  }
  snprintf(msg, sizeof(msg), "Only a list or a map can be taken apart, but got %s.",
           enlng_kind(v));
  enlng_throw(msg);
  return enlng_make_null();
}

/* for each key and value in a map: the map as a list of [key, value] */
static inline EnlngVal enlng_builtin_pairs_of(EnlngVal v) {
  if (v.type != ENLNG_VAL_MAP)
    return v;
  EnlngVal ks = enlng_builtin_keys(v);
  EnlngList *out = enlng_list_create();
  for (int i = 0; ks.as.l && i < ks.as.l->count; i++) {
    EnlngList *pair = enlng_list_create();
    enlng_list_push(pair, ks.as.l->items[i]);
    enlng_list_push(pair, enlng_map_get(v, ks.as.l->items[i].as.s));
    enlng_list_push(out, enlng_make_list(pair));
  }
  return enlng_make_list(out);
}

/* --- Builtin Table Fragment for ENLNG_MORE_BUILTINS3 ------------------- */
#define ENLNG_FFI_V2_BUILTINS(X)                                              \
  X(bytes_ptr, 1) X(mem_alloc, 1) X(mem_free, 1) X(mem_read_bytes, 2)         \
  X(mem_write_bytes, 2)                                                       \
  X(ptr_read_i8, 2) X(ptr_read_u8, 2) X(ptr_read_i16, 2) X(ptr_read_i32, 2)   \
  X(ptr_read_i64, 2) X(ptr_read_f32, 2) X(ptr_read_f64, 2) X(ptr_read_ptr, 2) \
  X(ptr_write_i8, 3) X(ptr_write_u8, 3) X(ptr_write_i16, 3)                   \
  X(ptr_write_i32, 3) X(ptr_write_i64, 3) X(ptr_write_f32, 3)                 \
  X(ptr_write_f64, 3) X(ptr_write_ptr, 3)                                     \
  X(struct_pack, 2) X(struct_unpack, 2)                                       \
  X(ffi_callback, 2) X(ffi_callback_free, 1)

/* --- Callback Exception Bridge & Re-entrant GIL Guard ------------------ */
static ENLNG_TLS int enlng_cb_failed = 0;
static ENLNG_TLS char enlng_cb_err[512];
static ENLNG_TLS int enlng_ffi_gil_held = 0;

/* --- U64 & Bytes Helpers ----------------------------------------------- */
static inline bool enlng_val_to_u64(EnlngVal v, uint64_t *out) {
  if (v.type == ENLNG_VAL_INT) {
    if (v.as.i < 0)
      return false;
    *out = (uint64_t)v.as.i;
    return true;
  }
  if (v.type == ENLNG_VAL_BIG && v.as.s) {
    const char *p = v.as.s;
    if (*p == '-')
      return false;
    if (*p == '+')
      p++;
    if (!*p)
      return false;
    uint64_t acc = 0;
    for (; *p; p++) {
      if (*p < '0' || *p > '9')
        return false;
      uint64_t d = (uint64_t)(*p - '0');
      if (acc > (UINT64_MAX - d) / 10u)
        return false;
      acc = acc * 10u + d;
    }
    *out = acc;
    return true;
  }
  return false;
}

static inline EnlngVal enlng_make_u64(uint64_t u) {
  if (u <= (uint64_t)INT64_MAX)
    return enlng_make_int((int64_t)u);
  char buf[32];
  snprintf(buf, sizeof(buf), "%llu", (unsigned long long)u);
  EnlngVal r = enlng_make_string(buf);
  r.type = ENLNG_VAL_BIG;
  return r;
}

static inline EnlngBytes *enlng_ffi_need_bytes(const char *fn, EnlngVal v) {
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes)
    return v.as.bytes;
  char msg[200];
  snprintf(msg, sizeof(msg), "'%s' needs bytes, but got %s.", fn, enlng_kind(v));
  enlng_throw(msg);
  return NULL;
}

/* x is a number / x is a whole number / x is a text / ... */
static inline EnlngVal enlng_builtin_is_kind(EnlngVal v, EnlngVal kind) {
  const char *k = kind.type == ENLNG_VAL_STRING && kind.as.s ? kind.as.s : "";
  bool r = false;
  if (strcmp(k, "number") == 0) {
    r = enlng_is_num(v);
  } else if (strcmp(k, "whole number") == 0) {
    r = enlng_is_whole(v);
  } else if (strcmp(k, "small number") == 0) {
    r = v.type == ENLNG_VAL_INT && v.as.i >= -2147483648LL &&
        v.as.i <= 2147483647LL;
  } else if (strcmp(k, "unsigned whole number") == 0) {
    uint64_t u = 0;
    r = enlng_val_to_u64(v, &u);
  } else if (strcmp(k, "small float") == 0) {
    r = v.type == ENLNG_VAL_FLOAT || v.type == ENLNG_VAL_INT;
  } else if (strcmp(k, "boolean") == 0) {
    r = v.type == ENLNG_VAL_BOOL;
  } else if (strcmp(k, "pointer") == 0) {
    r = v.type == ENLNG_VAL_NULL || v.type == ENLNG_VAL_INT ||
        v.type == ENLNG_VAL_BYTES;
  } else if (strcmp(k, "decimal") == 0) {
    r = v.type == ENLNG_VAL_FLOAT;
  } else if (strcmp(k, "text") == 0) {
    r = v.type == ENLNG_VAL_STRING;
  } else if (strcmp(k, "list") == 0) {
    r = v.type == ENLNG_VAL_LIST;
  } else if (strcmp(k, "map") == 0) {
    r = v.type == ENLNG_VAL_MAP;
  } else if (strcmp(k, "function") == 0) {
    r = v.type == ENLNG_VAL_FUNC;
  } else if (strcmp(k, "bytes") == 0) {
    r = v.type == ENLNG_VAL_BYTES;
  } else if (strcmp(k, "generator") == 0) {
    r = v.type == ENLNG_VAL_GEN;
  } else if (strcmp(k, "tensor") == 0) {
    r = v.type == ENLNG_VAL_TENSOR;
  }
  return enlng_make_bool(r);
}

/* --- Cross-Platform C FFI Loader & ABI Dispatcher --- */
#if !defined(__EMSCRIPTEN__) && !defined(ENLNG_NO_DLOPEN)
#define ENLNG_FFI_MAX_LIBS 64
#define ENLNG_FFI_MAX_SYMS 256

typedef struct {
  char *name;
  void *handle;
} EnlngFfiLibCache;

typedef struct {
  char *lib;
  char *sym;
  void *fn;
} EnlngFfiSymCache;

static EnlngFfiLibCache enlng_ffi_libs[ENLNG_FFI_MAX_LIBS];
static int enlng_ffi_lib_count = 0;
static EnlngFfiSymCache enlng_ffi_syms[ENLNG_FFI_MAX_SYMS];
static int enlng_ffi_sym_count = 0;
static int enlng_ffi_sym_next = 0;

static inline char *enlng_ffi_dup_str(const char *s) {
  size_t n = strlen(s) + 1;
  char *p = (char *)malloc(n);
  if (!p)
    enlng_out_of_memory(n);
  memcpy(p, s, n);
  return p;
}

static inline void *enlng_ffi_cache_find_lib(const char *name) {
  for (int i = 0; i < enlng_ffi_lib_count; i++) {
    if (strcmp(enlng_ffi_libs[i].name, name) == 0)
      return enlng_ffi_libs[i].handle;
  }
  return NULL;
}

static inline void enlng_ffi_cache_add_lib(const char *name, void *handle) {
  if (!handle || enlng_ffi_lib_count >= ENLNG_FFI_MAX_LIBS)
    return;
  enlng_ffi_libs[enlng_ffi_lib_count].name = enlng_ffi_dup_str(name);
  enlng_ffi_libs[enlng_ffi_lib_count].handle = handle;
  enlng_ffi_lib_count++;
}

static inline void *enlng_ffi_cache_find_sym(const char *lib, const char *sym) {
  for (int i = 0; i < enlng_ffi_sym_count; i++) {
    if (strcmp(enlng_ffi_syms[i].lib, lib) == 0 &&
        strcmp(enlng_ffi_syms[i].sym, sym) == 0)
      return enlng_ffi_syms[i].fn;
  }
  return NULL;
}

static inline void enlng_ffi_cache_add_sym(const char *lib, const char *sym, void *fn) {
  if (!fn)
    return;
  int idx;
  if (enlng_ffi_sym_count < ENLNG_FFI_MAX_SYMS) {
    idx = enlng_ffi_sym_count++;
  } else {
    idx = enlng_ffi_sym_next;
    enlng_ffi_sym_next = (enlng_ffi_sym_next + 1) % ENLNG_FFI_MAX_SYMS;
    free(enlng_ffi_syms[idx].lib);
    free(enlng_ffi_syms[idx].sym);
  }
  enlng_ffi_syms[idx].lib = enlng_ffi_dup_str(lib);
  enlng_ffi_syms[idx].sym = enlng_ffi_dup_str(sym);
  enlng_ffi_syms[idx].fn = fn;
}

#ifdef _WIN32
static inline HMODULE enlng_ffi_win_load(const char *dll_name) {
  void *cached = enlng_ffi_cache_find_lib(dll_name);
  if (cached)
    return (HMODULE)cached;
  HMODULE h = LoadLibraryA(dll_name);
  if (h)
    enlng_ffi_cache_add_lib(dll_name, (void *)h);
  return h;
}

static inline void *enlng_ffi_win_proc(HMODULE h, const char *sym) {
  union {
    FARPROC fp;
    void *p;
  } u;
  u.p = NULL;
  u.fp = GetProcAddress(h, sym);
  return u.p;
}
#else
static inline void *enlng_ffi_posix_open(const char *path) {
  void *cached = enlng_ffi_cache_find_lib(path);
  if (cached)
    return cached;
  void *h = dlopen(path, RTLD_LAZY);
  if (h)
    enlng_ffi_cache_add_lib(path, h);
  return h;
}

#ifdef __linux__
static inline void *enlng_ffi_linux_std_sym(const char *sym) {
  typedef void (*EnlngFfiVoidFn)(void);
  struct EnlngStdSym {
    const char *name;
    EnlngFfiVoidFn fn;
  };
  static const struct EnlngStdSym tbl[] = {
      {"qsort", (EnlngFfiVoidFn)qsort},
      {"abs", (EnlngFfiVoidFn)(abs)},
      {"llabs", (EnlngFfiVoidFn)(llabs)},
      {"strcmp", (EnlngFfiVoidFn)(strcmp)},
      {"strncmp", (EnlngFfiVoidFn)(strncmp)},
      {"memcmp", (EnlngFfiVoidFn)(memcmp)},
      {"strlen", (EnlngFfiVoidFn)(strlen)},
      {"strtoll", (EnlngFfiVoidFn)(strtoll)},
      {"strtoull", (EnlngFfiVoidFn)(strtoull)},
      {"isdigit", (EnlngFfiVoidFn)(isdigit)},
      {"isspace", (EnlngFfiVoidFn)(isspace)},
      {"isalpha", (EnlngFfiVoidFn)(isalpha)},
      {"raise", (EnlngFfiVoidFn)(raise)},
      {"sin", (EnlngFfiVoidFn)(sin)},
      {"cos", (EnlngFfiVoidFn)(cos)},
      {"tan", (EnlngFfiVoidFn)(tan)},
      {"sqrt", (EnlngFfiVoidFn)(sqrt)},
      {"pow", (EnlngFfiVoidFn)(pow)},
      {"fabs", (EnlngFfiVoidFn)(fabs)},
      {"floor", (EnlngFfiVoidFn)(floor)},
      {"ceil", (EnlngFfiVoidFn)(ceil)},
      {"atan2", (EnlngFfiVoidFn)(atan2)},
      {"sinf", (EnlngFfiVoidFn)(sinf)},
      {"cosf", (EnlngFfiVoidFn)(cosf)},
      {"sqrtf", (EnlngFfiVoidFn)(sqrtf)},
      {"fabsf", (EnlngFfiVoidFn)(fabsf)},
      {"powf", (EnlngFfiVoidFn)(powf)},
  };
  for (size_t i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
    if (strcmp(tbl[i].name, sym) == 0) {
      union {
        EnlngFfiVoidFn fp;
        void *p;
      } u;
      u.p = NULL;
      u.fp = tbl[i].fn;
      return u.p;
    }
  }
  return NULL;
}
#endif
#endif
#endif /* !__EMSCRIPTEN__ && !ENLNG_NO_DLOPEN */

static inline void *enlng_ffi_sym(const char *lib, const char *sym) {
#if defined(__EMSCRIPTEN__) || defined(ENLNG_NO_DLOPEN)
  (void)lib;
  (void)sym;
  enlng_throw("C library calls are not available in this environment.");
  return NULL;
#else
  char msg[384];
  if (!lib || !lib[0]) {
    enlng_throw("C library call needs a library name.");
    return NULL;
  }
  if (!sym || !sym[0]) {
    enlng_throw("C library call needs a function name.");
    return NULL;
  }
  void *fn = enlng_ffi_cache_find_sym(lib, sym);
  if (fn)
    return fn;
#ifdef _WIN32
  bool is_std_alias = strcmp(lib, "libm") == 0 || strcmp(lib, "m") == 0 ||
                      strcmp(lib, "libc") == 0 || strcmp(lib, "c") == 0;
  if (is_std_alias) {
    HMODULE h_ucrt = enlng_ffi_win_load("ucrtbase.dll");
    if (h_ucrt)
      fn = enlng_ffi_win_proc(h_ucrt, sym);
    HMODULE h_msvc = NULL;
    if (!fn) {
      h_msvc = enlng_ffi_win_load("msvcrt.dll");
      if (h_msvc)
        fn = enlng_ffi_win_proc(h_msvc, sym);
    }
    if (!h_ucrt && !h_msvc) {
      snprintf(msg, sizeof(msg),
               "Could not open C library '%.160s' (ucrtbase.dll / msvcrt.dll).",
               lib);
      enlng_throw(msg);
      return NULL;
    }
    if (!fn) {
      snprintf(msg, sizeof(msg),
               "Could not find C function '%.120s' in library '%.120s'.", sym,
               lib);
      enlng_throw(msg);
      return NULL;
    }
  } else {
    HMODULE h = enlng_ffi_win_load(lib);
    if (!h) {
      size_t n = strlen(lib);
      char *alt = (char *)malloc(n + 5);
      if (!alt)
        enlng_out_of_memory(n + 5);
      memcpy(alt, lib, n);
      memcpy(alt + n, ".dll", 5);
      h = enlng_ffi_win_load(alt);
      free(alt);
    }
    if (!h) {
      snprintf(msg, sizeof(msg), "Could not open C library '%.200s'.", lib);
      enlng_throw(msg);
      return NULL;
    }
    fn = enlng_ffi_win_proc(h, sym);
    if (!fn) {
      snprintf(msg, sizeof(msg),
               "Could not find C function '%.120s' in library '%.120s'.", sym,
               lib);
      enlng_throw(msg);
      return NULL;
    }
  }
#else
  void *h = NULL;
  bool is_std_libm = strcmp(lib, "libm") == 0 || strcmp(lib, "m") == 0;
  bool is_std_libc = strcmp(lib, "libc") == 0 || strcmp(lib, "c") == 0;
  if (is_std_libm) {
#ifdef __APPLE__
    h = enlng_ffi_posix_open("libSystem.B.dylib");
#else
    h = enlng_ffi_posix_open("libm.so.6");
    if (!h)
      h = enlng_ffi_posix_open("libm.so");
#endif
  } else if (is_std_libc) {
#ifdef __APPLE__
    h = enlng_ffi_posix_open("libSystem.B.dylib");
#else
    h = enlng_ffi_posix_open("libc.so.6");
    if (!h)
      h = enlng_ffi_posix_open("libc.so");
#endif
  } else {
    h = enlng_ffi_posix_open(lib);
    if (!h) {
      size_t n = strlen(lib);
#ifdef __APPLE__
      const char *sfx = ".dylib";
      size_t sfx_len = 7;
#else
      const char *sfx = ".so";
      size_t sfx_len = 4;
#endif
      char *alt = (char *)malloc(n + sfx_len);
      if (!alt)
        enlng_out_of_memory(n + sfx_len);
      memcpy(alt, lib, n);
      memcpy(alt + n, sfx, sfx_len);
      h = enlng_ffi_posix_open(alt);
      free(alt);
    }
  }
  if (h) {
    (void)dlerror();
    fn = dlsym(h, sym);
  }
#ifdef __linux__
  if (!fn && (is_std_libm || is_std_libc))
    fn = enlng_ffi_linux_std_sym(sym);
#endif
  if (!h && !fn) {
    snprintf(msg, sizeof(msg), "Could not open C library '%.200s'.", lib);
    enlng_throw(msg);
    return NULL;
  }
  if (!fn) {
    snprintf(msg, sizeof(msg),
             "Could not find C function '%.120s' in library '%.120s'.", sym,
             lib);
    enlng_throw(msg);
    return NULL;
  }
#endif
  enlng_ffi_cache_add_sym(lib, sym, fn);
  return fn;
#endif
}

#define ENLNG_FFI_CHECK_CB_ERR()                                               \
  do {                                                                         \
    enlng_ffi_gil_held--;                                                      \
    if (enlng_cb_failed) {                                                     \
      enlng_cb_failed = 0;                                                     \
      enlng_throw(enlng_cb_err);                                               \
    }                                                                          \
  } while (0)

#define ENLNG_FFI_CALL_CASE(ret_t, fn_ptr, TYPES, VALS)                        \
  do {                                                                         \
    switch (ret_t) {                                                           \
    case ENLNG_FFI_VOID: {                                                     \
      typedef void (*enlng_fn_t) TYPES;                                        \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      enlng_ffi_gil_held++;                                                    \
      enlng_f_ VALS;                                                           \
      ENLNG_FFI_CHECK_CB_ERR();                                                \
      return enlng_make_null();                                                \
    }                                                                          \
    case ENLNG_FFI_I64: {                                                      \
      typedef int64_t (*enlng_fn_t) TYPES;                                     \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      enlng_ffi_gil_held++;                                                    \
      int64_t enlng_r_ = enlng_f_ VALS;                                        \
      ENLNG_FFI_CHECK_CB_ERR();                                                \
      return enlng_make_int(enlng_r_);                                         \
    }                                                                          \
    case ENLNG_FFI_I32: {                                                      \
      typedef int32_t (*enlng_fn_t) TYPES;                                     \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      enlng_ffi_gil_held++;                                                    \
      int32_t enlng_r_ = enlng_f_ VALS;                                        \
      ENLNG_FFI_CHECK_CB_ERR();                                                \
      return enlng_make_int((int64_t)enlng_r_);                                \
    }                                                                          \
    case ENLNG_FFI_U64: {                                                      \
      typedef uint64_t (*enlng_fn_t) TYPES;                                    \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      enlng_ffi_gil_held++;                                                    \
      uint64_t enlng_r_ = enlng_f_ VALS;                                       \
      ENLNG_FFI_CHECK_CB_ERR();                                                \
      return enlng_make_u64(enlng_r_);                                         \
    }                                                                          \
    case ENLNG_FFI_F64: {                                                      \
      typedef double (*enlng_fn_t) TYPES;                                      \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      enlng_ffi_gil_held++;                                                    \
      double enlng_r_ = enlng_f_ VALS;                                         \
      ENLNG_FFI_CHECK_CB_ERR();                                                \
      return enlng_make_float(enlng_r_);                                       \
    }                                                                          \
    case ENLNG_FFI_F32: {                                                      \
      typedef float (*enlng_fn_t) TYPES;                                       \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      enlng_ffi_gil_held++;                                                    \
      float enlng_r_ = enlng_f_ VALS;                                          \
      ENLNG_FFI_CHECK_CB_ERR();                                                \
      return enlng_make_float((double)enlng_r_);                               \
    }                                                                          \
    case ENLNG_FFI_BOOL: {                                                     \
      typedef bool (*enlng_fn_t) TYPES;                                        \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      enlng_ffi_gil_held++;                                                    \
      bool enlng_r_ = enlng_f_ VALS;                                           \
      ENLNG_FFI_CHECK_CB_ERR();                                                \
      return enlng_make_bool(enlng_r_);                                        \
    }                                                                          \
    case ENLNG_FFI_CSTR: {                                                     \
      typedef const char *(*enlng_fn_t) TYPES;                                 \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      enlng_ffi_gil_held++;                                                    \
      const char *enlng_r_ = enlng_f_ VALS;                                    \
      ENLNG_FFI_CHECK_CB_ERR();                                                \
      return enlng_r_ ? enlng_make_string(enlng_r_) : enlng_make_null();       \
    }                                                                          \
    case ENLNG_FFI_PTR: {                                                      \
      typedef void *(*enlng_fn_t) TYPES;                                       \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      enlng_ffi_gil_held++;                                                    \
      void *enlng_r_ = enlng_f_ VALS;                                          \
      ENLNG_FFI_CHECK_CB_ERR();                                                \
      return enlng_r_ ? enlng_make_int((int64_t)(intptr_t)enlng_r_)            \
                      : enlng_make_null();                                     \
    }                                                                          \
    default:                                                                   \
      enlng_throw("Unknown C library return kind.");                           \
      return enlng_make_null();                                                \
    }                                                                          \
  } while (0)

#if !defined(__i386__) && !defined(_M_IX86)
/* 3-way argument type helpers: 0 = int64_t, 1 = double, 2 = float */
#define ENLNG_FFI_K0 int64_t
#define ENLNG_FFI_K1 double
#define ENLNG_FFI_K2 float
#define ENLNG_FFI_A0(i) ia[i]
#define ENLNG_FFI_A1(i) da[i]
#define ENLNG_FFI_A2(i) fa[i]

#define ENLNG_FFI_3W_1(c0)                                                     \
  case (c0):                                                                   \
    ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_K##c0),                       \
                        (ENLNG_FFI_A##c0(0)));                                 \
    break;
#define ENLNG_FFI_3W_2(c1, c0)                                                 \
  case ((c1) * 3 + (c0)):                                                      \
    ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_K##c0, ENLNG_FFI_K##c1),      \
                        (ENLNG_FFI_A##c0(0), ENLNG_FFI_A##c1(1)));             \
    break;
#define ENLNG_FFI_3W_3(c2, c1, c0)                                             \
  case ((c2) * 9 + (c1) * 3 + (c0)):                                           \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn, (ENLNG_FFI_K##c0, ENLNG_FFI_K##c1, ENLNG_FFI_K##c2),     \
        (ENLNG_FFI_A##c0(0), ENLNG_FFI_A##c1(1), ENLNG_FFI_A##c2(2)));         \
    break;
#define ENLNG_FFI_3W_4(c3, c2, c1, c0)                                         \
  case ((c3) * 27 + (c2) * 9 + (c1) * 3 + (c0)):                               \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn,                                                          \
        (ENLNG_FFI_K##c0, ENLNG_FFI_K##c1, ENLNG_FFI_K##c2, ENLNG_FFI_K##c3),  \
        (ENLNG_FFI_A##c0(0), ENLNG_FFI_A##c1(1), ENLNG_FFI_A##c2(2),           \
         ENLNG_FFI_A##c3(3)));                                                 \
    break;

#define ENLNG_FFI_3X1(M) M(0) M(1) M(2)
#define ENLNG_FFI_3X2_0(M, c1) M(c1, 0) M(c1, 1) M(c1, 2)
#define ENLNG_FFI_3X2(M)                                                       \
  ENLNG_FFI_3X2_0(M, 0) ENLNG_FFI_3X2_0(M, 1) ENLNG_FFI_3X2_0(M, 2)
#define ENLNG_FFI_3X3_0(M, c2, c1) M(c2, c1, 0) M(c2, c1, 1) M(c2, c1, 2)
#define ENLNG_FFI_3X3_1(M, c2)                                                 \
  ENLNG_FFI_3X3_0(M, c2, 0) ENLNG_FFI_3X3_0(M, c2, 1) ENLNG_FFI_3X3_0(M, c2, 2)
#define ENLNG_FFI_3X3(M)                                                       \
  ENLNG_FFI_3X3_1(M, 0) ENLNG_FFI_3X3_1(M, 1) ENLNG_FFI_3X3_1(M, 2)
#define ENLNG_FFI_3X4_0(M, c3, c2, c1)                                         \
  M(c3, c2, c1, 0) M(c3, c2, c1, 1) M(c3, c2, c1, 2)
#define ENLNG_FFI_3X4_1(M, c3, c2)                                             \
  ENLNG_FFI_3X4_0(M, c3, c2, 0) ENLNG_FFI_3X4_0(M, c3, c2, 1)                  \
      ENLNG_FFI_3X4_0(M, c3, c2, 2)
#define ENLNG_FFI_3X4_2(M, c3)                                                 \
  ENLNG_FFI_3X4_1(M, c3, 0) ENLNG_FFI_3X4_1(M, c3, 1)                          \
      ENLNG_FFI_3X4_1(M, c3, 2)
#define ENLNG_FFI_3X4(M)                                                       \
  ENLNG_FFI_3X4_2(M, 0) ENLNG_FFI_3X4_2(M, 1) ENLNG_FFI_3X4_2(M, 2)

#ifdef _WIN32
/* Win64: args 0..3 exact 3-way {i64,f64,f32}, args 4..11 64-bit stack slots. */
#define ENLNG_FFI_W64_12(c3, c2, c1, c0)                                       \
  case ((c3) * 27 + (c2) * 9 + (c1) * 3 + (c0)):                               \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn,                                                          \
        (ENLNG_FFI_K##c0, ENLNG_FFI_K##c1, ENLNG_FFI_K##c2, ENLNG_FFI_K##c3,   \
         int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t,        \
         int64_t),                                                             \
        (ENLNG_FFI_A##c0(0), ENLNG_FFI_A##c1(1), ENLNG_FFI_A##c2(2),           \
         ENLNG_FFI_A##c3(3), ia[4], ia[5], ia[6], ia[7], ia[8], ia[9], ia[10], \
         ia[11]));                                                             \
    break;
#else
/* POSIX 2-way {int64_t, double} for argc 5..6 and FP bank packing */
#define ENLNG_FFI_T0 int64_t
#define ENLNG_FFI_T1 double
#define ENLNG_FFI_V0(i) ia[i]
#define ENLNG_FFI_V1(i) da[i]

#define ENLNG_FFI_S5(b4, b3, b2, b1, b0)                                       \
  case (((b4) << 4) | ((b3) << 3) | ((b2) << 2) | ((b1) << 1) | (b0)):         \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn,                                                          \
        (ENLNG_FFI_T##b0, ENLNG_FFI_T##b1, ENLNG_FFI_T##b2, ENLNG_FFI_T##b3,   \
         ENLNG_FFI_T##b4),                                                     \
        (ENLNG_FFI_V##b0(0), ENLNG_FFI_V##b1(1), ENLNG_FFI_V##b2(2),           \
         ENLNG_FFI_V##b3(3), ENLNG_FFI_V##b4(4)));                             \
    break;
#define ENLNG_FFI_S6(b5, b4, b3, b2, b1, b0)                                   \
  case (((b5) << 5) | ((b4) << 4) | ((b3) << 3) | ((b2) << 2) | ((b1) << 1) |  \
        (b0)):                                                                 \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn,                                                          \
        (ENLNG_FFI_T##b0, ENLNG_FFI_T##b1, ENLNG_FFI_T##b2, ENLNG_FFI_T##b3,   \
         ENLNG_FFI_T##b4, ENLNG_FFI_T##b5),                                    \
        (ENLNG_FFI_V##b0(0), ENLNG_FFI_V##b1(1), ENLNG_FFI_V##b2(2),           \
         ENLNG_FFI_V##b3(3), ENLNG_FFI_V##b4(4), ENLNG_FFI_V##b5(5)));         \
    break;

#define ENLNG_FFI_X5_0(M, b4, b3, b2, b1)                                      \
  M(b4, b3, b2, b1, 0) M(b4, b3, b2, b1, 1)
#define ENLNG_FFI_X5_1(M, b4, b3, b2)                                          \
  ENLNG_FFI_X5_0(M, b4, b3, b2, 0) ENLNG_FFI_X5_0(M, b4, b3, b2, 1)
#define ENLNG_FFI_X5_2(M, b4, b3)                                              \
  ENLNG_FFI_X5_1(M, b4, b3, 0) ENLNG_FFI_X5_1(M, b4, b3, 1)
#define ENLNG_FFI_X5_3(M, b4)                                                  \
  ENLNG_FFI_X5_2(M, b4, 0) ENLNG_FFI_X5_2(M, b4, 1)
#define ENLNG_FFI_X5(M) ENLNG_FFI_X5_3(M, 0) ENLNG_FFI_X5_3(M, 1)
#define ENLNG_FFI_X6_0(M, b5, b4, b3, b2, b1)                                  \
  M(b5, b4, b3, b2, b1, 0) M(b5, b4, b3, b2, b1, 1)
#define ENLNG_FFI_X6_1(M, b5, b4, b3, b2)                                      \
  ENLNG_FFI_X6_0(M, b5, b4, b3, b2, 0) ENLNG_FFI_X6_0(M, b5, b4, b3, b2, 1)
#define ENLNG_FFI_X6_2(M, b5, b4, b3)                                          \
  ENLNG_FFI_X6_1(M, b5, b4, b3, 0) ENLNG_FFI_X6_1(M, b5, b4, b3, 1)
#define ENLNG_FFI_X6_3(M, b5, b4)                                              \
  ENLNG_FFI_X6_2(M, b5, b4, 0) ENLNG_FFI_X6_2(M, b5, b4, 1)
#define ENLNG_FFI_X6_4(M, b5)                                                  \
  ENLNG_FFI_X6_3(M, b5, 0) ENLNG_FFI_X6_3(M, b5, 1)
#define ENLNG_FFI_X6(M) ENLNG_FFI_X6_4(M, 0) ENLNG_FFI_X6_4(M, 1)

/* Register-bank mixed {double, float} packing with 6/7/8 int64_t slots */
#define ENLNG_FFI_FT0 double
#define ENLNG_FFI_FT1 float
#define ENLNG_FFI_FV0(i) dbank[i]
#define ENLNG_FFI_FV1(i) fbank[i]
#define ENLNG_FFI_6I_TYPES                                                     \
  int64_t, int64_t, int64_t, int64_t, int64_t, int64_t
#define ENLNG_FFI_6I_VALS                                                      \
  ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5]
#define ENLNG_FFI_7I_TYPES ENLNG_FFI_6I_TYPES, int64_t
#define ENLNG_FFI_7I_VALS ENLNG_FFI_6I_VALS, ibank[6]
#define ENLNG_FFI_8I_TYPES ENLNG_FFI_7I_TYPES, int64_t
#define ENLNG_FFI_8I_VALS ENLNG_FFI_7I_VALS, ibank[7]

#define ENLNG_FFI_FB2N(IPFX, b1, b0)                                           \
  case (((b1) << 1) | (b0)):                                                   \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn, (IPFX##_TYPES, ENLNG_FFI_FT##b0, ENLNG_FFI_FT##b1),      \
        (IPFX##_VALS, ENLNG_FFI_FV##b0(0), ENLNG_FFI_FV##b1(1)));              \
    break;
#define ENLNG_FFI_FB3N(IPFX, b2, b1, b0)                                       \
  case (((b2) << 2) | ((b1) << 1) | (b0)):                                     \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn,                                                          \
        (IPFX##_TYPES, ENLNG_FFI_FT##b0, ENLNG_FFI_FT##b1, ENLNG_FFI_FT##b2),  \
        (IPFX##_VALS, ENLNG_FFI_FV##b0(0), ENLNG_FFI_FV##b1(1),                \
         ENLNG_FFI_FV##b2(2)));                                                \
    break;
#define ENLNG_FFI_FB4N(IPFX, b3, b2, b1, b0)                                   \
  case (((b3) << 3) | ((b2) << 2) | ((b1) << 1) | (b0)):                       \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn,                                                          \
        (IPFX##_TYPES, ENLNG_FFI_FT##b0, ENLNG_FFI_FT##b1, ENLNG_FFI_FT##b2,   \
         ENLNG_FFI_FT##b3),                                                    \
        (IPFX##_VALS, ENLNG_FFI_FV##b0(0), ENLNG_FFI_FV##b1(1),                \
         ENLNG_FFI_FV##b2(2), ENLNG_FFI_FV##b3(3)));                           \
    break;
#define ENLNG_FFI_FB5N(IPFX, b4, b3, b2, b1, b0)                               \
  case (((b4) << 4) | ((b3) << 3) | ((b2) << 2) | ((b1) << 1) | (b0)):         \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn,                                                          \
        (IPFX##_TYPES, ENLNG_FFI_FT##b0, ENLNG_FFI_FT##b1, ENLNG_FFI_FT##b2,   \
         ENLNG_FFI_FT##b3, ENLNG_FFI_FT##b4),                                  \
        (IPFX##_VALS, ENLNG_FFI_FV##b0(0), ENLNG_FFI_FV##b1(1),                \
         ENLNG_FFI_FV##b2(2), ENLNG_FFI_FV##b3(3), ENLNG_FFI_FV##b4(4)));      \
    break;
#define ENLNG_FFI_FB6N(IPFX, b5, b4, b3, b2, b1, b0)                           \
  case (((b5) << 5) | ((b4) << 4) | ((b3) << 3) | ((b2) << 2) | ((b1) << 1) |  \
        (b0)):                                                                 \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn,                                                          \
        (IPFX##_TYPES, ENLNG_FFI_FT##b0, ENLNG_FFI_FT##b1, ENLNG_FFI_FT##b2,   \
         ENLNG_FFI_FT##b3, ENLNG_FFI_FT##b4, ENLNG_FFI_FT##b5),                \
        (IPFX##_VALS, ENLNG_FFI_FV##b0(0), ENLNG_FFI_FV##b1(1),                \
         ENLNG_FFI_FV##b2(2), ENLNG_FFI_FV##b3(3), ENLNG_FFI_FV##b4(4),        \
         ENLNG_FFI_FV##b5(5)));                                                \
    break;

#define ENLNG_FFI_FB2_6(b1, b0) ENLNG_FFI_FB2N(ENLNG_FFI_6I, b1, b0)
#define ENLNG_FFI_FB3_6(b2, b1, b0) ENLNG_FFI_FB3N(ENLNG_FFI_6I, b2, b1, b0)
#define ENLNG_FFI_FB4_6(b3, b2, b1, b0)                                        \
  ENLNG_FFI_FB4N(ENLNG_FFI_6I, b3, b2, b1, b0)
#define ENLNG_FFI_FB5_6(b4, b3, b2, b1, b0)                                    \
  ENLNG_FFI_FB5N(ENLNG_FFI_6I, b4, b3, b2, b1, b0)
#define ENLNG_FFI_FB6_6(b5, b4, b3, b2, b1, b0)                                \
  ENLNG_FFI_FB6N(ENLNG_FFI_6I, b5, b4, b3, b2, b1, b0)

#define ENLNG_FFI_FB2_7(b1, b0) ENLNG_FFI_FB2N(ENLNG_FFI_7I, b1, b0)
#define ENLNG_FFI_FB3_7(b2, b1, b0) ENLNG_FFI_FB3N(ENLNG_FFI_7I, b2, b1, b0)
#define ENLNG_FFI_FB4_7(b3, b2, b1, b0)                                        \
  ENLNG_FFI_FB4N(ENLNG_FFI_7I, b3, b2, b1, b0)
#define ENLNG_FFI_FB5_7(b4, b3, b2, b1, b0)                                    \
  ENLNG_FFI_FB5N(ENLNG_FFI_7I, b4, b3, b2, b1, b0)
#define ENLNG_FFI_FB6_7(b5, b4, b3, b2, b1, b0)                                \
  ENLNG_FFI_FB6N(ENLNG_FFI_7I, b5, b4, b3, b2, b1, b0)

#define ENLNG_FFI_FB2_8(b1, b0) ENLNG_FFI_FB2N(ENLNG_FFI_8I, b1, b0)
#define ENLNG_FFI_FB3_8(b2, b1, b0) ENLNG_FFI_FB3N(ENLNG_FFI_8I, b2, b1, b0)
#define ENLNG_FFI_FB4_8(b3, b2, b1, b0)                                        \
  ENLNG_FFI_FB4N(ENLNG_FFI_8I, b3, b2, b1, b0)
#define ENLNG_FFI_FB5_8(b4, b3, b2, b1, b0)                                    \
  ENLNG_FFI_FB5N(ENLNG_FFI_8I, b4, b3, b2, b1, b0)
#define ENLNG_FFI_FB6_8(b5, b4, b3, b2, b1, b0)                                \
  ENLNG_FFI_FB6N(ENLNG_FFI_8I, b5, b4, b3, b2, b1, b0)

#define ENLNG_FFI_FB_SWITCH(IPFX_SUF)                                          \
  switch (nf) {                                                                \
  case 2:                                                                      \
    switch (fpmask) { ENLNG_FFI_X2(ENLNG_FFI_FB2_##IPFX_SUF) }                 \
    break;                                                                     \
  case 3:                                                                      \
    switch (fpmask) { ENLNG_FFI_X3(ENLNG_FFI_FB3_##IPFX_SUF) }                 \
    break;                                                                     \
  case 4:                                                                      \
    switch (fpmask) { ENLNG_FFI_X4(ENLNG_FFI_FB4_##IPFX_SUF) }                 \
    break;                                                                     \
  case 5:                                                                      \
    switch (fpmask) { ENLNG_FFI_X5(ENLNG_FFI_FB5_##IPFX_SUF) }                 \
    break;                                                                     \
  case 6:                                                                      \
    switch (fpmask) { ENLNG_FFI_X6(ENLNG_FFI_FB6_##IPFX_SUF) }                 \
    break;                                                                     \
  }
#define ENLNG_FFI_X2_0(M, b1) M(b1, 0) M(b1, 1)
#define ENLNG_FFI_X2(M) ENLNG_FFI_X2_0(M, 0) ENLNG_FFI_X2_0(M, 1)
#define ENLNG_FFI_X3_0(M, b2, b1) M(b2, b1, 0) M(b2, b1, 1)
#define ENLNG_FFI_X3_1(M, b2) ENLNG_FFI_X3_0(M, b2, 0) ENLNG_FFI_X3_0(M, b2, 1)
#define ENLNG_FFI_X3(M) ENLNG_FFI_X3_1(M, 0) ENLNG_FFI_X3_1(M, 1)
#define ENLNG_FFI_X4_0(M, b3, b2, b1) M(b3, b2, b1, 0) M(b3, b2, b1, 1)
#define ENLNG_FFI_X4_1(M, b3, b2)                                              \
  ENLNG_FFI_X4_0(M, b3, b2, 0) ENLNG_FFI_X4_0(M, b3, b2, 1)
#define ENLNG_FFI_X4_2(M, b3) ENLNG_FFI_X4_1(M, b3, 0) ENLNG_FFI_X4_1(M, b3, 1)
#define ENLNG_FFI_X4(M) ENLNG_FFI_X4_2(M, 0) ENLNG_FFI_X4_2(M, 1)
#endif
#endif

static inline EnlngVal enlng_ffi_call(const char *lib, const char *sym, int argc,
                                      const uint8_t *arg_types,
                                      uint8_t ret_type, EnlngVal *args) {
  char msg[320];
  if (argc < 0 || argc > 12) {
    snprintf(msg, sizeof(msg),
             "C library function '%.120s' cannot take %d inputs (maximum is 12).",
             sym ? sym : "", argc);
    enlng_throw(msg);
    return enlng_make_null();
  }
  if (argc > 0 && (!arg_types || !args)) {
    enlng_throw("C library call is missing inputs.");
    return enlng_make_null();
  }
  void *fn = enlng_ffi_sym(lib, sym);
  if (!fn)
    return enlng_make_null();
  if (ret_type > ENLNG_FFI_BOOL) {
    enlng_throw("Unknown C library return kind.");
    return enlng_make_null();
  }

#if defined(__i386__) || defined(_M_IX86)
  /* 32-bit x86 cdecl: stack slots are 4-byte uint32_t words; I64/U64/F64 take 2 words. */
  uint32_t w[24];
  int nw = 0;
  for (int i = 0; i < argc; i++) {
    EnlngVal v = args[i];
    switch (arg_types[i]) {
    case ENLNG_FFI_I64: {
      if (v.type != ENLNG_VAL_INT) {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a whole number, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      int64_t iv = v.as.i;
      memcpy(&w[nw], &iv, 8);
      nw += 2;
      break;
    }
    case ENLNG_FFI_U64: {
      uint64_t uv = 0;
      if (!enlng_val_to_u64(v, &uv)) {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs an unsigned whole number, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      memcpy(&w[nw], &uv, 8);
      nw += 2;
      break;
    }
    case ENLNG_FFI_I32: {
      if (v.type != ENLNG_VAL_INT) {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a small number, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      int32_t iv32 = (int32_t)v.as.i;
      w[nw++] = (uint32_t)iv32;
      break;
    }
    case ENLNG_FFI_BOOL: {
      if (v.type != ENLNG_VAL_BOOL) {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a boolean, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      w[nw++] = v.as.b ? 1u : 0u;
      break;
    }
    case ENLNG_FFI_F64: {
      double dv = 0.0;
      if (v.type == ENLNG_VAL_FLOAT)
        dv = v.as.f;
      else if (v.type == ENLNG_VAL_INT)
        dv = (double)v.as.i;
      else {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a number, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      memcpy(&w[nw], &dv, 8);
      nw += 2;
      break;
    }
    case ENLNG_FFI_F32: {
      float fv = 0.0f;
      if (v.type == ENLNG_VAL_FLOAT)
        fv = (float)v.as.f;
      else if (v.type == ENLNG_VAL_INT)
        fv = (float)v.as.i;
      else {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a small float, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      uint32_t fw = 0;
      memcpy(&fw, &fv, 4);
      w[nw++] = fw;
      break;
    }
    case ENLNG_FFI_CSTR: {
      if (v.type == ENLNG_VAL_STRING)
        w[nw++] = (uint32_t)(uintptr_t)v.as.s;
      else if (v.type == ENLNG_VAL_NULL)
        w[nw++] = 0u;
      else {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs text, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      break;
    }
    case ENLNG_FFI_PTR: {
      if (v.type == ENLNG_VAL_NULL)
        w[nw++] = 0u;
      else if (v.type == ENLNG_VAL_INT)
        w[nw++] = (uint32_t)(uintptr_t)v.as.i;
      else if (v.type == ENLNG_VAL_BYTES && v.as.bytes) {
        if (v.as.bytes->frozen) {
          enlng_throw("Cannot pass a frozen bytes buffer as a writable C pointer.");
          return enlng_make_null();
        }
        w[nw++] = (uint32_t)(uintptr_t)v.as.bytes->data;
      } else {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a pointer, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      break;
    }
    default:
      enlng_throw("Unknown C library input kind.");
      return enlng_make_null();
    }
  }
  switch (nw) {
  case 0:  ENLNG_FFI_CALL_CASE(ret_type, fn, (void), ());
  case 1:  ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t), (w[0]));
  case 2:  ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t), (w[0], w[1]));
  case 3:  ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2]));
  case 4:  ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3]));
  case 5:  ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4]));
  case 6:  ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5]));
  case 7:  ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6]));
  case 8:  ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7]));
  case 9:  ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8]));
  case 10: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9]));
  case 11: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10]));
  case 12: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11]));
  case 13: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12]));
  case 14: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13]));
  case 15: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14]));
  case 16: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15]));
  case 17: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15], w[16]));
  case 18: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15], w[16], w[17]));
  case 19: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15], w[16], w[17], w[18]));
  case 20: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15], w[16], w[17], w[18], w[19]));
  case 21: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15], w[16], w[17], w[18], w[19], w[20]));
  case 22: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15], w[16], w[17], w[18], w[19], w[20], w[21]));
  case 23: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15], w[16], w[17], w[18], w[19], w[20], w[21], w[22]));
  case 24: ENLNG_FFI_CALL_CASE(ret_type, fn, (uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t), (w[0], w[1], w[2], w[3], w[4], w[5], w[6], w[7], w[8], w[9], w[10], w[11], w[12], w[13], w[14], w[15], w[16], w[17], w[18], w[19], w[20], w[21], w[22], w[23]));
  }
#else
  int64_t ia[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  double da[12] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
  float fa[12] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                  0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
  uint8_t akind[12] = {0};
  int64_t ibank[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0};
  double dbank[12] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0,
                      0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
  float fbank[12] = {0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                     0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0};
  uint8_t fkind[12] = {0};
  int ni = 0, nf64 = 0, nf32 = 0, nf = 0;

  for (int i = 0; i < argc; i++) {
    EnlngVal v = args[i];
    switch (arg_types[i]) {
    case ENLNG_FFI_I64:
      if (v.type != ENLNG_VAL_INT) {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a whole number, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      ia[i] = v.as.i;
      ibank[ni++] = ia[i];
      akind[i] = 0;
      break;
    case ENLNG_FFI_U64: {
      uint64_t uv = 0;
      if (!enlng_val_to_u64(v, &uv)) {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs an unsigned whole number, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      ia[i] = (int64_t)uv;
      ibank[ni++] = ia[i];
      akind[i] = 0;
      break;
    }
    case ENLNG_FFI_I32:
      if (v.type != ENLNG_VAL_INT) {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a small number, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      ia[i] = (int64_t)(int32_t)v.as.i;
      ibank[ni++] = ia[i];
      akind[i] = 0;
      break;
    case ENLNG_FFI_BOOL:
      if (v.type != ENLNG_VAL_BOOL) {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a boolean, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      ia[i] = v.as.b ? 1 : 0;
      ibank[ni++] = ia[i];
      akind[i] = 0;
      break;
    case ENLNG_FFI_F64:
      if (v.type == ENLNG_VAL_FLOAT)
        da[i] = v.as.f;
      else if (v.type == ENLNG_VAL_INT)
        da[i] = (double)v.as.i;
      else {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a number, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      memcpy(&ia[i], &da[i], 8);
      dbank[nf] = da[i];
      fkind[nf] = 0;
      nf++;
      nf64++;
      akind[i] = 1;
      break;
    case ENLNG_FFI_F32:
      if (v.type == ENLNG_VAL_FLOAT)
        fa[i] = (float)v.as.f;
      else if (v.type == ENLNG_VAL_INT)
        fa[i] = (float)v.as.i;
      else {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a small float, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      memcpy(&ia[i], &fa[i], 4);
      fbank[nf] = fa[i];
      fkind[nf] = 1;
      nf++;
      nf32++;
      akind[i] = 2;
      break;
    case ENLNG_FFI_CSTR:
      if (v.type == ENLNG_VAL_STRING)
        ia[i] = (int64_t)(intptr_t)v.as.s;
      else if (v.type == ENLNG_VAL_NULL)
        ia[i] = 0;
      else {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs text, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      ibank[ni++] = ia[i];
      akind[i] = 0;
      break;
    case ENLNG_FFI_PTR:
      if (v.type == ENLNG_VAL_NULL)
        ia[i] = 0;
      else if (v.type == ENLNG_VAL_INT)
        ia[i] = (int64_t)(intptr_t)v.as.i;
      else if (v.type == ENLNG_VAL_BYTES && v.as.bytes) {
        if (v.as.bytes->frozen) {
          enlng_throw("Cannot pass a frozen bytes buffer as a writable C pointer.");
          return enlng_make_null();
        }
        ia[i] = (int64_t)(intptr_t)v.as.bytes->data;
      } else {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a pointer, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      ibank[ni++] = ia[i];
      akind[i] = 0;
      break;
    default:
      enlng_throw("Unknown C library input kind.");
      return enlng_make_null();
    }
  }

  (void)ibank;
  (void)dbank;
  (void)fbank;
  (void)fkind;
  (void)nf64;
  (void)nf32;

#ifdef _WIN32
  int tag3 = 0;
  int lim4 = argc < 4 ? argc : 4;
  for (int i = lim4 - 1; i >= 0; i--)
    tag3 = tag3 * 3 + (int)akind[i];

  switch (argc) {
  case 0:
    ENLNG_FFI_CALL_CASE(ret_type, fn, (void), ());
    break;
  case 1:
    switch (tag3) { ENLNG_FFI_3X1(ENLNG_FFI_3W_1) }
    break;
  case 2:
    switch (tag3) { ENLNG_FFI_3X2(ENLNG_FFI_3W_2) }
    break;
  case 3:
    switch (tag3) { ENLNG_FFI_3X3(ENLNG_FFI_3W_3) }
    break;
  case 4:
    switch (tag3) { ENLNG_FFI_3X4(ENLNG_FFI_3W_4) }
    break;
  default:
    switch (tag3) { ENLNG_FFI_3X4(ENLNG_FFI_W64_12) }
    break;
  }
#else
  if (argc == 0) {
    ENLNG_FFI_CALL_CASE(ret_type, fn, (void), ());
  } else if (nf == 0) {
    switch (argc) {
    case 1:  ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t), (ia[0]));
    case 2:  ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t), (ia[0], ia[1]));
    case 3:  ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t), (ia[0], ia[1], ia[2]));
    case 4:  ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t), (ia[0], ia[1], ia[2], ia[3]));
    case 5:  ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t), (ia[0], ia[1], ia[2], ia[3], ia[4]));
    case 6:  ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t), (ia[0], ia[1], ia[2], ia[3], ia[4], ia[5]));
    case 7:  ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t), (ia[0], ia[1], ia[2], ia[3], ia[4], ia[5], ia[6]));
    case 8:  ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t), (ia[0], ia[1], ia[2], ia[3], ia[4], ia[5], ia[6], ia[7]));
    case 9:  ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t), (ia[0], ia[1], ia[2], ia[3], ia[4], ia[5], ia[6], ia[7], ia[8]));
    case 10: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t), (ia[0], ia[1], ia[2], ia[3], ia[4], ia[5], ia[6], ia[7], ia[8], ia[9]));
    case 11: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t), (ia[0], ia[1], ia[2], ia[3], ia[4], ia[5], ia[6], ia[7], ia[8], ia[9], ia[10]));
    case 12: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, int64_t), (ia[0], ia[1], ia[2], ia[3], ia[4], ia[5], ia[6], ia[7], ia[8], ia[9], ia[10], ia[11]));
    }
  } else if (ni == 0 && nf32 == 0) {
    switch (argc) {
    case 1:  ENLNG_FFI_CALL_CASE(ret_type, fn, (double), (da[0]));
    case 2:  ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double), (da[0], da[1]));
    case 3:  ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double, double), (da[0], da[1], da[2]));
    case 4:  ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double, double, double), (da[0], da[1], da[2], da[3]));
    case 5:  ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double, double, double, double), (da[0], da[1], da[2], da[3], da[4]));
    case 6:  ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double, double, double, double, double), (da[0], da[1], da[2], da[3], da[4], da[5]));
    case 7:  ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double, double, double, double, double, double), (da[0], da[1], da[2], da[3], da[4], da[5], da[6]));
    case 8:  ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double, double, double, double, double, double, double), (da[0], da[1], da[2], da[3], da[4], da[5], da[6], da[7]));
    case 9:  ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double, double, double, double, double, double, double, double), (da[0], da[1], da[2], da[3], da[4], da[5], da[6], da[7], da[8]));
    case 10: ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double, double, double, double, double, double, double, double, double), (da[0], da[1], da[2], da[3], da[4], da[5], da[6], da[7], da[8], da[9]));
    case 11: ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double, double, double, double, double, double, double, double, double, double), (da[0], da[1], da[2], da[3], da[4], da[5], da[6], da[7], da[8], da[9], da[10]));
    case 12: ENLNG_FFI_CALL_CASE(ret_type, fn, (double, double, double, double, double, double, double, double, double, double, double, double), (da[0], da[1], da[2], da[3], da[4], da[5], da[6], da[7], da[8], da[9], da[10], da[11]));
    }
  } else if (ni == 0 && nf64 == 0) {
    switch (argc) {
    case 1:  ENLNG_FFI_CALL_CASE(ret_type, fn, (float), (fa[0]));
    case 2:  ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float), (fa[0], fa[1]));
    case 3:  ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float, float), (fa[0], fa[1], fa[2]));
    case 4:  ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float, float, float), (fa[0], fa[1], fa[2], fa[3]));
    case 5:  ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float, float, float, float), (fa[0], fa[1], fa[2], fa[3], fa[4]));
    case 6:  ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float, float, float, float, float), (fa[0], fa[1], fa[2], fa[3], fa[4], fa[5]));
    case 7:  ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float, float, float, float, float, float), (fa[0], fa[1], fa[2], fa[3], fa[4], fa[5], fa[6]));
    case 8:  ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float, float, float, float, float, float, float), (fa[0], fa[1], fa[2], fa[3], fa[4], fa[5], fa[6], fa[7]));
    case 9:  ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float, float, float, float, float, float, float, float), (fa[0], fa[1], fa[2], fa[3], fa[4], fa[5], fa[6], fa[7], fa[8]));
    case 10: ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float, float, float, float, float, float, float, float, float), (fa[0], fa[1], fa[2], fa[3], fa[4], fa[5], fa[6], fa[7], fa[8], fa[9]));
    case 11: ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float, float, float, float, float, float, float, float, float, float), (fa[0], fa[1], fa[2], fa[3], fa[4], fa[5], fa[6], fa[7], fa[8], fa[9], fa[10]));
    case 12: ENLNG_FFI_CALL_CASE(ret_type, fn, (float, float, float, float, float, float, float, float, float, float, float, float), (fa[0], fa[1], fa[2], fa[3], fa[4], fa[5], fa[6], fa[7], fa[8], fa[9], fa[10], fa[11]));
    }
  } else if (argc <= 4) {
    int tag3 = 0;
    for (int i = argc - 1; i >= 0; i--)
      tag3 = tag3 * 3 + (int)akind[i];
    switch (argc) {
    case 1:
      switch (tag3) { ENLNG_FFI_3X1(ENLNG_FFI_3W_1) }
      break;
    case 2:
      switch (tag3) { ENLNG_FFI_3X2(ENLNG_FFI_3W_2) }
      break;
    case 3:
      switch (tag3) { ENLNG_FFI_3X3(ENLNG_FFI_3W_3) }
      break;
    case 4:
      switch (tag3) { ENLNG_FFI_3X4(ENLNG_FFI_3W_4) }
      break;
    }
  } else if (argc <= 6 && nf32 == 0) {
    unsigned fmask = 0;
    for (int i = 0; i < argc; i++)
      if (akind[i] == 1)
        fmask |= (1u << i);
    switch (argc) {
    case 5:
      switch (fmask) { ENLNG_FFI_X5(ENLNG_FFI_S5) }
      break;
    case 6:
      switch (fmask) { ENLNG_FFI_X6(ENLNG_FFI_S6) }
      break;
    }
  } else if (ni <= 8 && nf <= 6) {
    if (nf32 == 0) {
      switch ((ni << 4) | nf) {
      case 0x11: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, double), (ibank[0], dbank[0]));
      case 0x12: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, double, double), (ibank[0], dbank[0], dbank[1]));
      case 0x13: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, double, double, double), (ibank[0], dbank[0], dbank[1], dbank[2]));
      case 0x14: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, double, double, double, double), (ibank[0], dbank[0], dbank[1], dbank[2], dbank[3]));
      case 0x15: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, double, double, double, double, double), (ibank[0], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4]));
      case 0x16: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, double, double, double, double, double, double), (ibank[0], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4], dbank[5]));
      case 0x21: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, double), (ibank[0], ibank[1], dbank[0]));
      case 0x22: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, double, double), (ibank[0], ibank[1], dbank[0], dbank[1]));
      case 0x23: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, double, double, double), (ibank[0], ibank[1], dbank[0], dbank[1], dbank[2]));
      case 0x24: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, double, double, double, double), (ibank[0], ibank[1], dbank[0], dbank[1], dbank[2], dbank[3]));
      case 0x25: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, double, double, double, double, double), (ibank[0], ibank[1], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4]));
      case 0x26: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, double, double, double, double, double, double), (ibank[0], ibank[1], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4], dbank[5]));
      case 0x31: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, double), (ibank[0], ibank[1], ibank[2], dbank[0]));
      case 0x32: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, double, double), (ibank[0], ibank[1], ibank[2], dbank[0], dbank[1]));
      case 0x33: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, double, double, double), (ibank[0], ibank[1], ibank[2], dbank[0], dbank[1], dbank[2]));
      case 0x34: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, double, double, double, double), (ibank[0], ibank[1], ibank[2], dbank[0], dbank[1], dbank[2], dbank[3]));
      case 0x35: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, double, double, double, double, double), (ibank[0], ibank[1], ibank[2], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4]));
      case 0x36: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, double, double, double, double, double, double), (ibank[0], ibank[1], ibank[2], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4], dbank[5]));
      case 0x41: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, double), (ibank[0], ibank[1], ibank[2], ibank[3], dbank[0]));
      case 0x42: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], dbank[0], dbank[1]));
      case 0x43: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], dbank[0], dbank[1], dbank[2]));
      case 0x44: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, double, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], dbank[0], dbank[1], dbank[2], dbank[3]));
      case 0x45: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, double, double, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4]));
      case 0x46: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, double, double, double, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4], dbank[5]));
      case 0x51: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], dbank[0]));
      case 0x52: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], dbank[0], dbank[1]));
      case 0x53: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], dbank[0], dbank[1], dbank[2]));
      case 0x54: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], dbank[0], dbank[1], dbank[2], dbank[3]));
      case 0x55: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4]));
      case 0x56: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4], dbank[5]));
      case 0x61: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], dbank[0]));
      case 0x62: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], dbank[0], dbank[1]));
      case 0x63: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], dbank[0], dbank[1], dbank[2]));
      case 0x64: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], dbank[0], dbank[1], dbank[2], dbank[3]));
      case 0x65: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4]));
      case 0x66: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, double, double, double, double, double, double), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], dbank[0], dbank[1], dbank[2], dbank[3], dbank[4], dbank[5]));
      case 0x71: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_7I_TYPES, double), (ENLNG_FFI_7I_VALS, dbank[0]));
      case 0x72: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_7I_TYPES, double, double), (ENLNG_FFI_7I_VALS, dbank[0], dbank[1]));
      case 0x73: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_7I_TYPES, double, double, double), (ENLNG_FFI_7I_VALS, dbank[0], dbank[1], dbank[2]));
      case 0x74: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_7I_TYPES, double, double, double, double), (ENLNG_FFI_7I_VALS, dbank[0], dbank[1], dbank[2], dbank[3]));
      case 0x75: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_7I_TYPES, double, double, double, double, double), (ENLNG_FFI_7I_VALS, dbank[0], dbank[1], dbank[2], dbank[3], dbank[4]));
      case 0x81: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_8I_TYPES, double), (ENLNG_FFI_8I_VALS, dbank[0]));
      case 0x82: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_8I_TYPES, double, double), (ENLNG_FFI_8I_VALS, dbank[0], dbank[1]));
      case 0x83: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_8I_TYPES, double, double, double), (ENLNG_FFI_8I_VALS, dbank[0], dbank[1], dbank[2]));
      case 0x84: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_8I_TYPES, double, double, double, double), (ENLNG_FFI_8I_VALS, dbank[0], dbank[1], dbank[2], dbank[3]));
      }
    } else if (nf64 == 0) {
      switch ((ni << 4) | nf) {
      case 0x11: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, float), (ibank[0], fbank[0]));
      case 0x12: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, float, float), (ibank[0], fbank[0], fbank[1]));
      case 0x13: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, float, float, float), (ibank[0], fbank[0], fbank[1], fbank[2]));
      case 0x14: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, float, float, float, float), (ibank[0], fbank[0], fbank[1], fbank[2], fbank[3]));
      case 0x15: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, float, float, float, float, float), (ibank[0], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4]));
      case 0x16: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, float, float, float, float, float, float), (ibank[0], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4], fbank[5]));
      case 0x21: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, float), (ibank[0], ibank[1], fbank[0]));
      case 0x22: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, float, float), (ibank[0], ibank[1], fbank[0], fbank[1]));
      case 0x23: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, float, float, float), (ibank[0], ibank[1], fbank[0], fbank[1], fbank[2]));
      case 0x24: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, float, float, float, float), (ibank[0], ibank[1], fbank[0], fbank[1], fbank[2], fbank[3]));
      case 0x25: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, float, float, float, float, float), (ibank[0], ibank[1], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4]));
      case 0x26: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, float, float, float, float, float, float), (ibank[0], ibank[1], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4], fbank[5]));
      case 0x31: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, float), (ibank[0], ibank[1], ibank[2], fbank[0]));
      case 0x32: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, float, float), (ibank[0], ibank[1], ibank[2], fbank[0], fbank[1]));
      case 0x33: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, float, float, float), (ibank[0], ibank[1], ibank[2], fbank[0], fbank[1], fbank[2]));
      case 0x34: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, float, float, float, float), (ibank[0], ibank[1], ibank[2], fbank[0], fbank[1], fbank[2], fbank[3]));
      case 0x35: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, float, float, float, float, float), (ibank[0], ibank[1], ibank[2], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4]));
      case 0x36: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, float, float, float, float, float, float), (ibank[0], ibank[1], ibank[2], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4], fbank[5]));
      case 0x41: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, float), (ibank[0], ibank[1], ibank[2], ibank[3], fbank[0]));
      case 0x42: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], fbank[0], fbank[1]));
      case 0x43: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], fbank[0], fbank[1], fbank[2]));
      case 0x44: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, float, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], fbank[0], fbank[1], fbank[2], fbank[3]));
      case 0x45: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, float, float, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4]));
      case 0x46: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, float, float, float, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4], fbank[5]));
      case 0x51: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], fbank[0]));
      case 0x52: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], fbank[0], fbank[1]));
      case 0x53: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], fbank[0], fbank[1], fbank[2]));
      case 0x54: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, float, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], fbank[0], fbank[1], fbank[2], fbank[3]));
      case 0x55: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, float, float, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4]));
      case 0x56: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, float, float, float, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4], fbank[5]));
      case 0x61: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], fbank[0]));
      case 0x62: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], fbank[0], fbank[1]));
      case 0x63: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], fbank[0], fbank[1], fbank[2]));
      case 0x64: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, float, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], fbank[0], fbank[1], fbank[2], fbank[3]));
      case 0x65: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, float, float, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4]));
      case 0x66: ENLNG_FFI_CALL_CASE(ret_type, fn, (int64_t, int64_t, int64_t, int64_t, int64_t, int64_t, float, float, float, float, float, float), (ibank[0], ibank[1], ibank[2], ibank[3], ibank[4], ibank[5], fbank[0], fbank[1], fbank[2], fbank[3], fbank[4], fbank[5]));
      case 0x71: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_7I_TYPES, float), (ENLNG_FFI_7I_VALS, fbank[0]));
      case 0x72: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_7I_TYPES, float, float), (ENLNG_FFI_7I_VALS, fbank[0], fbank[1]));
      case 0x73: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_7I_TYPES, float, float, float), (ENLNG_FFI_7I_VALS, fbank[0], fbank[1], fbank[2]));
      case 0x74: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_7I_TYPES, float, float, float, float), (ENLNG_FFI_7I_VALS, fbank[0], fbank[1], fbank[2], fbank[3]));
      case 0x75: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_7I_TYPES, float, float, float, float, float), (ENLNG_FFI_7I_VALS, fbank[0], fbank[1], fbank[2], fbank[3], fbank[4]));
      case 0x81: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_8I_TYPES, float), (ENLNG_FFI_8I_VALS, fbank[0]));
      case 0x82: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_8I_TYPES, float, float), (ENLNG_FFI_8I_VALS, fbank[0], fbank[1]));
      case 0x83: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_8I_TYPES, float, float, float), (ENLNG_FFI_8I_VALS, fbank[0], fbank[1], fbank[2]));
      case 0x84: ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_8I_TYPES, float, float, float, float), (ENLNG_FFI_8I_VALS, fbank[0], fbank[1], fbank[2], fbank[3]));
      }
    } else {
      unsigned fpmask = 0;
      for (int i = 0; i < nf; i++)
        if (fkind[i])
          fpmask |= (1u << i);
      if (ni <= 6) {
        ENLNG_FFI_FB_SWITCH(6)
      } else if (ni == 7) {
        ENLNG_FFI_FB_SWITCH(7)
      } else {
        ENLNG_FFI_FB_SWITCH(8)
      }
    }
  } else {
    snprintf(msg, sizeof(msg),
             "C library function '%.120s' mixes too many integer (%d) and floating-point (%d) inputs on this platform.",
             sym ? sym : "", ni, nf);
    enlng_throw(msg);
    return enlng_make_null();
  }
#endif
#endif
  return enlng_make_null();
}

/* --- Raw Memory & Typed Pointer Builtins ------------------------------- */
typedef struct {
  uintptr_t addr;
  size_t size;
  uint8_t state; /* 0 = empty, 1 = live, 2 = freed */
} EnlngMemSlot;

static EnlngMemSlot *enlng_mem_tbl = NULL;
static size_t enlng_mem_cap = 0;
static size_t enlng_mem_used = 0;
static size_t enlng_mem_freed = 0;

static inline size_t enlng_mem_hash(uintptr_t addr) {
  uint64_t x = (uint64_t)addr;
  x ^= x >> 33;
  x *= 0xff51afd7ed558ccdULL;
  x ^= x >> 33;
  x *= 0xc4ceb9fe1a85ec53ULL;
  x ^= x >> 33;
  return (size_t)x;
}

static inline void enlng_mem_rehash(size_t new_cap) {
  EnlngMemSlot *nt = (EnlngMemSlot *)calloc(new_cap, sizeof(EnlngMemSlot));
  if (!nt)
    enlng_out_of_memory(new_cap * sizeof(EnlngMemSlot));
  bool drop_freed = enlng_mem_freed > 8192;
  size_t used = 0, freed = 0;
  for (size_t i = 0; i < enlng_mem_cap; i++) {
    EnlngMemSlot s = enlng_mem_tbl[i];
    if (s.state == 0 || (drop_freed && s.state == 2))
      continue;
    size_t idx = enlng_mem_hash(s.addr) & (new_cap - 1);
    while (nt[idx].state != 0)
      idx = (idx + 1) & (new_cap - 1);
    nt[idx] = s;
    used++;
    if (s.state == 2)
      freed++;
  }
  free(enlng_mem_tbl);
  enlng_mem_tbl = nt;
  enlng_mem_cap = new_cap;
  enlng_mem_used = used;
  enlng_mem_freed = freed;
}

static inline void enlng_mem_track_add(void *p, size_t sz) {
  if (enlng_mem_cap == 0)
    enlng_mem_rehash(64);
  else if ((enlng_mem_used + 1) * 2 >= enlng_mem_cap)
    enlng_mem_rehash(enlng_mem_cap * 2);
  uintptr_t addr = (uintptr_t)p;
  size_t idx = enlng_mem_hash(addr) & (enlng_mem_cap - 1);
  size_t first_freed = (size_t)-1;
  while (enlng_mem_tbl[idx].state != 0) {
    if (enlng_mem_tbl[idx].addr == addr) {
      if (enlng_mem_tbl[idx].state == 2 && enlng_mem_freed > 0)
        enlng_mem_freed--;
      enlng_mem_tbl[idx].size = sz;
      enlng_mem_tbl[idx].state = 1;
      return;
    }
    if (enlng_mem_tbl[idx].state == 2 && first_freed == (size_t)-1)
      first_freed = idx;
    idx = (idx + 1) & (enlng_mem_cap - 1);
  }
  if (first_freed != (size_t)-1) {
    idx = first_freed;
    if (enlng_mem_freed > 0)
      enlng_mem_freed--;
  } else {
    enlng_mem_used++;
  }
  enlng_mem_tbl[idx].addr = addr;
  enlng_mem_tbl[idx].size = sz;
  enlng_mem_tbl[idx].state = 1;
}

static inline EnlngMemSlot *enlng_mem_track_find(uintptr_t addr) {
  if (enlng_mem_cap == 0)
    return NULL;
  size_t idx = enlng_mem_hash(addr) & (enlng_mem_cap - 1);
  while (enlng_mem_tbl[idx].state != 0) {
    if (enlng_mem_tbl[idx].addr == addr)
      return &enlng_mem_tbl[idx];
    idx = (idx + 1) & (enlng_mem_cap - 1);
  }
  return NULL;
}

static inline EnlngVal enlng_builtin_bytes_ptr(EnlngVal b_val) {
  EnlngBytes *b = enlng_ffi_need_bytes("bytes_ptr", b_val);
  return enlng_make_int(b->data ? (int64_t)(intptr_t)b->data : 0);
}

static inline EnlngVal enlng_builtin_mem_alloc(EnlngVal n_val) {
  int64_t n = enlng_need_whole("mem_alloc", n_val);
  if (n < 0)
    enlng_throw("mem_alloc: size cannot be negative.");
  if ((uint64_t)n > (uint64_t)ENLNG_BYTES_MAX_CAP)
    enlng_throw("mem_alloc: size exceeds the 256 MB limit.");
  size_t alloc_sz = n > 0 ? (size_t)n : 1u;
  void *p = calloc(alloc_sz, 1);
  if (!p)
    enlng_out_of_memory(alloc_sz);
  enlng_mem_track_add(p, (size_t)n);
  return enlng_make_int((int64_t)(intptr_t)p);
}

static inline EnlngVal enlng_builtin_mem_free(EnlngVal ptr_val) {
  if (ptr_val.type == ENLNG_VAL_NULL)
    return enlng_make_null();
  if (ptr_val.type != ENLNG_VAL_INT)
    enlng_throw("mem_free: needs a pointer.");
  if (ptr_val.as.i == 0)
    return enlng_make_null();
  uintptr_t addr = (uintptr_t)ptr_val.as.i;
  EnlngMemSlot *slot = enlng_mem_track_find(addr);
  if (!slot)
    enlng_throw("mem_free: pointer was not allocated by mem_alloc.");
  if (slot->state == 2)
    enlng_throw("mem_free: pointer has already been freed (double free).");
  free((void *)addr);
  slot->state = 2;
  enlng_mem_freed++;
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_mem_read_bytes(EnlngVal ptr_val,
                                                    EnlngVal n_val) {
  int64_t n = enlng_need_whole("mem_read_bytes", n_val);
  if (n < 0)
    enlng_throw("mem_read_bytes: length cannot be negative.");
  if ((uint64_t)n > (uint64_t)ENLNG_BYTES_MAX_CAP)
    enlng_throw("mem_read_bytes: length exceeds the 256 MB limit.");
  size_t len = (size_t)n;
  const uint8_t *src = NULL;
  if (ptr_val.type == ENLNG_VAL_BYTES && ptr_val.as.bytes) {
    EnlngBytes *b = ptr_val.as.bytes;
    if (len > b->len)
      enlng_throw("mem_read_bytes: length exceeds bytes buffer size.");
    src = b->data;
  } else if (ptr_val.type == ENLNG_VAL_INT) {
    if (ptr_val.as.i == 0)
      enlng_throw("mem_read_bytes: cannot read from a null pointer.");
    src = (const uint8_t *)(uintptr_t)ptr_val.as.i;
  } else if (ptr_val.type == ENLNG_VAL_NULL) {
    enlng_throw("mem_read_bytes: cannot read from a null pointer.");
  } else {
    enlng_throw("mem_read_bytes: needs a pointer or bytes.");
  }
  EnlngBytes *out = enlng_bytes_create(len);
  if (len > 0 && src)
    memcpy(out->data, src, len);
  return enlng_make_bytes(out);
}

static inline EnlngVal enlng_builtin_mem_write_bytes(EnlngVal ptr_val,
                                                     EnlngVal buf_val) {
  EnlngBytes *src = enlng_ffi_need_bytes("mem_write_bytes", buf_val);
  uint8_t *dst = NULL;
  if (ptr_val.type == ENLNG_VAL_BYTES && ptr_val.as.bytes) {
    EnlngBytes *b = ptr_val.as.bytes;
    if (b->frozen)
      enlng_throw("Cannot write to a frozen bytes buffer.");
    if (src->len > b->len)
      enlng_throw("mem_write_bytes: source bytes exceed destination buffer size.");
    dst = b->data;
  } else if (ptr_val.type == ENLNG_VAL_INT) {
    if (ptr_val.as.i == 0)
      enlng_throw("mem_write_bytes: cannot write to a null pointer.");
    dst = (uint8_t *)(uintptr_t)ptr_val.as.i;
  } else if (ptr_val.type == ENLNG_VAL_NULL) {
    enlng_throw("mem_write_bytes: cannot write to a null pointer.");
  } else {
    enlng_throw("mem_write_bytes: needs a pointer or bytes.");
  }
  if (src->len > 0 && dst && src->data)
    memmove(dst, src->data, src->len);
  return enlng_make_null();
}

static inline const uint8_t *enlng_ptr_resolve_ro(const char *fn,
                                                  EnlngVal ptr_val,
                                                  int64_t off, size_t width) {
  if (ptr_val.type == ENLNG_VAL_BYTES && ptr_val.as.bytes) {
    EnlngBytes *b = ptr_val.as.bytes;
    if (off < 0 || (uint64_t)off > (uint64_t)b->len ||
        width > (size_t)(b->len - (size_t)off)) {
      char msg[160];
      snprintf(msg, sizeof(msg), "%s: offset out of bounds for bytes buffer.",
               fn);
      enlng_throw(msg);
    }
    return b->data + (size_t)off;
  }
  if (ptr_val.type == ENLNG_VAL_INT) {
    if (ptr_val.as.i == 0) {
      char msg[160];
      snprintf(msg, sizeof(msg), "%s: cannot dereference a null pointer.", fn);
      enlng_throw(msg);
    }
    uintptr_t addr = (uintptr_t)((intptr_t)ptr_val.as.i + (intptr_t)off);
    if (addr == 0) {
      char msg[160];
      snprintf(msg, sizeof(msg), "%s: cannot dereference a null pointer.", fn);
      enlng_throw(msg);
    }
    return (const uint8_t *)addr;
  }
  if (ptr_val.type == ENLNG_VAL_NULL) {
    char msg[160];
    snprintf(msg, sizeof(msg), "%s: cannot dereference a null pointer.", fn);
    enlng_throw(msg);
  }
  char msg[160];
  snprintf(msg, sizeof(msg), "%s: needs a pointer or bytes.", fn);
  enlng_throw(msg);
  return NULL;
}

static inline uint8_t *enlng_ptr_resolve_rw(const char *fn, EnlngVal ptr_val,
                                            int64_t off, size_t width) {
  if (ptr_val.type == ENLNG_VAL_BYTES && ptr_val.as.bytes) {
    EnlngBytes *b = ptr_val.as.bytes;
    if (b->frozen)
      enlng_throw("Cannot write to a frozen bytes buffer.");
    if (off < 0 || (uint64_t)off > (uint64_t)b->len ||
        width > (size_t)(b->len - (size_t)off)) {
      char msg[160];
      snprintf(msg, sizeof(msg), "%s: offset out of bounds for bytes buffer.",
               fn);
      enlng_throw(msg);
    }
    return b->data + (size_t)off;
  }
  if (ptr_val.type == ENLNG_VAL_INT) {
    if (ptr_val.as.i == 0) {
      char msg[160];
      snprintf(msg, sizeof(msg), "%s: cannot dereference a null pointer.", fn);
      enlng_throw(msg);
    }
    uintptr_t addr = (uintptr_t)((intptr_t)ptr_val.as.i + (intptr_t)off);
    if (addr == 0) {
      char msg[160];
      snprintf(msg, sizeof(msg), "%s: cannot dereference a null pointer.", fn);
      enlng_throw(msg);
    }
    return (uint8_t *)addr;
  }
  if (ptr_val.type == ENLNG_VAL_NULL) {
    char msg[160];
    snprintf(msg, sizeof(msg), "%s: cannot dereference a null pointer.", fn);
    enlng_throw(msg);
  }
  char msg[160];
  snprintf(msg, sizeof(msg), "%s: needs a pointer or bytes.", fn);
  enlng_throw(msg);
  return NULL;
}

static inline EnlngVal enlng_builtin_ptr_read_i8(EnlngVal p, EnlngVal off_v) {
  int64_t off = enlng_need_whole("ptr_read_i8", off_v);
  int8_t v = 0;
  memcpy(&v, enlng_ptr_resolve_ro("ptr_read_i8", p, off, sizeof(v)), sizeof(v));
  return enlng_make_int((int64_t)v);
}
static inline EnlngVal enlng_builtin_ptr_read_u8(EnlngVal p, EnlngVal off_v) {
  int64_t off = enlng_need_whole("ptr_read_u8", off_v);
  uint8_t v = 0;
  memcpy(&v, enlng_ptr_resolve_ro("ptr_read_u8", p, off, sizeof(v)), sizeof(v));
  return enlng_make_int((int64_t)v);
}
static inline EnlngVal enlng_builtin_ptr_read_i16(EnlngVal p, EnlngVal off_v) {
  int64_t off = enlng_need_whole("ptr_read_i16", off_v);
  int16_t v = 0;
  memcpy(&v, enlng_ptr_resolve_ro("ptr_read_i16", p, off, sizeof(v)), sizeof(v));
  return enlng_make_int((int64_t)v);
}
static inline EnlngVal enlng_builtin_ptr_read_i32(EnlngVal p, EnlngVal off_v) {
  int64_t off = enlng_need_whole("ptr_read_i32", off_v);
  int32_t v = 0;
  memcpy(&v, enlng_ptr_resolve_ro("ptr_read_i32", p, off, sizeof(v)), sizeof(v));
  return enlng_make_int((int64_t)v);
}
static inline EnlngVal enlng_builtin_ptr_read_i64(EnlngVal p, EnlngVal off_v) {
  int64_t off = enlng_need_whole("ptr_read_i64", off_v);
  int64_t v = 0;
  memcpy(&v, enlng_ptr_resolve_ro("ptr_read_i64", p, off, sizeof(v)), sizeof(v));
  return enlng_make_int(v);
}
static inline EnlngVal enlng_builtin_ptr_read_f32(EnlngVal p, EnlngVal off_v) {
  int64_t off = enlng_need_whole("ptr_read_f32", off_v);
  float v = 0.0f;
  memcpy(&v, enlng_ptr_resolve_ro("ptr_read_f32", p, off, sizeof(v)), sizeof(v));
  return enlng_make_float((double)v);
}
static inline EnlngVal enlng_builtin_ptr_read_f64(EnlngVal p, EnlngVal off_v) {
  int64_t off = enlng_need_whole("ptr_read_f64", off_v);
  double v = 0.0;
  memcpy(&v, enlng_ptr_resolve_ro("ptr_read_f64", p, off, sizeof(v)), sizeof(v));
  return enlng_make_float(v);
}
static inline EnlngVal enlng_builtin_ptr_read_ptr(EnlngVal p, EnlngVal off_v) {
  int64_t off = enlng_need_whole("ptr_read_ptr", off_v);
  void *v = NULL;
  memcpy(&v, enlng_ptr_resolve_ro("ptr_read_ptr", p, off, sizeof(v)), sizeof(v));
  return v ? enlng_make_int((int64_t)(intptr_t)v) : enlng_make_null();
}

static inline EnlngVal enlng_builtin_ptr_write_i8(EnlngVal p, EnlngVal off_v,
                                                  EnlngVal val) {
  int64_t off = enlng_need_whole("ptr_write_i8", off_v);
  int64_t w = enlng_need_whole("ptr_write_i8", val);
  if (w < -128 || w > 127)
    enlng_throw("ptr_write_i8: value must be from -128 to 127.");
  uint8_t *dst = enlng_ptr_resolve_rw("ptr_write_i8", p, off, 1);
  int8_t v = (int8_t)w;
  memcpy(dst, &v, sizeof(v));
  return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ptr_write_u8(EnlngVal p, EnlngVal off_v,
                                                  EnlngVal val) {
  int64_t off = enlng_need_whole("ptr_write_u8", off_v);
  int64_t w = enlng_need_whole("ptr_write_u8", val);
  if (w < 0 || w > 255)
    enlng_throw("ptr_write_u8: value must be from 0 to 255.");
  uint8_t *dst = enlng_ptr_resolve_rw("ptr_write_u8", p, off, 1);
  uint8_t v = (uint8_t)w;
  memcpy(dst, &v, sizeof(v));
  return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ptr_write_i16(EnlngVal p, EnlngVal off_v,
                                                   EnlngVal val) {
  int64_t off = enlng_need_whole("ptr_write_i16", off_v);
  int64_t w = enlng_need_whole("ptr_write_i16", val);
  if (w < -32768 || w > 32767)
    enlng_throw("ptr_write_i16: value must be from -32768 to 32767.");
  uint8_t *dst = enlng_ptr_resolve_rw("ptr_write_i16", p, off, 2);
  int16_t v = (int16_t)w;
  memcpy(dst, &v, sizeof(v));
  return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ptr_write_i32(EnlngVal p, EnlngVal off_v,
                                                   EnlngVal val) {
  int64_t off = enlng_need_whole("ptr_write_i32", off_v);
  int64_t w = enlng_need_whole("ptr_write_i32", val);
  if (w < -2147483648LL || w > 2147483647LL)
    enlng_throw("ptr_write_i32: value out of 32-bit signed range.");
  uint8_t *dst = enlng_ptr_resolve_rw("ptr_write_i32", p, off, 4);
  int32_t v = (int32_t)w;
  memcpy(dst, &v, sizeof(v));
  return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ptr_write_i64(EnlngVal p, EnlngVal off_v,
                                                   EnlngVal val) {
  int64_t off = enlng_need_whole("ptr_write_i64", off_v);
  int64_t v = enlng_need_whole("ptr_write_i64", val);
  uint8_t *dst = enlng_ptr_resolve_rw("ptr_write_i64", p, off, 8);
  memcpy(dst, &v, sizeof(v));
  return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ptr_write_f32(EnlngVal p, EnlngVal off_v,
                                                   EnlngVal val) {
  int64_t off = enlng_need_whole("ptr_write_f32", off_v);
  float v = 0.0f;
  if (val.type == ENLNG_VAL_FLOAT)
    v = (float)val.as.f;
  else if (val.type == ENLNG_VAL_INT)
    v = (float)val.as.i;
  else
    enlng_throw("ptr_write_f32: needs a number.");
  uint8_t *dst = enlng_ptr_resolve_rw("ptr_write_f32", p, off, sizeof(v));
  memcpy(dst, &v, sizeof(v));
  return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ptr_write_f64(EnlngVal p, EnlngVal off_v,
                                                   EnlngVal val) {
  int64_t off = enlng_need_whole("ptr_write_f64", off_v);
  double v = 0.0;
  if (val.type == ENLNG_VAL_FLOAT)
    v = val.as.f;
  else if (val.type == ENLNG_VAL_INT)
    v = (double)val.as.i;
  else
    enlng_throw("ptr_write_f64: needs a number.");
  uint8_t *dst = enlng_ptr_resolve_rw("ptr_write_f64", p, off, sizeof(v));
  memcpy(dst, &v, sizeof(v));
  return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ptr_write_ptr(EnlngVal p, EnlngVal off_v,
                                                   EnlngVal val) {
  int64_t off = enlng_need_whole("ptr_write_ptr", off_v);
  void *v = NULL;
  if (val.type == ENLNG_VAL_NULL)
    v = NULL;
  else if (val.type == ENLNG_VAL_INT)
    v = (void *)(intptr_t)val.as.i;
  else if (val.type == ENLNG_VAL_BYTES && val.as.bytes)
    v = (void *)val.as.bytes->data;
  else
    enlng_throw("ptr_write_ptr: needs a pointer or null.");
  uint8_t *dst = enlng_ptr_resolve_rw("ptr_write_ptr", p, off, sizeof(v));
  memcpy(dst, &v, sizeof(v));
  return enlng_make_null();
}

/* --- Binary Struct Pack / Unpack --------------------------------------- */
static inline bool enlng_is_little_endian(void) {
  const uint16_t u = 1;
  uint8_t b[2];
  memcpy(b, &u, 2);
  return b[0] == 1;
}

static inline size_t enlng_struct_code_size(char code) {
  switch (code) {
  case 'b':
  case 'B':
  case '?':
  case 'x': return 1;
  case 'h':
  case 'H': return 2;
  case 'i':
  case 'I':
  case 'f': return 4;
  case 'q':
  case 'Q':
  case 'd': return 8;
  default: return 0;
  }
}

static inline void enlng_struct_measure(const char *fn, const char *fmt,
                                        bool *out_little, size_t *out_bytes,
                                        size_t *out_vals) {
  bool little = enlng_is_little_endian();
  const char *p = fmt;
  if (*p == '<') {
    little = true;
    p++;
  } else if (*p == '>' || *p == '!') {
    little = false;
    p++;
  } else if (*p == '=') {
    p++;
  }
  size_t total_bytes = 0;
  size_t total_vals = 0;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
      p++;
    if (!*p)
      break;
    size_t rep = 1;
    if (*p >= '0' && *p <= '9') {
      rep = 0;
      while (*p >= '0' && *p <= '9') {
        size_t d = (size_t)(*p - '0');
        if (rep > (ENLNG_BYTES_MAX_CAP - d) / 10u) {
          char msg[160];
          snprintf(msg, sizeof(msg), "%s: repeat count too large.", fn);
          enlng_throw(msg);
        }
        rep = rep * 10u + d;
        p++;
      }
      if (!*p) {
        char msg[160];
        snprintf(msg, sizeof(msg),
                 "%s: trailing repeat count without format code.", fn);
        enlng_throw(msg);
      }
    }
    char code = *p++;
    size_t item_sz = enlng_struct_code_size(code);
    if (item_sz == 0) {
      char msg[160];
      snprintf(msg, sizeof(msg), "%s: unsupported format code '%c'.", fn, code);
      enlng_throw(msg);
    }
    if (rep > 0 && item_sz > (ENLNG_BYTES_MAX_CAP - total_bytes) / rep) {
      char msg[160];
      snprintf(msg, sizeof(msg), "%s: packed size exceeds 256 MB limit.", fn);
      enlng_throw(msg);
    }
    total_bytes += rep * item_sz;
    if (code != 'x') {
      if (rep > ENLNG_BYTES_MAX_CAP - total_vals) {
        char msg[160];
        snprintf(msg, sizeof(msg), "%s: value count too large.", fn);
        enlng_throw(msg);
      }
      total_vals += rep;
    }
  }
  *out_little = little;
  *out_bytes = total_bytes;
  *out_vals = total_vals;
}

static inline void enlng_struct_copy_ordered(uint8_t *dst, const uint8_t *src,
                                             size_t n, bool swap) {
  if (!swap || n <= 1) {
    memcpy(dst, src, n);
  } else {
    for (size_t i = 0; i < n; i++)
      dst[i] = src[n - 1 - i];
  }
}

static inline EnlngVal enlng_builtin_struct_pack(EnlngVal fmt_val,
                                                 EnlngVal vals_val) {
  const char *fmt = enlng_need_text("struct_pack", fmt_val);
  EnlngList *vals = enlng_need_list("struct_pack", vals_val);
  bool little = true;
  size_t total_bytes = 0, total_vals = 0;
  enlng_struct_measure("struct_pack", fmt, &little, &total_bytes, &total_vals);
  if ((size_t)vals->count != total_vals) {
    char msg[180];
    snprintf(msg, sizeof(msg),
             "struct_pack: expected %lu value(s) for format, got %d.",
             (unsigned long)total_vals, vals->count);
    enlng_throw(msg);
  }
  bool swap = (little != enlng_is_little_endian());
  EnlngBytes *out = enlng_bytes_create(total_bytes);
  size_t off = 0;
  size_t vi = 0;
  const char *p = fmt;
  if (*p == '<' || *p == '>' || *p == '!' || *p == '=')
    p++;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
      p++;
    if (!*p)
      break;
    size_t rep = 1;
    if (*p >= '0' && *p <= '9') {
      rep = 0;
      while (*p >= '0' && *p <= '9')
        rep = rep * 10u + (size_t)(*p++ - '0');
    }
    char code = *p++;
    if (code == 'x') {
      if (rep > 0) {
        memset(out->data + off, 0, rep);
        off += rep;
      }
      continue;
    }
    for (size_t r = 0; r < rep; r++) {
      EnlngVal v = vals->items[vi++];
      uint8_t raw[8];
      size_t sz = enlng_struct_code_size(code);
      switch (code) {
      case 'b': {
        int64_t x = enlng_need_whole("struct_pack", v);
        if (x < -128 || x > 127)
          enlng_throw("struct_pack: 'b' requires a whole number from -128 to 127.");
        int8_t iv = (int8_t)x;
        memcpy(raw, &iv, 1);
        break;
      }
      case 'B': {
        int64_t x = enlng_need_whole("struct_pack", v);
        if (x < 0 || x > 255)
          enlng_throw("struct_pack: 'B' requires a whole number from 0 to 255.");
        uint8_t uv = (uint8_t)x;
        memcpy(raw, &uv, 1);
        break;
      }
      case 'h': {
        int64_t x = enlng_need_whole("struct_pack", v);
        if (x < -32768 || x > 32767)
          enlng_throw("struct_pack: 'h' requires a whole number from -32768 to 32767.");
        int16_t iv = (int16_t)x;
        memcpy(raw, &iv, 2);
        break;
      }
      case 'H': {
        int64_t x = enlng_need_whole("struct_pack", v);
        if (x < 0 || x > 65535)
          enlng_throw("struct_pack: 'H' requires a whole number from 0 to 65535.");
        uint16_t uv = (uint16_t)x;
        memcpy(raw, &uv, 2);
        break;
      }
      case 'i': {
        int64_t x = enlng_need_whole("struct_pack", v);
        if (x < -2147483648LL || x > 2147483647LL)
          enlng_throw("struct_pack: 'i' value out of 32-bit signed range.");
        int32_t iv = (int32_t)x;
        memcpy(raw, &iv, 4);
        break;
      }
      case 'I': {
        int64_t x = enlng_need_whole("struct_pack", v);
        if (x < 0 || x > 4294967295LL)
          enlng_throw("struct_pack: 'I' value out of 32-bit unsigned range.");
        uint32_t uv = (uint32_t)x;
        memcpy(raw, &uv, 4);
        break;
      }
      case 'q': {
        int64_t iv = enlng_need_whole("struct_pack", v);
        memcpy(raw, &iv, 8);
        break;
      }
      case 'Q': {
        uint64_t uv = 0;
        if (!enlng_val_to_u64(v, &uv))
          enlng_throw("struct_pack: 'Q' requires an unsigned 64-bit whole number.");
        memcpy(raw, &uv, 8);
        break;
      }
      case 'f': {
        float fv = 0.0f;
        if (v.type == ENLNG_VAL_FLOAT)
          fv = (float)v.as.f;
        else if (v.type == ENLNG_VAL_INT)
          fv = (float)v.as.i;
        else
          enlng_throw("struct_pack: 'f' requires a number.");
        memcpy(raw, &fv, 4);
        break;
      }
      case 'd': {
        double dv = 0.0;
        if (v.type == ENLNG_VAL_FLOAT)
          dv = v.as.f;
        else if (v.type == ENLNG_VAL_INT)
          dv = (double)v.as.i;
        else
          enlng_throw("struct_pack: 'd' requires a number.");
        memcpy(raw, &dv, 8);
        break;
      }
      case '?': {
        if (v.type != ENLNG_VAL_BOOL)
          enlng_throw("struct_pack: '?' requires a boolean.");
        raw[0] = v.as.b ? 1u : 0u;
        break;
      }
      }
      enlng_struct_copy_ordered(out->data + off, raw, sz, swap);
      off += sz;
    }
  }
  return enlng_make_bytes(out);
}

static inline EnlngVal enlng_builtin_struct_unpack(EnlngVal fmt_val,
                                                   EnlngVal buf_val) {
  const char *fmt = enlng_need_text("struct_unpack", fmt_val);
  EnlngBytes *b = enlng_ffi_need_bytes("struct_unpack", buf_val);
  bool little = true;
  size_t total_bytes = 0, total_vals = 0;
  enlng_struct_measure("struct_unpack", fmt, &little, &total_bytes, &total_vals);
  if (b->len != total_bytes) {
    char msg[180];
    snprintf(msg, sizeof(msg),
             "struct_unpack: expected %lu byte(s) for format, got %lu.",
             (unsigned long)total_bytes, (unsigned long)b->len);
    enlng_throw(msg);
  }
  bool swap = (little != enlng_is_little_endian());
  EnlngList *out = enlng_list_create();
  size_t off = 0;
  const char *p = fmt;
  if (*p == '<' || *p == '>' || *p == '!' || *p == '=')
    p++;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')
      p++;
    if (!*p)
      break;
    size_t rep = 1;
    if (*p >= '0' && *p <= '9') {
      rep = 0;
      while (*p >= '0' && *p <= '9')
        rep = rep * 10u + (size_t)(*p++ - '0');
    }
    char code = *p++;
    if (code == 'x') {
      off += rep;
      continue;
    }
    size_t sz = enlng_struct_code_size(code);
    for (size_t r = 0; r < rep; r++) {
      uint8_t raw[8];
      enlng_struct_copy_ordered(raw, b->data + off, sz, swap);
      off += sz;
      switch (code) {
      case 'b': {
        int8_t v = 0;
        memcpy(&v, raw, 1);
        enlng_list_push(out, enlng_make_int((int64_t)v));
        break;
      }
      case 'B': {
        uint8_t v = 0;
        memcpy(&v, raw, 1);
        enlng_list_push(out, enlng_make_int((int64_t)v));
        break;
      }
      case 'h': {
        int16_t v = 0;
        memcpy(&v, raw, 2);
        enlng_list_push(out, enlng_make_int((int64_t)v));
        break;
      }
      case 'H': {
        uint16_t v = 0;
        memcpy(&v, raw, 2);
        enlng_list_push(out, enlng_make_int((int64_t)v));
        break;
      }
      case 'i': {
        int32_t v = 0;
        memcpy(&v, raw, 4);
        enlng_list_push(out, enlng_make_int((int64_t)v));
        break;
      }
      case 'I': {
        uint32_t v = 0;
        memcpy(&v, raw, 4);
        enlng_list_push(out, enlng_make_int((int64_t)v));
        break;
      }
      case 'q': {
        int64_t v = 0;
        memcpy(&v, raw, 8);
        enlng_list_push(out, enlng_make_int(v));
        break;
      }
      case 'Q': {
        uint64_t v = 0;
        memcpy(&v, raw, 8);
        enlng_list_push(out, enlng_make_u64(v));
        break;
      }
      case 'f': {
        float v = 0.0f;
        memcpy(&v, raw, 4);
        enlng_list_push(out, enlng_make_float((double)v));
        break;
      }
      case 'd': {
        double v = 0.0;
        memcpy(&v, raw, 8);
        enlng_list_push(out, enlng_make_float(v));
        break;
      }
      case '?':
        enlng_list_push(out, enlng_make_bool(raw[0] != 0));
        break;
      }
    }
  }
  return enlng_make_list(out);
}

/* --- 32-Slot Static C FFI Callback Trampoline Pool (Zero JIT / W^X) ---- */
#define ENLNG_CB_MAX_SLOTS 32

typedef enum {
  ENLNG_CB_I32_P0 = 0,
  ENLNG_CB_I32_P1,
  ENLNG_CB_I32_P2,
  ENLNG_CB_I32_P3,
  ENLNG_CB_I32_P4,
  ENLNG_CB_I64_0,
  ENLNG_CB_I64_1,
  ENLNG_CB_I64_2,
  ENLNG_CB_I64_3,
  ENLNG_CB_I64_4,
  ENLNG_CB_I64_5,
  ENLNG_CB_I64_6,
  ENLNG_CB_VOID_P0,
  ENLNG_CB_VOID_P1,
  ENLNG_CB_VOID_P2,
  ENLNG_CB_VOID_P3,
  ENLNG_CB_VOID_P4,
  ENLNG_CB_F64_1,
  ENLNG_CB_F64_2,
  ENLNG_CB_F32_1,
  ENLNG_CB_PTR_P2
} EnlngCbKind;

typedef struct {
  bool active;
  EnlngVal fn;
  EnlngCbKind kind;
  uint8_t ret_type;
  int argc;
  uint8_t arg_types[6];
  void *trampoline;
} EnlngCbSlot;

static EnlngCbSlot enlng_cb_slots[ENLNG_CB_MAX_SLOTS];

static inline void enlng_gc_mark_ffi_roots(void) {
  for (int i = 0; i < ENLNG_CB_MAX_SLOTS; i++) {
    if (enlng_cb_slots[i].active)
      enlng_gc_mark_val(enlng_cb_slots[i].fn);
  }
}

static inline EnlngVal enlng_cb_arg_from_intptr(uint8_t t, intptr_t raw) {
  switch (t) {
  case ENLNG_FFI_PTR:
    return raw ? enlng_make_int((int64_t)raw) : enlng_make_null();
  case ENLNG_FFI_CSTR: {
    const char *s = (const char *)raw;
    return s ? enlng_make_string(s) : enlng_make_null();
  }
  case ENLNG_FFI_I32:
    return enlng_make_int((int64_t)(int32_t)raw);
  case ENLNG_FFI_BOOL:
    return enlng_make_bool(raw != 0);
  default:
    return enlng_make_int((int64_t)raw);
  }
}

static inline EnlngVal enlng_cb_arg_from_i64(uint8_t t, int64_t raw) {
  switch (t) {
  case ENLNG_FFI_PTR:
    return raw ? enlng_make_int((int64_t)(intptr_t)raw) : enlng_make_null();
  case ENLNG_FFI_CSTR: {
    const char *s = (const char *)(intptr_t)raw;
    return s ? enlng_make_string(s) : enlng_make_null();
  }
  case ENLNG_FFI_I32:
    return enlng_make_int((int64_t)(int32_t)raw);
  case ENLNG_FFI_U64:
    return enlng_make_u64((uint64_t)raw);
  case ENLNG_FFI_BOOL:
    return enlng_make_bool(raw != 0);
  default:
    return enlng_make_int(raw);
  }
}

static inline EnlngVal enlng_cb_run_core(int slot_idx, int argc,
                                         EnlngVal *argv) {
  if (enlng_cb_failed)
    return enlng_make_null();
  if (slot_idx < 0 || slot_idx >= ENLNG_CB_MAX_SLOTS ||
      !enlng_cb_slots[slot_idx].active || !enlng_call_hook) {
    enlng_cb_failed = 1;
    snprintf(enlng_cb_err, sizeof(enlng_cb_err),
             "Called a freed or invalid FFI callback.");
    return enlng_make_null();
  }
  EnlngCbSlot *slot = &enlng_cb_slots[slot_idx];
  volatile bool need_gil = (enlng_threads_on > 0) && (enlng_ffi_gil_held == 0);
  if (need_gil)
    enlng_gil_lock();

  int saved_eg = enlng_try_stack.eg_depth;
  int saved_trace = enlng_trace_depth();
  EnlngRootFrame *saved_roots = enlng_native_roots;
  EnlngVal res = enlng_make_null();

  if (saved_eg >= ENLNG_MAX_TRY) {
    enlng_cb_failed = 1;
    snprintf(enlng_cb_err, sizeof(enlng_cb_err),
             "Too many 'try' blocks inside each other.");
  } else {
    enlng_try_stack.eg_depth = saved_eg + 1;
    if (setjmp(enlng_try_stack.eg_jb[saved_eg]) == 0) {
      res = enlng_call_hook(slot->fn, argc, argv);
    } else {
      enlng_cb_failed = 1;
      snprintf(enlng_cb_err, sizeof(enlng_cb_err), "%s",
               enlng_try_stack.eg_msg);
    }
    enlng_try_stack.eg_depth = saved_eg;
    enlng_trace_restore(saved_trace);
    enlng_native_roots = saved_roots;
  }

  if (need_gil)
    enlng_gil_unlock();
  return res;
}

static inline int32_t enlng_cb_invoke_i32_p(int slot_idx, int argc, intptr_t a0,
                                            intptr_t a1, intptr_t a2,
                                            intptr_t a3) {
  EnlngVal argv[4];
  intptr_t raw[4] = {a0, a1, a2, a3};
  EnlngCbSlot *slot = &enlng_cb_slots[slot_idx];
  for (int i = 0; i < argc; i++)
    argv[i] = enlng_cb_arg_from_intptr(slot->arg_types[i], raw[i]);
  EnlngVal r = enlng_cb_run_core(slot_idx, argc, argc > 0 ? argv : NULL);
  if (enlng_cb_failed)
    return 0;
  if (r.type == ENLNG_VAL_INT)
    return (int32_t)r.as.i;
  if (r.type == ENLNG_VAL_BOOL)
    return r.as.b ? 1 : 0;
  enlng_cb_failed = 1;
  snprintf(enlng_cb_err, sizeof(enlng_cb_err),
           "FFI callback expected to return a small number, but got %s.",
           enlng_kind(r));
  return 0;
}

static inline int64_t enlng_cb_invoke_i64(int slot_idx, int argc, int64_t a0,
                                          int64_t a1, int64_t a2, int64_t a3,
                                          int64_t a4, int64_t a5) {
  EnlngVal argv[6];
  int64_t raw[6] = {a0, a1, a2, a3, a4, a5};
  EnlngCbSlot *slot = &enlng_cb_slots[slot_idx];
  for (int i = 0; i < argc; i++)
    argv[i] = enlng_cb_arg_from_i64(slot->arg_types[i], raw[i]);
  EnlngVal r = enlng_cb_run_core(slot_idx, argc, argc > 0 ? argv : NULL);
  if (enlng_cb_failed)
    return 0;
  if (slot->ret_type == ENLNG_FFI_U64) {
    uint64_t u = 0;
    if (enlng_val_to_u64(r, &u))
      return (int64_t)u;
    enlng_cb_failed = 1;
    snprintf(enlng_cb_err, sizeof(enlng_cb_err),
             "FFI callback expected to return an unsigned whole number, but got %s.",
             enlng_kind(r));
    return 0;
  }
  if (r.type == ENLNG_VAL_INT)
    return r.as.i;
  enlng_cb_failed = 1;
  snprintf(enlng_cb_err, sizeof(enlng_cb_err),
           "FFI callback expected to return a whole number, but got %s.",
           enlng_kind(r));
  return 0;
}

static inline void enlng_cb_invoke_void_p(int slot_idx, int argc, intptr_t a0,
                                          intptr_t a1, intptr_t a2,
                                          intptr_t a3) {
  EnlngVal argv[4];
  intptr_t raw[4] = {a0, a1, a2, a3};
  EnlngCbSlot *slot = &enlng_cb_slots[slot_idx];
  for (int i = 0; i < argc; i++)
    argv[i] = enlng_cb_arg_from_intptr(slot->arg_types[i], raw[i]);
  (void)enlng_cb_run_core(slot_idx, argc, argc > 0 ? argv : NULL);
}

static inline double enlng_cb_invoke_f64(int slot_idx, int argc, double a0,
                                         double a1) {
  EnlngVal argv[2];
  argv[0] = enlng_make_float(a0);
  argv[1] = enlng_make_float(a1);
  EnlngVal r = enlng_cb_run_core(slot_idx, argc, argv);
  if (enlng_cb_failed)
    return 0.0;
  if (r.type == ENLNG_VAL_FLOAT)
    return r.as.f;
  if (r.type == ENLNG_VAL_INT)
    return (double)r.as.i;
  enlng_cb_failed = 1;
  snprintf(enlng_cb_err, sizeof(enlng_cb_err),
           "FFI callback expected to return a number, but got %s.",
           enlng_kind(r));
  return 0.0;
}

static inline float enlng_cb_invoke_f32(int slot_idx, float a0) {
  EnlngVal argv[1];
  argv[0] = enlng_make_float((double)a0);
  EnlngVal r = enlng_cb_run_core(slot_idx, 1, argv);
  if (enlng_cb_failed)
    return 0.0f;
  if (r.type == ENLNG_VAL_FLOAT)
    return (float)r.as.f;
  if (r.type == ENLNG_VAL_INT)
    return (float)r.as.i;
  enlng_cb_failed = 1;
  snprintf(enlng_cb_err, sizeof(enlng_cb_err),
           "FFI callback expected to return a small float, but got %s.",
           enlng_kind(r));
  return 0.0f;
}

static inline void *enlng_cb_invoke_ptr_p2(int slot_idx, intptr_t a0,
                                           intptr_t a1) {
  EnlngVal argv[2];
  EnlngCbSlot *slot = &enlng_cb_slots[slot_idx];
  argv[0] = enlng_cb_arg_from_intptr(slot->arg_types[0], a0);
  argv[1] = enlng_cb_arg_from_intptr(slot->arg_types[1], a1);
  EnlngVal r = enlng_cb_run_core(slot_idx, 2, argv);
  if (enlng_cb_failed)
    return NULL;
  if (r.type == ENLNG_VAL_NULL)
    return NULL;
  if (r.type == ENLNG_VAL_INT)
    return (void *)(intptr_t)r.as.i;
  if (r.type == ENLNG_VAL_BYTES && r.as.bytes)
    return (void *)r.as.bytes->data;
  enlng_cb_failed = 1;
  snprintf(enlng_cb_err, sizeof(enlng_cb_err),
           "FFI callback expected to return a pointer, but got %s.",
           enlng_kind(r));
  return NULL;
}

#define ENLNG_CB_DEF_I32_P0(N)                                                 \
  static int32_t enlng_cb_i32_p0_##N(void) {                                   \
    return enlng_cb_invoke_i32_p(N, 0, 0, 0, 0, 0);                            \
  }
#define ENLNG_CB_DEF_I32_P1(N)                                                 \
  static int32_t enlng_cb_i32_p1_##N(intptr_t a0) {                            \
    return enlng_cb_invoke_i32_p(N, 1, a0, 0, 0, 0);                           \
  }
#define ENLNG_CB_DEF_I32_P2(N)                                                 \
  static int32_t enlng_cb_i32_p2_##N(intptr_t a0, intptr_t a1) {               \
    return enlng_cb_invoke_i32_p(N, 2, a0, a1, 0, 0);                          \
  }
#define ENLNG_CB_DEF_I32_P3(N)                                                 \
  static int32_t enlng_cb_i32_p3_##N(intptr_t a0, intptr_t a1, intptr_t a2) {  \
    return enlng_cb_invoke_i32_p(N, 3, a0, a1, a2, 0);                         \
  }
#define ENLNG_CB_DEF_I32_P4(N)                                                 \
  static int32_t enlng_cb_i32_p4_##N(intptr_t a0, intptr_t a1, intptr_t a2,    \
                                     intptr_t a3) {                            \
    return enlng_cb_invoke_i32_p(N, 4, a0, a1, a2, a3);                        \
  }

#define ENLNG_CB_DEF_I64_0(N)                                                  \
  static int64_t enlng_cb_i64_0_##N(void) {                                    \
    return enlng_cb_invoke_i64(N, 0, 0, 0, 0, 0, 0, 0);                        \
  }
#define ENLNG_CB_DEF_I64_1(N)                                                  \
  static int64_t enlng_cb_i64_1_##N(int64_t a0) {                              \
    return enlng_cb_invoke_i64(N, 1, a0, 0, 0, 0, 0, 0);                       \
  }
#define ENLNG_CB_DEF_I64_2(N)                                                  \
  static int64_t enlng_cb_i64_2_##N(int64_t a0, int64_t a1) {                  \
    return enlng_cb_invoke_i64(N, 2, a0, a1, 0, 0, 0, 0);                      \
  }
#define ENLNG_CB_DEF_I64_3(N)                                                  \
  static int64_t enlng_cb_i64_3_##N(int64_t a0, int64_t a1, int64_t a2) {      \
    return enlng_cb_invoke_i64(N, 3, a0, a1, a2, 0, 0, 0);                     \
  }
#define ENLNG_CB_DEF_I64_4(N)                                                  \
  static int64_t enlng_cb_i64_4_##N(int64_t a0, int64_t a1, int64_t a2,        \
                                    int64_t a3) {                              \
    return enlng_cb_invoke_i64(N, 4, a0, a1, a2, a3, 0, 0);                    \
  }
#define ENLNG_CB_DEF_I64_5(N)                                                  \
  static int64_t enlng_cb_i64_5_##N(int64_t a0, int64_t a1, int64_t a2,        \
                                    int64_t a3, int64_t a4) {                  \
    return enlng_cb_invoke_i64(N, 5, a0, a1, a2, a3, a4, 0);                   \
  }
#define ENLNG_CB_DEF_I64_6(N)                                                  \
  static int64_t enlng_cb_i64_6_##N(int64_t a0, int64_t a1, int64_t a2,        \
                                    int64_t a3, int64_t a4, int64_t a5) {      \
    return enlng_cb_invoke_i64(N, 6, a0, a1, a2, a3, a4, a5);                  \
  }

#define ENLNG_CB_DEF_VOID_P0(N)                                                \
  static void enlng_cb_void_p0_##N(void) {                                     \
    enlng_cb_invoke_void_p(N, 0, 0, 0, 0, 0);                                  \
  }
#define ENLNG_CB_DEF_VOID_P1(N)                                                \
  static void enlng_cb_void_p1_##N(intptr_t a0) {                              \
    enlng_cb_invoke_void_p(N, 1, a0, 0, 0, 0);                                 \
  }
#define ENLNG_CB_DEF_VOID_P2(N)                                                \
  static void enlng_cb_void_p2_##N(intptr_t a0, intptr_t a1) {                 \
    enlng_cb_invoke_void_p(N, 2, a0, a1, 0, 0);                                \
  }
#define ENLNG_CB_DEF_VOID_P3(N)                                                \
  static void enlng_cb_void_p3_##N(intptr_t a0, intptr_t a1, intptr_t a2) {    \
    enlng_cb_invoke_void_p(N, 3, a0, a1, a2, 0);                               \
  }
#define ENLNG_CB_DEF_VOID_P4(N)                                                \
  static void enlng_cb_void_p4_##N(intptr_t a0, intptr_t a1, intptr_t a2,      \
                                   intptr_t a3) {                              \
    enlng_cb_invoke_void_p(N, 4, a0, a1, a2, a3);                              \
  }

#define ENLNG_CB_DEF_F64_1(N)                                                  \
  static double enlng_cb_f64_1_##N(double a0) {                                \
    return enlng_cb_invoke_f64(N, 1, a0, 0.0);                                 \
  }
#define ENLNG_CB_DEF_F64_2(N)                                                  \
  static double enlng_cb_f64_2_##N(double a0, double a1) {                     \
    return enlng_cb_invoke_f64(N, 2, a0, a1);                                  \
  }
#define ENLNG_CB_DEF_F32_1(N)                                                  \
  static float enlng_cb_f32_1_##N(float a0) {                                  \
    return enlng_cb_invoke_f32(N, a0);                                         \
  }
#define ENLNG_CB_DEF_PTR_P2(N)                                                 \
  static void *enlng_cb_ptr_p2_##N(intptr_t a0, intptr_t a1) {                 \
    return enlng_cb_invoke_ptr_p2(N, a0, a1);                                  \
  }

#define ENLNG_CB_FOR_32(M)                                                     \
  M(0)  M(1)  M(2)  M(3)  M(4)  M(5)  M(6)  M(7)                               \
  M(8)  M(9)  M(10) M(11) M(12) M(13) M(14) M(15)                              \
  M(16) M(17) M(18) M(19) M(20) M(21) M(22) M(23)                              \
  M(24) M(25) M(26) M(27) M(28) M(29) M(30) M(31)

ENLNG_CB_FOR_32(ENLNG_CB_DEF_I32_P0)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I32_P1)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I32_P2)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I32_P3)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I32_P4)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I64_0)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I64_1)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I64_2)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I64_3)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I64_4)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I64_5)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_I64_6)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_VOID_P0)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_VOID_P1)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_VOID_P2)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_VOID_P3)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_VOID_P4)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_F64_1)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_F64_2)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_F32_1)
ENLNG_CB_FOR_32(ENLNG_CB_DEF_PTR_P2)

#define ENLNG_CB_FN_ADDR(fn_expr) ((EnlngCbVoidFn)(fn_expr))
#define ENLNG_CB_TBL_ENTRY(PFX, N) ENLNG_CB_FN_ADDR(enlng_cb_##PFX##_##N),

static inline void *enlng_cb_get_trampoline(EnlngCbKind kind, int slot) {
  typedef void (*EnlngCbVoidFn)(void);
  static const EnlngCbVoidFn tbl[21][32] = {
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_0), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_2), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_4), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_6), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_8), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_10), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_12), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_14), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_16), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_18), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_20), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_22), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_24), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_26), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_28), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_30), ENLNG_CB_FN_ADDR(enlng_cb_i32_p0_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_0), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_2), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_4), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_6), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_8), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_10), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_12), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_14), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_16), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_18), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_20), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_22), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_24), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_26), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_28), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_30), ENLNG_CB_FN_ADDR(enlng_cb_i32_p1_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_0), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_2), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_4), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_6), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_8), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_10), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_12), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_14), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_16), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_18), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_20), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_22), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_24), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_26), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_28), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_30), ENLNG_CB_FN_ADDR(enlng_cb_i32_p2_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_0), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_2), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_4), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_6), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_8), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_10), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_12), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_14), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_16), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_18), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_20), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_22), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_24), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_26), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_28), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_30), ENLNG_CB_FN_ADDR(enlng_cb_i32_p3_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_0), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_2), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_4), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_6), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_8), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_10), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_12), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_14), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_16), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_18), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_20), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_22), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_24), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_26), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_28), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_30), ENLNG_CB_FN_ADDR(enlng_cb_i32_p4_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_0), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_2), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_4), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_6), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_8), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_10), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_12), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_14), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_16), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_18), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_20), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_22), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_24), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_26), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_28), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_0_30), ENLNG_CB_FN_ADDR(enlng_cb_i64_0_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_0), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_2), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_4), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_6), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_8), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_10), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_12), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_14), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_16), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_18), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_20), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_22), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_24), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_26), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_28), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_1_30), ENLNG_CB_FN_ADDR(enlng_cb_i64_1_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_0), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_2), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_4), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_6), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_8), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_10), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_12), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_14), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_16), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_18), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_20), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_22), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_24), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_26), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_28), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_2_30), ENLNG_CB_FN_ADDR(enlng_cb_i64_2_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_0), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_2), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_4), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_6), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_8), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_10), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_12), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_14), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_16), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_18), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_20), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_22), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_24), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_26), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_28), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_3_30), ENLNG_CB_FN_ADDR(enlng_cb_i64_3_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_0), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_2), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_4), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_6), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_8), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_10), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_12), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_14), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_16), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_18), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_20), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_22), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_24), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_26), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_28), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_4_30), ENLNG_CB_FN_ADDR(enlng_cb_i64_4_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_0), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_2), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_4), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_6), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_8), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_10), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_12), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_14), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_16), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_18), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_20), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_22), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_24), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_26), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_28), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_5_30), ENLNG_CB_FN_ADDR(enlng_cb_i64_5_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_0), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_1),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_2), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_3),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_4), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_5),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_6), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_7),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_8), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_9),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_10), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_11),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_12), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_13),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_14), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_15),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_16), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_17),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_18), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_19),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_20), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_21),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_22), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_23),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_24), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_25),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_26), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_27),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_28), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_29),
          ENLNG_CB_FN_ADDR(enlng_cb_i64_6_30), ENLNG_CB_FN_ADDR(enlng_cb_i64_6_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_0), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_1),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_2), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_3),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_4), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_5),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_6), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_7),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_8), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_9),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_10), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_11),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_12), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_13),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_14), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_15),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_16), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_17),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_18), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_19),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_20), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_21),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_22), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_23),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_24), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_25),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_26), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_27),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_28), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_29),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p0_30), ENLNG_CB_FN_ADDR(enlng_cb_void_p0_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_0), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_1),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_2), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_3),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_4), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_5),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_6), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_7),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_8), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_9),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_10), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_11),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_12), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_13),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_14), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_15),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_16), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_17),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_18), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_19),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_20), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_21),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_22), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_23),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_24), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_25),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_26), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_27),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_28), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_29),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p1_30), ENLNG_CB_FN_ADDR(enlng_cb_void_p1_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_0), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_1),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_2), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_3),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_4), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_5),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_6), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_7),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_8), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_9),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_10), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_11),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_12), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_13),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_14), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_15),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_16), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_17),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_18), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_19),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_20), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_21),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_22), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_23),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_24), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_25),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_26), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_27),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_28), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_29),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p2_30), ENLNG_CB_FN_ADDR(enlng_cb_void_p2_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_0), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_1),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_2), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_3),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_4), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_5),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_6), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_7),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_8), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_9),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_10), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_11),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_12), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_13),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_14), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_15),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_16), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_17),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_18), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_19),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_20), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_21),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_22), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_23),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_24), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_25),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_26), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_27),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_28), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_29),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p3_30), ENLNG_CB_FN_ADDR(enlng_cb_void_p3_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_0), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_1),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_2), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_3),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_4), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_5),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_6), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_7),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_8), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_9),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_10), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_11),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_12), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_13),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_14), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_15),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_16), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_17),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_18), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_19),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_20), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_21),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_22), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_23),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_24), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_25),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_26), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_27),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_28), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_29),
          ENLNG_CB_FN_ADDR(enlng_cb_void_p4_30), ENLNG_CB_FN_ADDR(enlng_cb_void_p4_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_0), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_1),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_2), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_3),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_4), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_5),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_6), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_7),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_8), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_9),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_10), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_11),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_12), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_13),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_14), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_15),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_16), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_17),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_18), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_19),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_20), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_21),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_22), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_23),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_24), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_25),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_26), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_27),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_28), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_29),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_1_30), ENLNG_CB_FN_ADDR(enlng_cb_f64_1_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_0), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_1),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_2), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_3),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_4), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_5),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_6), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_7),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_8), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_9),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_10), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_11),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_12), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_13),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_14), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_15),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_16), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_17),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_18), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_19),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_20), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_21),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_22), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_23),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_24), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_25),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_26), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_27),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_28), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_29),
          ENLNG_CB_FN_ADDR(enlng_cb_f64_2_30), ENLNG_CB_FN_ADDR(enlng_cb_f64_2_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_0), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_1),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_2), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_3),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_4), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_5),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_6), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_7),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_8), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_9),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_10), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_11),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_12), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_13),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_14), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_15),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_16), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_17),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_18), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_19),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_20), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_21),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_22), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_23),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_24), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_25),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_26), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_27),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_28), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_29),
          ENLNG_CB_FN_ADDR(enlng_cb_f32_1_30), ENLNG_CB_FN_ADDR(enlng_cb_f32_1_31),
      },
      {
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_0), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_1),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_2), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_3),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_4), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_5),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_6), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_7),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_8), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_9),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_10), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_11),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_12), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_13),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_14), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_15),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_16), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_17),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_18), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_19),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_20), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_21),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_22), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_23),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_24), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_25),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_26), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_27),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_28), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_29),
          ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_30), ENLNG_CB_FN_ADDR(enlng_cb_ptr_p2_31),
      },
  };
  union {
    EnlngCbVoidFn fp;
    void *p;
  } u;
  u.p = NULL;
  u.fp = tbl[(int)kind][slot];
  return u.p;
}

static inline bool enlng_cb_parse_type(const char *raw, uint8_t *out) {
  char norm[64];
  size_t len = 0;
  const char *s = raw;
  while (*s == ' ' || *s == '\t')
    s++;
  bool prev_sp = false;
  for (; *s; s++) {
    char c = *s;
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
      if (!prev_sp && len > 0 && len + 1 < sizeof(norm)) {
        norm[len++] = ' ';
        prev_sp = true;
      }
    } else if (c == '*') {
      if (len > 0 && norm[len - 1] != ' ' && len + 1 < sizeof(norm))
        norm[len++] = ' ';
      if (len + 1 < sizeof(norm))
        norm[len++] = '*';
      prev_sp = false;
    } else {
      if (len + 1 < sizeof(norm))
        norm[len++] = (char)tolower((unsigned char)c);
      prev_sp = false;
    }
  }
  while (len > 0 && norm[len - 1] == ' ')
    len--;
  norm[len] = '\0';

  const char *t = norm;
  if (strncmp(t, "a ", 2) == 0)
    t += 2;
  else if (strncmp(t, "an ", 3) == 0)
    t += 3;

  if (strcmp(t, "whole number") == 0 || strcmp(t, "i64") == 0 ||
      strcmp(t, "int64") == 0 || strcmp(t, "int64_t") == 0 ||
      strcmp(t, "long long") == 0) {
    *out = ENLNG_FFI_I64;
    return true;
  }
  if (strcmp(t, "small number") == 0 || strcmp(t, "i32") == 0 ||
      strcmp(t, "int32") == 0 || strcmp(t, "int32_t") == 0 ||
      strcmp(t, "int") == 0) {
    *out = ENLNG_FFI_I32;
    return true;
  }
  if (strcmp(t, "unsigned whole number") == 0 || strcmp(t, "u64") == 0 ||
      strcmp(t, "uint64") == 0 || strcmp(t, "uint64_t") == 0 ||
      strcmp(t, "unsigned long long") == 0) {
    *out = ENLNG_FFI_U64;
    return true;
  }
  if (strcmp(t, "number") == 0 || strcmp(t, "decimal") == 0 ||
      strcmp(t, "f64") == 0 || strcmp(t, "double") == 0) {
    *out = ENLNG_FFI_F64;
    return true;
  }
  if (strcmp(t, "small float") == 0 || strcmp(t, "f32") == 0 ||
      strcmp(t, "float") == 0) {
    *out = ENLNG_FFI_F32;
    return true;
  }
  if (strcmp(t, "boolean") == 0 || strcmp(t, "bool") == 0 ||
      strcmp(t, "_bool") == 0) {
    *out = ENLNG_FFI_BOOL;
    return true;
  }
  if (strcmp(t, "text") == 0 || strcmp(t, "cstr") == 0 ||
      strcmp(t, "const char *") == 0 || strcmp(t, "char *") == 0) {
    *out = ENLNG_FFI_CSTR;
    return true;
  }
  if (strcmp(t, "pointer") == 0 || strcmp(t, "ptr") == 0 ||
      strcmp(t, "void *") == 0 || strcmp(t, "const void *") == 0) {
    *out = ENLNG_FFI_PTR;
    return true;
  }
  if (strcmp(t, "nothing") == 0 || strcmp(t, "void") == 0) {
    *out = ENLNG_FFI_VOID;
    return true;
  }
  return false;
}

static inline bool enlng_cb_is_ptr_word(uint8_t t) {
  if (t == ENLNG_FFI_PTR || t == ENLNG_FFI_I32 || t == ENLNG_FFI_BOOL ||
      t == ENLNG_FFI_CSTR)
    return true;
#if !defined(__i386__) && !defined(_M_IX86)
  if (t == ENLNG_FFI_I64 || t == ENLNG_FFI_U64)
    return true;
#endif
  return false;
}

static inline bool enlng_cb_is_i64_word(uint8_t t) {
  if (t == ENLNG_FFI_I64 || t == ENLNG_FFI_U64)
    return true;
#if !defined(__i386__) && !defined(_M_IX86)
  if (t == ENLNG_FFI_PTR || t == ENLNG_FFI_I32 || t == ENLNG_FFI_BOOL ||
      t == ENLNG_FFI_CSTR)
    return true;
#endif
  return false;
}

static inline bool enlng_cb_parse_sig(const char *sig, EnlngCbKind *out_kind,
                                      uint8_t *out_ret, int *out_argc,
                                      uint8_t *out_args) {
  const char *arrow = strstr(sig, "->");
  if (!arrow)
    return false;
  uint8_t ret_type = ENLNG_FFI_VOID;
  if (!enlng_cb_parse_type(arrow + 2, &ret_type))
    return false;

  size_t plen = (size_t)(arrow - sig);
  if (plen >= 256)
    return false;
  char pbuf[256];
  memcpy(pbuf, sig, plen);
  pbuf[plen] = '\0';

  char *ps = pbuf;
  while (*ps == ' ' || *ps == '\t')
    ps++;
  size_t cur = strlen(ps);
  while (cur > 0 && (ps[cur - 1] == ' ' || ps[cur - 1] == '\t'))
    ps[--cur] = '\0';
  if (cur >= 2 && ps[0] == '(' && ps[cur - 1] == ')') {
    ps[--cur] = '\0';
    ps++;
    while (*ps == ' ' || *ps == '\t')
      ps++;
    cur = strlen(ps);
    while (cur > 0 && (ps[cur - 1] == ' ' || ps[cur - 1] == '\t'))
      ps[--cur] = '\0';
  }

  int argc = 0;
  if (cur > 0) {
    char *tok = ps;
    for (;;) {
      char *comma = strchr(tok, ',');
      if (comma)
        *comma = '\0';
      uint8_t at = ENLNG_FFI_VOID;
      if (!enlng_cb_parse_type(tok, &at))
        return false;
      if (at == ENLNG_FFI_VOID) {
        if (argc == 0 && !comma) {
          argc = 0;
          break;
        }
        return false;
      }
      if (argc >= 6)
        return false;
      out_args[argc++] = at;
      if (!comma)
        break;
      tok = comma + 1;
    }
  }

  *out_ret = ret_type;
  *out_argc = argc;

  if (ret_type == ENLNG_FFI_I32 && argc <= 4) {
    bool ok = true;
    for (int i = 0; i < argc; i++)
      if (!enlng_cb_is_ptr_word(out_args[i]))
        ok = false;
    if (ok) {
      *out_kind = (EnlngCbKind)(ENLNG_CB_I32_P0 + argc);
      return true;
    }
  }
  if (ret_type == ENLNG_FFI_VOID && argc <= 4) {
    bool ok = true;
    for (int i = 0; i < argc; i++)
      if (!enlng_cb_is_ptr_word(out_args[i]))
        ok = false;
    if (ok) {
      *out_kind = (EnlngCbKind)(ENLNG_CB_VOID_P0 + argc);
      return true;
    }
  }
  if ((ret_type == ENLNG_FFI_I64 || ret_type == ENLNG_FFI_U64) && argc <= 6) {
    bool ok = true;
    for (int i = 0; i < argc; i++)
      if (!enlng_cb_is_i64_word(out_args[i]))
        ok = false;
    if (ok) {
      *out_kind = (EnlngCbKind)(ENLNG_CB_I64_0 + argc);
      return true;
    }
  }
  if (ret_type == ENLNG_FFI_F64 && argc == 1 && out_args[0] == ENLNG_FFI_F64) {
    *out_kind = ENLNG_CB_F64_1;
    return true;
  }
  if (ret_type == ENLNG_FFI_F64 && argc == 2 &&
      out_args[0] == ENLNG_FFI_F64 && out_args[1] == ENLNG_FFI_F64) {
    *out_kind = ENLNG_CB_F64_2;
    return true;
  }
  if (ret_type == ENLNG_FFI_F32 && argc == 1 && out_args[0] == ENLNG_FFI_F32) {
    *out_kind = ENLNG_CB_F32_1;
    return true;
  }
  if (ret_type == ENLNG_FFI_PTR && argc == 2 &&
      enlng_cb_is_ptr_word(out_args[0]) && enlng_cb_is_ptr_word(out_args[1])) {
    *out_kind = ENLNG_CB_PTR_P2;
    return true;
  }
  return false;
}

static inline EnlngVal enlng_builtin_ffi_callback(EnlngVal fn_val,
                                                  EnlngVal sig_val) {
  if (fn_val.type != ENLNG_VAL_FUNC || !fn_val.as.fn)
    enlng_throw("'ffi_callback' needs a function as its first input.");
  const char *sig = enlng_need_text("ffi_callback", sig_val);
  if (!enlng_call_hook)
    enlng_throw("'ffi_callback' is not available here.");

  EnlngCbKind kind = ENLNG_CB_I32_P0;
  uint8_t ret_type = ENLNG_FFI_VOID;
  int argc = 0;
  uint8_t arg_types[6] = {0};
  if (!enlng_cb_parse_sig(sig, &kind, &ret_type, &argc, arg_types)) {
    char msg[260];
    snprintf(msg, sizeof(msg),
             "ffi_callback: unsupported callback signature '%.160s'.", sig);
    enlng_throw(msg);
  }

  int free_slot = -1;
  for (int i = 0; i < ENLNG_CB_MAX_SLOTS; i++) {
    if (!enlng_cb_slots[i].active) {
      free_slot = i;
      break;
    }
  }
  if (free_slot < 0)
    enlng_throw("ffi_callback: all 32 callback slots are in use. Free unused callbacks with ffi_callback_free().");

  void *tramp = enlng_cb_get_trampoline(kind, free_slot);
  EnlngCbSlot *slot = &enlng_cb_slots[free_slot];
  slot->active = true;
  slot->fn = fn_val;
  slot->kind = kind;
  slot->ret_type = ret_type;
  slot->argc = argc;
  for (int i = 0; i < argc; i++)
    slot->arg_types[i] = arg_types[i];
  slot->trampoline = tramp;
  return enlng_make_int((int64_t)(intptr_t)tramp);
}

static inline EnlngVal enlng_builtin_ffi_callback_free(EnlngVal cb_val) {
  if (cb_val.type == ENLNG_VAL_NULL)
    return enlng_make_null();
  if (cb_val.type != ENLNG_VAL_INT)
    enlng_throw("ffi_callback_free: needs a callback pointer.");
  if (cb_val.as.i == 0)
    return enlng_make_null();
  void *target = (void *)(intptr_t)cb_val.as.i;
  for (int i = 0; i < ENLNG_CB_MAX_SLOTS; i++) {
    if (enlng_cb_slots[i].active && enlng_cb_slots[i].trampoline == target) {
      enlng_cb_slots[i].active = false;
      enlng_cb_slots[i].fn = enlng_make_null();
      enlng_cb_slots[i].trampoline = NULL;
      return enlng_make_null();
    }
  }
  enlng_throw("ffi_callback_free: pointer is not an active callback.");
  return enlng_make_null();
}

#ifndef ENLNG_WAVE1_OS_TTY_INC
#define ENLNG_WAVE1_OS_TTY_INC

/* =====================================================================
 * 1. ASYNC-SIGNAL-SAFE OS SIGNALS
 * ===================================================================== */

#define ENLNG_SIG_IDX_INT   0
#define ENLNG_SIG_IDX_TERM  1
#define ENLNG_SIG_BIT_INT   ((sig_atomic_t)1)
#define ENLNG_SIG_BIT_TERM  ((sig_atomic_t)2)

static EnlngVal enlng_sig_handlers[2] = {
    {ENLNG_VAL_NULL, {0}},
    {ENLNG_VAL_NULL, {0}}
};
static volatile sig_atomic_t enlng_sig_dispatching = 0;

/*
 * GC integration note for integrator:
 * Wire enlng_gc_mark_runtime_roots() into src/enlng_runtime.h (called from
 * vm_gc() and igc() and enlng_gc_collect_native()) so BOTH FFI callbacks and
 * registered OS signal handlers remain rooted across garbage collection:
 *
 *   static inline void enlng_gc_mark_runtime_roots(void) {
 *     enlng_gc_mark_ffi_roots();     // from wave1_ffi_runtime.inc
 *     enlng_gc_mark_signal_roots();  // marks enlng_sig_handlers[0..1]
 *   }
 */
static inline void enlng_gc_mark_signal_roots(void) {
  for (int i = 0; i < 2; i++) {
    if (enlng_sig_handlers[i].type == ENLNG_VAL_FUNC) {
      enlng_gc_mark_val(enlng_sig_handlers[i]);
    }
  }
}

#if defined(_WIN32)
typedef void (*enlng_c_sig_fn_t)(int);
typedef enlng_c_sig_fn_t (*enlng_win_signal_fn_t)(int, enlng_c_sig_fn_t);
static enlng_win_signal_fn_t enlng_ucrt_signal_fn = NULL;
static int enlng_ucrt_signal_probed = 0;

static inline void enlng_win_probe_ucrt_signal(void) {
  if (enlng_ucrt_signal_probed)
    return;
  enlng_ucrt_signal_probed = 1;
  HMODULE h = GetModuleHandleA("ucrtbase.dll");
  if (!h)
    h = LoadLibraryA("ucrtbase.dll");
  if (h) {
    FARPROC fp = GetProcAddress(h, "signal");
    if (fp)
      memcpy(&enlng_ucrt_signal_fn, &fp, sizeof(enlng_ucrt_signal_fn));
  }
}
#endif

#if !defined(__EMSCRIPTEN__)
/* Pure async-signal-safe C handler: ZERO malloc, GC, stdio, or Enlng calls! */
static void enlng_sig_c_handler(int sig) {
  if (sig == SIGINT) {
    enlng_sig_pending_mask |= ENLNG_SIG_BIT_INT;
  } else if (sig == SIGTERM) {
    enlng_sig_pending_mask |= ENLNG_SIG_BIT_TERM;
  }
#ifdef _WIN32
  /* Windows resets signal disposition to SIG_DFL on delivery; re-arm safely. */
  signal(sig, enlng_sig_c_handler);
  if (enlng_ucrt_signal_fn) {
    enlng_ucrt_signal_fn(sig, enlng_sig_c_handler);
  }
#endif
}
#endif

static inline int enlng_sig_parse_name(const char *name, int *out_c_sig,
                                       sig_atomic_t *out_bit) {
  if (strcmp(name, "SIGINT") == 0) {
    *out_c_sig = SIGINT;
    *out_bit = ENLNG_SIG_BIT_INT;
    return ENLNG_SIG_IDX_INT;
  }
  if (strcmp(name, "SIGTERM") == 0) {
    *out_c_sig = SIGTERM;
    *out_bit = ENLNG_SIG_BIT_TERM;
    return ENLNG_SIG_IDX_TERM;
  }
  return -1;
}

static inline sig_atomic_t enlng_sig_take_pending(void) {
  if (enlng_sig_pending_mask == 0)
    return 0;
#if defined(__EMSCRIPTEN__)
  sig_atomic_t mask = enlng_sig_pending_mask;
  enlng_sig_pending_mask = 0;
  return mask;
#elif defined(_WIN32)
  if (sizeof(sig_atomic_t) == sizeof(LONG)) {
    return (sig_atomic_t)InterlockedExchange(
        (volatile LONG *)(void *)&enlng_sig_pending_mask, 0);
  } else {
    sig_atomic_t mask = enlng_sig_pending_mask;
    enlng_sig_pending_mask = 0;
    return mask;
  }
#else
  sigset_t set, oldset;
  sigemptyset(&set);
  sigaddset(&set, SIGINT);
  sigaddset(&set, SIGTERM);
  sigprocmask(SIG_BLOCK, &set, &oldset);
  sig_atomic_t mask = enlng_sig_pending_mask;
  enlng_sig_pending_mask = 0;
  sigprocmask(SIG_SETMASK, &oldset, NULL);
  return mask;
#endif
}

static inline int enlng_sig_dispatch_pending(void) {
  if (enlng_sig_dispatching)
    return 0;
  if (enlng_sig_pending_mask == 0)
    return 0;
  if (!enlng_call_hook)
    return 0;

  sig_atomic_t mask = enlng_sig_take_pending();
  if (mask == 0)
    return 0;

  int count = 0;
  enlng_sig_dispatching = 1;
  if (enlng_try_stack.eg_depth < ENLNG_MAX_TRY) {
    int slot = enlng_try_stack.eg_depth++;
    int saved_trace = enlng_trace_depth();
    if (setjmp(enlng_try_stack.eg_jb[slot]) == 0) {
      for (int idx = 0; idx < 2; idx++) {
        sig_atomic_t bit = (sig_atomic_t)(1 << idx);
        if ((mask & bit) && enlng_sig_handlers[idx].type == ENLNG_VAL_FUNC) {
          enlng_call_hook(enlng_sig_handlers[idx], 0, NULL);
          count++;
        }
      }
      enlng_try_stack.eg_depth = slot;
    } else {
      enlng_try_stack.eg_depth = slot;
      enlng_trace_restore(saved_trace);
      enlng_sig_dispatching = 0;
      enlng_throw(enlng_try_stack.eg_msg);
    }
  } else {
    for (int idx = 0; idx < 2; idx++) {
      sig_atomic_t bit = (sig_atomic_t)(1 << idx);
      if ((mask & bit) && enlng_sig_handlers[idx].type == ENLNG_VAL_FUNC) {
        enlng_call_hook(enlng_sig_handlers[idx], 0, NULL);
        count++;
      }
    }
  }
  enlng_sig_dispatching = 0;
  return count;
}

static inline EnlngVal enlng_builtin_on_signal(EnlngVal sig_name_val,
                                               EnlngVal fn_val) {
  const char *name = enlng_need_text("on_signal", sig_name_val);
  int c_sig = 0;
  sig_atomic_t bit = 0;
  int idx = enlng_sig_parse_name(name, &c_sig, &bit);
  if (idx < 0) {
    char msg[160];
    snprintf(msg, sizeof(msg),
             "'on_signal' does not know signal '%.64s'. Use \"SIGINT\" or \"SIGTERM\".",
             name);
    enlng_throw(msg);
  }
  if (fn_val.type != ENLNG_VAL_FUNC && fn_val.type != ENLNG_VAL_NULL) {
    enlng_throw("'on_signal' needs a function or null as the second argument.");
  }

  if (fn_val.type == ENLNG_VAL_NULL) {
    enlng_sig_handlers[idx] = enlng_make_null();
#if !defined(__EMSCRIPTEN__)
    enlng_sig_pending_mask &= ~bit;
#if defined(_WIN32)
    signal(c_sig, SIG_DFL);
    enlng_win_probe_ucrt_signal();
    if (enlng_ucrt_signal_fn)
      enlng_ucrt_signal_fn(c_sig, SIG_DFL);
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = SIG_DFL;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    sigaction(c_sig, &sa, NULL);
#endif
#else
    (void)c_sig;
    (void)bit;
#endif
  } else {
    enlng_sig_handlers[idx] = fn_val;
#if !defined(__EMSCRIPTEN__)
#if defined(_WIN32)
    enlng_win_probe_ucrt_signal();
    if (enlng_ucrt_signal_fn)
      enlng_ucrt_signal_fn(c_sig, enlng_sig_c_handler);
    if (signal(c_sig, enlng_sig_c_handler) == SIG_ERR) {
      enlng_sig_handlers[idx] = enlng_make_null();
      enlng_throw("'on_signal' could not install the signal handler.");
    }
#else
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = enlng_sig_c_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0; /* SA_RESTART=0 so blocking reads/polls wake cleanly */
    if (sigaction(c_sig, &sa, NULL) != 0) {
      enlng_sig_handlers[idx] = enlng_make_null();
      enlng_throw("'on_signal' could not install the signal handler.");
    }
#endif
#endif
  }
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_poll_signals(void) {
  return enlng_make_int((int64_t)enlng_sig_dispatch_pending());
}

/* =====================================================================
 * 2. CROSS-PLATFORM RAW TTY
 * ===================================================================== */

#if defined(_WIN32)
static bool enlng_tty_raw_active = false;
static bool enlng_tty_atexit_reg = false;
static DWORD enlng_tty_saved_in_mode = 0;
#elif !defined(__EMSCRIPTEN__)
static bool enlng_tty_raw_active = false;
static bool enlng_tty_atexit_reg = false;
static struct termios enlng_tty_saved_termios;
#endif

static inline bool enlng_tty_check_terminal(void) {
#if defined(__EMSCRIPTEN__)
  return false;
#elif defined(_WIN32)
  if (!_isatty(0))
    return false;
  HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
  if (!hIn || hIn == INVALID_HANDLE_VALUE)
    return false;
  DWORD mode = 0;
  return GetConsoleMode(hIn, &mode) != 0;
#else
  return isatty(STDIN_FILENO) != 0;
#endif
}

static void enlng_tty_restore_raw(void) {
#if defined(_WIN32)
  if (!enlng_tty_raw_active)
    return;
  HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
  if (hIn && hIn != INVALID_HANDLE_VALUE)
    SetConsoleMode(hIn, enlng_tty_saved_in_mode);
  enlng_tty_raw_active = false;
#elif !defined(__EMSCRIPTEN__)
  if (!enlng_tty_raw_active)
    return;
  tcsetattr(STDIN_FILENO, TCSAFLUSH, &enlng_tty_saved_termios);
  enlng_tty_raw_active = false;
#endif
}

static inline EnlngVal enlng_builtin_tty_is_terminal(void) {
  return enlng_make_bool(enlng_tty_check_terminal());
}

static inline EnlngVal enlng_builtin_tty_size(void) {
  int64_t cols = 80;
  int64_t rows = 24;
#if defined(_WIN32)
  HANDLE hOut = GetStdHandle(STD_OUTPUT_HANDLE);
  if (hOut && hOut != INVALID_HANDLE_VALUE) {
    CONSOLE_SCREEN_BUFFER_INFO csbi;
    if (GetConsoleScreenBufferInfo(hOut, &csbi)) {
      int64_t c = (int64_t)(csbi.srWindow.Right - csbi.srWindow.Left + 1);
      int64_t r = (int64_t)(csbi.srWindow.Bottom - csbi.srWindow.Top + 1);
      if (c > 0) cols = c;
      if (r > 0) rows = r;
    }
  }
#elif !defined(__EMSCRIPTEN__)
  struct winsize ws;
  memset(&ws, 0, sizeof(ws));
  if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 ||
      ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) == 0) {
    if (ws.ws_col > 0) cols = (int64_t)ws.ws_col;
    if (ws.ws_row > 0) rows = (int64_t)ws.ws_row;
  }
#endif
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "cols", enlng_make_int(cols));
  enlng_map_set(m, "rows", enlng_make_int(rows));
  return m;
}

static inline EnlngVal enlng_builtin_tty_raw_begin(void) {
#if defined(__EMSCRIPTEN__)
  return enlng_make_bool(false);
#elif defined(_WIN32)
  if (!enlng_tty_check_terminal())
    return enlng_make_bool(false);
  if (enlng_tty_raw_active)
    return enlng_make_bool(true);
  HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
  DWORD mode = 0;
  if (!GetConsoleMode(hIn, &mode))
    return enlng_make_bool(false);
  enlng_tty_saved_in_mode = mode;
  DWORD raw = mode & ~(DWORD)(ENABLE_LINE_INPUT | ENABLE_ECHO_INPUT |
                              ENABLE_PROCESSED_INPUT);
  if (!SetConsoleMode(hIn, raw))
    return enlng_make_bool(false);
  enlng_tty_raw_active = true;
  if (!enlng_tty_atexit_reg) {
    atexit(enlng_tty_restore_raw);
    enlng_tty_atexit_reg = true;
  }
  return enlng_make_bool(true);
#else
  if (!enlng_tty_check_terminal())
    return enlng_make_bool(false);
  if (enlng_tty_raw_active)
    return enlng_make_bool(true);
  struct termios raw;
  if (tcgetattr(STDIN_FILENO, &enlng_tty_saved_termios) != 0)
    return enlng_make_bool(false);
  raw = enlng_tty_saved_termios;
  raw.c_iflag &= ~(tcflag_t)(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
  raw.c_oflag &= ~(tcflag_t)(OPOST);
  raw.c_cflag |= (tcflag_t)(CS8);
  raw.c_lflag &= ~(tcflag_t)(ECHO | ICANON | IEXTEN | ISIG);
  raw.c_cc[VMIN] = 0;
  raw.c_cc[VTIME] = 0;
  if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0)
    return enlng_make_bool(false);
  enlng_tty_raw_active = true;
  if (!enlng_tty_atexit_reg) {
    atexit(enlng_tty_restore_raw);
    enlng_tty_atexit_reg = true;
  }
  return enlng_make_bool(true);
#endif
}

static inline EnlngVal enlng_builtin_tty_raw_end(void) {
#if defined(__EMSCRIPTEN__)
  return enlng_make_bool(false);
#else
  if (!enlng_tty_raw_active)
    return enlng_make_bool(false);
  enlng_tty_restore_raw();
  return enlng_make_bool(true);
#endif
}

static inline int enlng_tty_cp_to_utf8(uint32_t cp, char out[8]) {
  if (cp < 0x80u) {
    out[0] = (char)cp;
    out[1] = '\0';
    return 1;
  }
  if (cp < 0x800u) {
    out[0] = (char)(0xC0u | (cp >> 6));
    out[1] = (char)(0x80u | (cp & 0x3Fu));
    out[2] = '\0';
    return 2;
  }
  if (cp < 0x10000u) {
    out[0] = (char)(0xE0u | (cp >> 12));
    out[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[2] = (char)(0x80u | (cp & 0x3Fu));
    out[3] = '\0';
    return 3;
  }
  if (cp <= 0x10FFFFu) {
    out[0] = (char)(0xF0u | (cp >> 18));
    out[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    out[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    out[3] = (char)(0x80u | (cp & 0x3Fu));
    out[4] = '\0';
    return 4;
  }
  out[0] = '\0';
  return 0;
}

#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
static inline int enlng_tty_posix_poll_read(int fd, int timeout_ms, uint8_t *out) {
  struct pollfd pfd;
  pfd.fd = fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  int pr = poll(&pfd, 1, timeout_ms);
  if (pr <= 0)
    return pr;
  if (!(pfd.revents & POLLIN))
    return 0;
  ssize_t nr = read(fd, out, 1);
  return nr == 1 ? 1 : 0;
}
#endif

static inline EnlngVal enlng_builtin_tty_read_key(EnlngVal timeout_val) {
  int64_t timeout_ms = enlng_need_whole("tty_read_key", timeout_val);
  if (timeout_ms < 0)
    enlng_throw("'tty_read_key' timeout_ms cannot be negative.");
#if defined(__EMSCRIPTEN__)
  return enlng_make_null();
#elif defined(_WIN32)
  if (!enlng_tty_check_terminal())
    return enlng_make_null();
  HANDLE hIn = GetStdHandle(STD_INPUT_HANDLE);
  DWORD start_tick = GetTickCount();
  DWORD total_ms = timeout_ms > 0x7FFFFFFFLL ? 0x7FFFFFFFu : (DWORD)timeout_ms;
  for (;;) {
    DWORD elapsed = GetTickCount() - start_tick;
    DWORD rem = (elapsed >= total_ms) ? 0u : (total_ms - elapsed);
    DWORD wr = WaitForSingleObject(hIn, rem);
    if (wr != WAIT_OBJECT_0)
      return enlng_make_null();
    DWORD nread = 0;
    INPUT_RECORD rec;
    if (!ReadConsoleInputW(hIn, &rec, 1, &nread) || nread == 0)
      return enlng_make_null();
    if (rec.EventType != KEY_EVENT || !rec.Event.KeyEvent.bKeyDown)
      continue;
    WORD vk = rec.Event.KeyEvent.wVirtualKeyCode;
    switch (vk) {
    case VK_UP:     return enlng_make_string("UP");
    case VK_DOWN:   return enlng_make_string("DOWN");
    case VK_LEFT:   return enlng_make_string("LEFT");
    case VK_RIGHT:  return enlng_make_string("RIGHT");
    case VK_RETURN: return enlng_make_string("ENTER");
    case VK_ESCAPE: return enlng_make_string("ESC");
    case VK_BACK:   return enlng_make_string("BACKSPACE");
    case VK_TAB:    return enlng_make_string("TAB");
    case VK_HOME:   return enlng_make_string("HOME");
    case VK_END:    return enlng_make_string("END");
    case VK_DELETE: return enlng_make_string("DELETE");
    case VK_PRIOR:  return enlng_make_string("PAGE_UP");
    case VK_NEXT:   return enlng_make_string("PAGE_DOWN");
    default: break;
    }
    WCHAR wc = rec.Event.KeyEvent.uChar.UnicodeChar;
    if (wc == 0)
      continue;
    uint32_t cp = (uint32_t)wc;
    if (wc >= 0xD800u && wc <= 0xDBFFu) {
      DWORD n2 = 0;
      INPUT_RECORD rec2;
      if (PeekConsoleInputW(hIn, &rec2, 1, &n2) && n2 == 1 &&
          rec2.EventType == KEY_EVENT && rec2.Event.KeyEvent.bKeyDown &&
          rec2.Event.KeyEvent.uChar.UnicodeChar >= 0xDC00u &&
          rec2.Event.KeyEvent.uChar.UnicodeChar <= 0xDFFFu) {
        ReadConsoleInputW(hIn, &rec2, 1, &n2);
        cp = 0x10000u + (((uint32_t)(wc - 0xD800u) << 10) |
                         (uint32_t)(rec2.Event.KeyEvent.uChar.UnicodeChar - 0xDC00u));
      }
    }
    char u8[8];
    int nbytes = enlng_tty_cp_to_utf8(cp, u8);
    if (nbytes > 0)
      return enlng_make_string_len(u8, (size_t)nbytes);
  }
#else
  if (!enlng_tty_check_terminal())
    return enlng_make_null();
  int tms = timeout_ms > 2147483647LL ? 2147483647 : (int)timeout_ms;
  uint8_t c = 0;
  if (enlng_tty_posix_poll_read(STDIN_FILENO, tms, &c) <= 0)
    return enlng_make_null();
  if (c == '\r' || c == '\n')
    return enlng_make_string("ENTER");
  if (c == '\t')
    return enlng_make_string("TAB");
  if (c == 127 || c == 8)
    return enlng_make_string("BACKSPACE");
  if (c == 0x1B) {
    uint8_t c2 = 0;
    if (enlng_tty_posix_poll_read(STDIN_FILENO, 20, &c2) <= 0)
      return enlng_make_string("ESC");
    if (c2 == '[') {
      uint8_t seq[16];
      int slen = 0;
      while (slen < 15) {
        uint8_t ch = 0;
        if (enlng_tty_posix_poll_read(STDIN_FILENO, 20, &ch) <= 0)
          break;
        seq[slen++] = ch;
        if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '~')
          break;
      }
      if (slen == 1) {
        if (seq[0] == 'A') return enlng_make_string("UP");
        if (seq[0] == 'B') return enlng_make_string("DOWN");
        if (seq[0] == 'C') return enlng_make_string("RIGHT");
        if (seq[0] == 'D') return enlng_make_string("LEFT");
        if (seq[0] == 'H') return enlng_make_string("HOME");
        if (seq[0] == 'F') return enlng_make_string("END");
      } else if (slen >= 2 && seq[slen - 1] == '~') {
        if (seq[0] == '1' || seq[0] == '7') return enlng_make_string("HOME");
        if (seq[0] == '3') return enlng_make_string("DELETE");
        if (seq[0] == '4' || seq[0] == '8') return enlng_make_string("END");
        if (seq[0] == '5') return enlng_make_string("PAGE_UP");
        if (seq[0] == '6') return enlng_make_string("PAGE_DOWN");
      }
      return enlng_make_string("ESC");
    }
    if (c2 == 'O') {
      uint8_t c3 = 0;
      if (enlng_tty_posix_poll_read(STDIN_FILENO, 20, &c3) > 0) {
        if (c3 == 'A') return enlng_make_string("UP");
        if (c3 == 'B') return enlng_make_string("DOWN");
        if (c3 == 'C') return enlng_make_string("RIGHT");
        if (c3 == 'D') return enlng_make_string("LEFT");
        if (c3 == 'H') return enlng_make_string("HOME");
        if (c3 == 'F') return enlng_make_string("END");
      }
      return enlng_make_string("ESC");
    }
    return enlng_make_string("ESC");
  }
  char u8[8];
  u8[0] = (char)c;
  int need = 1;
  if ((c & 0xE0u) == 0xC0u) need = 2;
  else if ((c & 0xF0u) == 0xE0u) need = 3;
  else if ((c & 0xF8u) == 0xF0u) need = 4;
  int got = 1;
  while (got < need) {
    uint8_t cont = 0;
    if (enlng_tty_posix_poll_read(STDIN_FILENO, 20, &cont) <= 0)
      break;
    u8[got++] = (char)cont;
  }
  u8[got] = '\0';
  return enlng_make_string_len(u8, (size_t)got);
#endif
}

#endif /* ENLNG_WAVE1_OS_TTY_INC */

static void enlng_gc_mark_concurrency_roots(void);
static inline void enlng_gc_mark_http_roots(void);

static inline void enlng_gc_mark_runtime_roots(void) {
  for (int i = 0; i < enlng_gc_nextra; i++)
    enlng_gc_mark_val(enlng_gc_extra[i]);
  enlng_gc_mark_oop_roots();
  enlng_gc_mark_ffi_roots();
  enlng_gc_mark_signal_roots();
  enlng_gc_mark_concurrency_roots();
  enlng_gc_mark_http_roots();
}

/* --- Bytes ------------------------------------------------------------- */
/* read bytes from "photo.png": a list of numbers from 0 to 255 */
static inline EnlngVal enlng_builtin_read_bytes(EnlngVal path) {
  char msg[300];
  if (path.type != ENLNG_VAL_STRING || !path.as.s)
    enlng_throw("'read bytes from' needs the name of a file as text.");
  FILE *f = fopen(path.as.s, "rb");
  if (!f) {
    snprintf(msg, sizeof(msg), "Could not open the file '%s'.", path.as.s);
    enlng_throw(msg);
  }
  EnlngList *out = enlng_list_create();
  unsigned char chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0)
    for (size_t i = 0; i < n; i++)
      enlng_list_push(out, enlng_make_int(chunk[i]));
  fclose(f);
  return enlng_make_list(out);
}

/* write the data to "copy.png": a list of numbers as bytes, anything else as text */
static inline EnlngVal enlng_builtin_write_data(EnlngVal data, EnlngVal path) {
  char msg[300];
  if (path.type != ENLNG_VAL_STRING || !path.as.s)
    enlng_throw("'write ... to' needs the name of a file as text after 'to'.");
  FILE *f = fopen(path.as.s, "wb");
  if (!f) {
    snprintf(msg, sizeof(msg), "Could not write the file '%s'.", path.as.s);
    enlng_throw(msg);
  }
  if (data.type == ENLNG_VAL_LIST && data.as.l) {
    for (int i = 0; i < data.as.l->count; i++) {
      EnlngVal b = data.as.l->items[i];
      if (b.type != ENLNG_VAL_INT || b.as.i < 0 || b.as.i > 255) {
        fclose(f);
        snprintf(msg, sizeof(msg),
                 "Item %d of the list is not a byte. Bytes are whole numbers from 0 to 255.",
                 i);
        enlng_throw(msg);
      }
      fputc((int)b.as.i, f);
    }
  } else {
    EnlngVal t = enlng_builtin_to_text(data);
    if (t.as.s)
      fputs(t.as.s, f);
  }
  fclose(f);
  return enlng_make_null();
}

static inline EnlngBytes *enlng_need_bytes(const char *fn, EnlngVal v) {
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes)
    return v.as.bytes;
  char msg[200];
  snprintf(msg, sizeof(msg), "'%s' needs bytes, but got %s.", fn, enlng_kind(v));
  enlng_throw(msg);
  return NULL;
}

static inline EnlngVal enlng_builtin_bytes_new(EnlngVal n_val) {
  int64_t n = enlng_need_whole("bytes_new", n_val);
  if (n < 0)
    enlng_throw("bytes_new: length cannot be negative.");
  if ((uint64_t)n > (uint64_t)ENLNG_BYTES_MAX_CAP)
    enlng_throw("bytes_new: length exceeds the 256 MB size limit.");
  return enlng_make_bytes(enlng_bytes_create((size_t)n));
}

static inline EnlngVal enlng_builtin_bytes_from_text(EnlngVal text) {
  const char *s = enlng_need_text("bytes_from_text", text);
  size_t len = enlng_str_val_len(text);
  if (len > ENLNG_BYTES_MAX_CAP)
    enlng_throw("bytes_from_text: text exceeds the 256 MB size limit.");
  EnlngBytes *b = enlng_bytes_create(len);
  if (len > 0 && s)
    memcpy(b->data, s, len);
  return enlng_make_bytes(b);
}

static inline EnlngVal enlng_builtin_bytes_to_text(EnlngVal buf) {
  EnlngBytes *b = enlng_need_bytes("bytes_to_text", buf);
  return enlng_make_string_len((const char *)b->data, b->len);
}

static inline EnlngVal enlng_builtin_bytes_len(EnlngVal buf) {
  EnlngBytes *b = enlng_need_bytes("bytes_len", buf);
  return enlng_make_int((int64_t)b->len);
}

static inline EnlngVal enlng_builtin_bytes_get(EnlngVal buf, EnlngVal idx_val) {
  EnlngBytes *b = enlng_need_bytes("bytes_get", buf);
  int64_t idx = enlng_need_whole("bytes_get", idx_val);
  if (idx < 0 || (uint64_t)idx >= (uint64_t)b->len)
    enlng_throw("bytes_get: index out of range.");
  return enlng_make_int((int64_t)b->data[idx]);
}

static inline EnlngVal enlng_builtin_bytes_set(EnlngVal buf, EnlngVal idx_val,
                                               EnlngVal byte_val) {
  EnlngBytes *b = enlng_need_bytes("bytes_set", buf);
  if (b->frozen)
    enlng_frozen_refuse();
  int64_t idx = enlng_need_whole("bytes_set", idx_val);
  if (idx < 0 || (uint64_t)idx >= (uint64_t)b->len)
    enlng_throw("bytes_set: index out of range.");
  int64_t v = enlng_need_whole("bytes_set", byte_val);
  if (v < 0 || v > 255)
    enlng_throw("bytes_set: byte value must be a whole number from 0 to 255.");
  b->data[idx] = (uint8_t)v;
  return buf;
}

static inline EnlngVal enlng_builtin_bytes_slice(EnlngVal buf, EnlngVal start_val,
                                                 EnlngVal end_val) {
  EnlngBytes *b = enlng_need_bytes("bytes_slice", buf);
  int64_t start = enlng_need_whole("bytes_slice", start_val);
  int64_t end = enlng_need_whole("bytes_slice", end_val);
  if (start < 0 || end < start || (uint64_t)end > (uint64_t)b->len)
    enlng_throw("bytes_slice: slice bounds out of range.");
  size_t n = (size_t)(end - start);
  EnlngBytes *out = enlng_bytes_create(n);
  if (n > 0 && b->data)
    memcpy(out->data, b->data + start, n);
  return enlng_make_bytes(out);
}

static inline EnlngVal enlng_builtin_bytes_concat(EnlngVal a_val, EnlngVal b_val) {
  EnlngBytes *a = enlng_need_bytes("bytes_concat", a_val);
  EnlngBytes *b = enlng_need_bytes("bytes_concat", b_val);
  if (a->len > ENLNG_BYTES_MAX_CAP || b->len > ENLNG_BYTES_MAX_CAP - a->len)
    enlng_throw("bytes_concat: combined length exceeds the 256 MB size limit.");
  size_t total = a->len + b->len;
  EnlngBytes *out = enlng_bytes_create(total);
  if (a->len > 0 && a->data)
    memcpy(out->data, a->data, a->len);
  if (b->len > 0 && b->data)
    memcpy(out->data + a->len, b->data, b->len);
  return enlng_make_bytes(out);
}

static inline EnlngVal enlng_builtin_bytes_read_file(EnlngVal path) {
  char msg[300];
  const char *p = enlng_need_text("bytes_read_file", path);
  FILE *f = fopen(p, "rb");
  if (!f) {
    snprintf(msg, sizeof(msg), "Could not open the file '%s'.", p);
    enlng_throw(msg);
  }
  if (fseek(f, 0, SEEK_END) == 0) {
    long sz = ftell(f);
    if (sz >= 0 && fseek(f, 0, SEEK_SET) == 0) {
      if ((uint64_t)sz > (uint64_t)ENLNG_BYTES_MAX_CAP) {
        fclose(f);
        enlng_throw("bytes_read_file: file exceeds the 256 MB size limit.");
      }
      size_t want = (size_t)sz;
      EnlngBytes *out = enlng_bytes_create(want);
      size_t got = 0;
      while (got < want) {
        size_t n = fread(out->data + got, 1, want - got, f);
        if (n == 0)
          break;
        got += n;
      }
      if (ferror(f)) {
        fclose(f);
        enlng_throw("bytes_read_file: error reading file.");
      }
      out->len = got;
      fclose(f);
      return enlng_make_bytes(out);
    }
  }
  rewind(f);
  size_t cap = 0, len = 0;
  uint8_t *buf = NULL;
  uint8_t chunk[4096];
  size_t n;
  while ((n = fread(chunk, 1, sizeof(chunk), f)) > 0) {
    if (len > ENLNG_BYTES_MAX_CAP || n > ENLNG_BYTES_MAX_CAP - len) {
      free(buf);
      fclose(f);
      enlng_throw("bytes_read_file: file exceeds the 256 MB size limit.");
    }
    if (len + n > cap) {
      size_t ncap = cap ? cap * 2 : 4096;
      if (ncap < len + n)
        ncap = len + n;
      if (ncap > ENLNG_BYTES_MAX_CAP)
        ncap = ENLNG_BYTES_MAX_CAP;
      uint8_t *nb = (uint8_t *)realloc(buf, ncap);
      if (!nb) {
        free(buf);
        fclose(f);
        enlng_out_of_memory(ncap);
      }
      buf = nb;
      cap = ncap;
    }
    memcpy(buf + len, chunk, n);
    len += n;
  }
  if (ferror(f)) {
    free(buf);
    fclose(f);
    enlng_throw("bytes_read_file: error reading file.");
  }
  fclose(f);
  EnlngBytes *out = enlng_bytes_create(len);
  if (len > 0 && buf)
    memcpy(out->data, buf, len);
  free(buf);
  return enlng_make_bytes(out);
}

static inline EnlngVal enlng_builtin_bytes_write_file(EnlngVal buf_val,
                                                      EnlngVal path_val) {
  char msg[300];
  EnlngBytes *b = enlng_need_bytes("bytes_write_file", buf_val);
  const char *p = enlng_need_text("bytes_write_file", path_val);
  FILE *f = fopen(p, "wb");
  if (!f) {
    snprintf(msg, sizeof(msg), "Could not write the file '%s'.", p);
    enlng_throw(msg);
  }
  if (b->len > 0 && b->data) {
    size_t written = 0;
    while (written < b->len) {
      size_t n = fwrite(b->data + written, 1, b->len - written, f);
      if (n == 0) {
        fclose(f);
        enlng_throw("bytes_write_file: write error.");
      }
      written += n;
    }
  }
  if (fclose(f) != 0)
    enlng_throw("bytes_write_file: close error.");
  return enlng_make_bool(true);
}

static inline EnlngVal enlng_builtin_bytes_to_hex(EnlngVal buf) {
  static const char hex[] = "0123456789abcdef";
  EnlngBytes *b = enlng_need_bytes("bytes_to_hex", buf);
  if (b->len == 0)
    return enlng_make_string("");
  EnlngVal out = enlng_alloc_string(b->len * 2u);
  for (size_t i = 0; i < b->len; i++) {
    uint8_t byte = b->data[i];
    out.as.s[i * 2u] = hex[(byte >> 4) & 0x0Fu];
    out.as.s[i * 2u + 1u] = hex[byte & 0x0Fu];
  }
  return out;
}

static inline int enlng_hex_nibble(unsigned char c) {
  if (c >= '0' && c <= '9') return (int)(c - '0');
  if (c >= 'a' && c <= 'f') return (int)(c - 'a' + 10);
  if (c >= 'A' && c <= 'F') return (int)(c - 'A' + 10);
  return -1;
}

static inline EnlngVal enlng_builtin_bytes_from_hex(EnlngVal text) {
  const char *s = enlng_need_text("bytes_from_hex", text);
  size_t slen = enlng_str_val_len(text);
  if (slen == 0)
    return enlng_make_bytes(enlng_bytes_create(0));
  if (strlen(s) != slen || (slen & 1u) != 0)
    enlng_throw("bytes_from_hex: hex text must have an even number of characters.");
  size_t out_len = slen / 2u;
  if (out_len > ENLNG_BYTES_MAX_CAP)
    enlng_throw("bytes_from_hex: decoded length exceeds 256 MB limit.");
  for (size_t i = 0; i < slen; i++) {
    if (enlng_hex_nibble((unsigned char)s[i]) < 0)
      enlng_throw("bytes_from_hex: invalid hex character.");
  }
  EnlngBytes *out = enlng_bytes_create(out_len);
  for (size_t i = 0; i < out_len; i++) {
    int hi = enlng_hex_nibble((unsigned char)s[i * 2u]);
    int lo = enlng_hex_nibble((unsigned char)s[i * 2u + 1u]);
    out->data[i] = (uint8_t)((hi << 4) | lo);
  }
  return enlng_make_bytes(out);
}

static inline EnlngVal enlng_builtin_bytes_to_base64(EnlngVal buf) {
  static const char tb[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  EnlngBytes *b = enlng_need_bytes("bytes_to_base64", buf);
  if (b->len == 0)
    return enlng_make_string("");
  size_t out_len = ((b->len + 2u) / 3u) * 4u;
  EnlngVal out = enlng_alloc_string(out_len);
  size_t o = 0;
  for (size_t i = 0; i < b->len; i += 3u) {
    uint32_t v = (uint32_t)b->data[i] << 16;
    if (i + 1u < b->len) v |= (uint32_t)b->data[i + 1u] << 8;
    if (i + 2u < b->len) v |= (uint32_t)b->data[i + 2u];
    out.as.s[o++] = tb[(v >> 18) & 63u];
    out.as.s[o++] = tb[(v >> 12) & 63u];
    out.as.s[o++] = (i + 1u < b->len) ? tb[(v >> 6) & 63u] : '=';
    out.as.s[o++] = (i + 2u < b->len) ? tb[v & 63u] : '=';
  }
  return out;
}

static inline int enlng_b64_val(unsigned char c) {
  if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
  if (c >= 'a' && c <= 'z') return (int)(c - 'a' + 26);
  if (c >= '0' && c <= '9') return (int)(c - '0' + 52);
  if (c == '+') return 62;
  if (c == '/') return 63;
  return -1;
}

static inline EnlngVal enlng_builtin_bytes_from_base64(EnlngVal text) {
  const char *s = enlng_need_text("bytes_from_base64", text);
  size_t n = enlng_str_val_len(text);
  if (n == 0)
    return enlng_make_bytes(enlng_bytes_create(0));
  if (strlen(s) != n || (n % 4u) != 0)
    enlng_throw("bytes_from_base64: invalid base64 length.");
  size_t pad = 0;
  if (s[n - 1u] == '=') {
    pad++;
    if (s[n - 2u] == '=')
      pad++;
  }
  size_t out_len = (n / 4u) * 3u - pad;
  if (out_len > ENLNG_BYTES_MAX_CAP)
    enlng_throw("bytes_from_base64: decoded length exceeds 256 MB limit.");
  for (size_t i = 0; i < n; i += 4u) {
    int v0 = enlng_b64_val((unsigned char)s[i]);
    int v1 = enlng_b64_val((unsigned char)s[i + 1u]);
    if (v0 < 0 || v1 < 0)
      enlng_throw("bytes_from_base64: invalid base64 character.");
    unsigned char c2 = (unsigned char)s[i + 2u];
    unsigned char c3 = (unsigned char)s[i + 3u];
    if (c2 == '=') {
      if (c3 != '=' || i + 4u != n)
        enlng_throw("bytes_from_base64: invalid base64 padding.");
    } else {
      if (enlng_b64_val(c2) < 0)
        enlng_throw("bytes_from_base64: invalid base64 character.");
      if (c3 == '=') {
        if (i + 4u != n)
          enlng_throw("bytes_from_base64: invalid base64 padding.");
      } else if (enlng_b64_val(c3) < 0) {
        enlng_throw("bytes_from_base64: invalid base64 character.");
      }
    }
  }
  EnlngBytes *out = enlng_bytes_create(out_len);
  size_t o = 0;
  for (size_t i = 0; i < n; i += 4u) {
    uint32_t v0 = (uint32_t)enlng_b64_val((unsigned char)s[i]);
    uint32_t v1 = (uint32_t)enlng_b64_val((unsigned char)s[i + 1u]);
    unsigned char c2 = (unsigned char)s[i + 2u];
    unsigned char c3 = (unsigned char)s[i + 3u];
    uint32_t v2 = (c2 == '=') ? 0u : (uint32_t)enlng_b64_val(c2);
    uint32_t v3 = (c3 == '=') ? 0u : (uint32_t)enlng_b64_val(c3);
    uint32_t acc = (v0 << 18) | (v1 << 12) | (v2 << 6) | v3;
    out->data[o++] = (uint8_t)((acc >> 16) & 0xFFu);
    if (c2 != '=')
      out->data[o++] = (uint8_t)((acc >> 8) & 0xFFu);
    if (c3 != '=')
      out->data[o++] = (uint8_t)(acc & 0xFFu);
  }
  return enlng_make_bytes(out);
}

/* --- Network ----------------------------------------------------------- */
#if defined(__EMSCRIPTEN__)
static inline int64_t enlng_net_unavailable(void) {
  enlng_throw("Network connections are not available in the browser version.");
  return -1;
}
#define ENLNG_NET_OK() enlng_net_unavailable()
typedef int64_t enlng_sock_t;
#define ENLNG_BAD_SOCK (-1)
#define enlng_sk_socket(a, b, c) ((enlng_sock_t)-1)
#define enlng_sk_bind(s, a, l) (-1)
#define enlng_sk_listen(s, n) (-1)
#define enlng_sk_accept(s) ((enlng_sock_t)-1)
#define enlng_sk_connect(s, a, l) (-1)
#define enlng_sk_send(s, b, n) (-1)
#define enlng_sk_recv(s, b, n) (-1)
#define enlng_sk_close(s) (0)
#define enlng_sk_reuse(s) ((void)0)
#define enlng_sk_htons(p) (p)
struct sockaddr_in { int sin_family; int sin_port; struct { uint32_t s_addr; } sin_addr; };
#define AF_INET 2
#define SOCK_STREAM 1
#define INADDR_ANY 0
#elif defined(_WIN32)
/* Windows: ws2_32.dll is loaded when the first connection is made, so no
   program needs an extra library to build. */
typedef SOCKET enlng_sock_t;
#define ENLNG_BAD_SOCK INVALID_SOCKET
#define ENLNG_AF_UNSPEC 0
#define ENLNG_AF_INET 2
#define ENLNG_AF_INET6 23
#define ENLNG_SOCK_STREAM 1
#define ENLNG_SOCK_DGRAM 2
#define ENLNG_SO_RCVTIMEO 0x1006
#define ENLNG_SO_SNDTIMEO 0x1005
#define ENLNG_POLLERR 0x0001
#define ENLNG_POLLHUP 0x0002
#define ENLNG_POLLNVAL 0x0004
#define ENLNG_POLLRDNORM 0x0100
#define ENLNG_POLLRDBAND 0x0200
#define ENLNG_POLLIN (ENLNG_POLLRDNORM | ENLNG_POLLRDBAND)
#define ENLNG_WSAEWOULDBLOCK 10035
#define ENLNG_WSAECONNRESET 10054
#define ENLNG_WSAETIMEDOUT 10060

typedef struct EnlngAddrInfo {
  int ai_flags;
  int ai_family;
  int ai_socktype;
  int ai_protocol;
  size_t ai_addrlen;
  char *ai_canonname;
  struct sockaddr *ai_addr;
  struct EnlngAddrInfo *ai_next;
} EnlngAddrInfo;

typedef struct EnlngWSAPollFd {
  SOCKET fd;
  short events;
  short revents;
} EnlngWSAPollFd;

typedef struct EnlngSockAddrStorage {
  short ss_family;
  char __pad[126];
} EnlngSockAddrStorage;

typedef struct EnlngSockAddrIn6 {
  short sin6_family;
  uint16_t sin6_port;
  uint32_t sin6_flowinfo;
  uint8_t sin6_addr[16];
  uint32_t sin6_scope_id;
} EnlngSockAddrIn6;

static struct {
  int ready;
  int(WINAPI *startup)(WORD, void *);
  SOCKET(WINAPI *socket_)(int, int, int);
  int(WINAPI *bind_)(SOCKET, const struct sockaddr *, int);
  int(WINAPI *listen_)(SOCKET, int);
  SOCKET(WINAPI *accept_)(SOCKET, struct sockaddr *, int *);
  int(WINAPI *connect_)(SOCKET, const struct sockaddr *, int);
  int(WINAPI *send_)(SOCKET, const char *, int, int);
  int(WINAPI *recv_)(SOCKET, char *, int, int);
  int(WINAPI *sendto_)(SOCKET, const char *, int, int, const struct sockaddr *, int);
  int(WINAPI *recvfrom_)(SOCKET, char *, int, int, struct sockaddr *, int *);
  int(WINAPI *close_)(SOCKET);
  int(WINAPI *setopt_)(SOCKET, int, int, const char *, int);
  struct hostent *(WINAPI *host_)(const char *);
  int(WINAPI *getaddrinfo_)(const char *, const char *, const EnlngAddrInfo *,
                            EnlngAddrInfo **);
  void(WINAPI *freeaddrinfo_)(EnlngAddrInfo *);
  int(WINAPI *poll_)(EnlngWSAPollFd *, ULONG, int);
  int(WINAPI *select_)(int, fd_set *, fd_set *, fd_set *, const struct timeval *);
  const char *(WINAPI *inet_ntop_)(int, const void *, char *, size_t);
  int(WINAPI *last_err_)(void);
} enlng_ws;

static inline int64_t enlng_net_ready(void) {
  if (enlng_ws.ready)
    return 0;
  HMODULE h = LoadLibraryA("ws2_32.dll");
  if (!h)
    enlng_throw("Could not load the network library (ws2_32.dll).");
#define ENLNG_WS_LOAD(field, name)                                            \
  do {                                                                        \
    union { FARPROC fp; void *p; } u_;                                        \
    u_.fp = GetProcAddress(h, name);                                          \
    *(void **)&enlng_ws.field = u_.p;                                         \
  } while (0)
  ENLNG_WS_LOAD(startup, "WSAStartup");
  ENLNG_WS_LOAD(socket_, "socket");
  ENLNG_WS_LOAD(bind_, "bind");
  ENLNG_WS_LOAD(listen_, "listen");
  ENLNG_WS_LOAD(accept_, "accept");
  ENLNG_WS_LOAD(connect_, "connect");
  ENLNG_WS_LOAD(send_, "send");
  ENLNG_WS_LOAD(recv_, "recv");
  ENLNG_WS_LOAD(sendto_, "sendto");
  ENLNG_WS_LOAD(recvfrom_, "recvfrom");
  ENLNG_WS_LOAD(close_, "closesocket");
  ENLNG_WS_LOAD(setopt_, "setsockopt");
  ENLNG_WS_LOAD(host_, "gethostbyname");
  ENLNG_WS_LOAD(getaddrinfo_, "getaddrinfo");
  ENLNG_WS_LOAD(freeaddrinfo_, "freeaddrinfo");
  ENLNG_WS_LOAD(poll_, "WSAPoll");
  ENLNG_WS_LOAD(select_, "select");
  ENLNG_WS_LOAD(inet_ntop_, "inet_ntop");
  ENLNG_WS_LOAD(last_err_, "WSAGetLastError");
#undef ENLNG_WS_LOAD
  char wsa[512];
  if (!enlng_ws.startup || enlng_ws.startup(MAKEWORD(2, 2), wsa) != 0)
    enlng_throw("Could not start the network library.");
  enlng_ws.ready = 1;
  return 0;
}
#define ENLNG_NET_OK() enlng_net_ready()
#define enlng_sk_socket(a, b, c) enlng_ws.socket_(a, b, c)
#define enlng_sk_bind(s, a, l) enlng_ws.bind_(s, a, l)
#define enlng_sk_listen(s, n) enlng_ws.listen_(s, n)
#define enlng_sk_accept(s) enlng_ws.accept_(s, NULL, NULL)
#define enlng_sk_connect(s, a, l) enlng_ws.connect_(s, a, l)
#define enlng_sk_send(s, b, n) enlng_ws.send_(s, b, (int)(n), 0)
#define enlng_sk_recv(s, b, n) enlng_ws.recv_(s, b, (int)(n), 0)
#define enlng_sk_close(s) enlng_ws.close_(s)
#define enlng_sk_reuse(s)                                                     \
  do {                                                                        \
    int one_ = 1;                                                             \
    enlng_ws.setopt_(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&one_, sizeof(one_)); \
  } while (0)
#define enlng_sk_htons(p) ((uint16_t)((((p) & 0xFF) << 8) | (((p) >> 8) & 0xFF)))
#define enlng_sk_ntohs(p) enlng_sk_htons(p)
#else
typedef int enlng_sock_t;
#define ENLNG_BAD_SOCK (-1)
#define ENLNG_NET_OK() 0
#define enlng_sk_socket(a, b, c) socket(a, b, c)
#define enlng_sk_bind(s, a, l) bind(s, a, l)
#define enlng_sk_listen(s, n) listen(s, n)
#define enlng_sk_accept(s) accept(s, NULL, NULL)
#define enlng_sk_connect(s, a, l) connect(s, a, l)
#define enlng_sk_send(s, b, n) send(s, b, n, 0)
#define enlng_sk_recv(s, b, n) recv(s, b, n, 0)
#define enlng_sk_close(s) close(s)
#define enlng_sk_reuse(s)                                                     \
  do {                                                                        \
    int one_ = 1;                                                             \
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one_, sizeof(one_));             \
  } while (0)
#define enlng_sk_htons(p) htons(p)
#define enlng_sk_ntohs(p) ntohs(p)
#endif

static inline int enlng_need_port(EnlngVal port) {
  int64_t p = enlng_need_whole("port", port);
  if (p < 1 || p > 65535)
    enlng_throw("A port is a whole number from 1 to 65535.");
  return (int)p;
}

static inline enlng_sock_t enlng_need_conn(const char *what, EnlngVal c) {
  if (c.type != ENLNG_VAL_INT) {
    char msg[200];
    snprintf(msg, sizeof(msg), "'%s' needs a connection, but got %s.", what, enlng_kind(c));
    enlng_throw(msg);
  }
  return (enlng_sock_t)c.as.i;
}

/* listen on port 8080 */
static inline EnlngVal enlng_builtin_net_listen(EnlngVal port) {
  int p = enlng_need_port(port);
  ENLNG_NET_OK();
  enlng_sock_t s = enlng_sk_socket(AF_INET, SOCK_STREAM, 0);
  if (s == ENLNG_BAD_SOCK)
    enlng_throw("Could not open a network connection.");
  enlng_sk_reuse(s);
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = enlng_sk_htons(p);
  a.sin_addr.s_addr = INADDR_ANY;
  if (enlng_sk_bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 ||
      enlng_sk_listen(s, 128) != 0) {
    enlng_sk_close(s);
    char msg[200];
    snprintf(msg, sizeof(msg), "Could not listen on port %d. Another program may be using it.", p);
    enlng_throw(msg);
  }
  return enlng_make_int((int64_t)s);
}

/* accept from the server: waits for the next connection */
static inline EnlngVal enlng_builtin_net_accept(EnlngVal server) {
  enlng_sock_t s = enlng_need_conn("accept from", server);
  ENLNG_NET_OK();
  enlng_wait_begin();
  enlng_sock_t c = enlng_sk_accept(s);
  enlng_wait_end();
  if (c == ENLNG_BAD_SOCK)
    enlng_throw("Could not accept a connection.");
  return enlng_make_int((int64_t)c);
}

static inline int enlng_sock_set_timeout_ms(enlng_sock_t c, int64_t ms) {
  if (ms < 0)
    ms = 0;
#if defined(__EMSCRIPTEN__)
  (void)c;
  return -1;
#elif defined(_WIN32)
  DWORD tv = (ms > 0x7fffffffLL) ? 0x7fffffffu : (DWORD)ms;
  if (enlng_ws.setopt_(c, SOL_SOCKET, ENLNG_SO_RCVTIMEO, (const char *)&tv,
                       (int)sizeof(tv)) != 0 ||
      enlng_ws.setopt_(c, SOL_SOCKET, ENLNG_SO_SNDTIMEO, (const char *)&tv,
                       (int)sizeof(tv)) != 0) {
    return -1;
  }
  return 0;
#else
  struct timeval tv;
  tv.tv_sec = (long)(ms / 1000);
  tv.tv_usec = (long)((ms % 1000) * 1000);
  if (setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv)) != 0 ||
      setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv)) != 0) {
    return -1;
  }
  return 0;
#endif
}

static inline enlng_sock_t enlng_connect_tcp_host_port(const char *host, int p,
                                                       int *dns_failed) {
  char port_str[16];
  snprintf(port_str, sizeof(port_str), "%d", p);
  *dns_failed = 0;
#if defined(__EMSCRIPTEN__)
  (void)host;
  return ENLNG_BAD_SOCK;
#elif defined(_WIN32)
  if (enlng_ws.getaddrinfo_ && enlng_ws.freeaddrinfo_) {
    EnlngAddrInfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = ENLNG_AF_UNSPEC;
    hints.ai_socktype = ENLNG_SOCK_STREAM;
    EnlngAddrInfo *res = NULL;
    if (enlng_ws.getaddrinfo_(host, port_str, &hints, &res) != 0 || !res) {
      *dns_failed = 1;
      return ENLNG_BAD_SOCK;
    }
    enlng_sock_t s = ENLNG_BAD_SOCK;
    for (EnlngAddrInfo *ai = res; ai; ai = ai->ai_next) {
      s = enlng_sk_socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
      if (s == ENLNG_BAD_SOCK)
        continue;
      enlng_wait_begin();
      int rc = enlng_sk_connect(s, ai->ai_addr, (int)ai->ai_addrlen);
      enlng_wait_end();
      if (rc == 0)
        break;
      enlng_sk_close(s);
      s = ENLNG_BAD_SOCK;
    }
    enlng_ws.freeaddrinfo_(res);
    return s;
  }
  struct hostent *he = enlng_ws.host_ ? enlng_ws.host_(host) : NULL;
  if (!he || !he->h_addr_list || !he->h_addr_list[0]) {
    *dns_failed = 1;
    return ENLNG_BAD_SOCK;
  }
  enlng_sock_t s = enlng_sk_socket(AF_INET, SOCK_STREAM, 0);
  if (s == ENLNG_BAD_SOCK)
    return ENLNG_BAD_SOCK;
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = enlng_sk_htons(p);
  memcpy(&a.sin_addr, he->h_addr_list[0], 4);
  enlng_wait_begin();
  int rc = enlng_sk_connect(s, (struct sockaddr *)&a, sizeof(a));
  enlng_wait_end();
  if (rc != 0) {
    enlng_sk_close(s);
    return ENLNG_BAD_SOCK;
  }
  return s;
#else
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
    *dns_failed = 1;
    return ENLNG_BAD_SOCK;
  }
  enlng_sock_t s = ENLNG_BAD_SOCK;
  for (struct addrinfo *ai = res; ai; ai = ai->ai_next) {
    s = enlng_sk_socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
    if (s == ENLNG_BAD_SOCK)
      continue;
    enlng_wait_begin();
    int rc = enlng_sk_connect(s, ai->ai_addr, ai->ai_addrlen);
    enlng_wait_end();
    if (rc == 0)
      break;
    enlng_sk_close(s);
    s = ENLNG_BAD_SOCK;
  }
  freeaddrinfo(res);
  return s;
#endif
}

/* connect to "example.com" at port 80 */
static inline EnlngVal enlng_builtin_net_connect(EnlngVal host, EnlngVal port) {
  int p = enlng_need_port(port);
  if (host.type != ENLNG_VAL_STRING || !host.as.s)
    enlng_throw("'connect to' needs the name of a computer as text.");
  ENLNG_NET_OK();
  int dns_failed = 0;
  enlng_sock_t s = enlng_connect_tcp_host_port(host.as.s, p, &dns_failed);
  if (s == ENLNG_BAD_SOCK) {
    char msg[300];
    if (dns_failed)
      snprintf(msg, sizeof(msg), "Could not find the computer '%s'.", host.as.s);
    else
      snprintf(msg, sizeof(msg), "Could not connect to '%s' at port %d.", host.as.s, p);
    enlng_throw(msg);
  }
  return enlng_make_int((int64_t)s);
}

/* send "hello" to the client */
static inline EnlngVal enlng_builtin_net_send(EnlngVal text, EnlngVal conn) {
  enlng_sock_t c = enlng_need_conn("send ... to", conn);
  EnlngVal t = enlng_builtin_to_text(text);
  const char *s = t.as.s ? t.as.s : "";
  size_t left = strlen(s);
  while (left > 0) {
    int n = (int)enlng_sk_send(c, s, left);
    if (n <= 0)
      enlng_throw("Could not send: the connection is closed.");
    s += n;
    left -= (size_t)n;
  }
  return enlng_make_null();
}

/* receive from the client: the text that has arrived, or "" when it closed */
static inline EnlngVal enlng_builtin_net_receive(EnlngVal conn) {
  enlng_sock_t c = enlng_need_conn("receive from", conn);
  char buf[65536];
  enlng_wait_begin();
  int n = (int)enlng_sk_recv(c, buf, sizeof(buf) - 1);
  enlng_wait_end();
  if (n < 0)
    n = 0;
  buf[n] = '\0';
  return enlng_make_string(buf);
}

/* close the client */
static inline EnlngVal enlng_builtin_net_close(EnlngVal conn) {
  enlng_sock_t c = enlng_need_conn("close", conn);
  ENLNG_NET_OK();
  enlng_sk_close(c);
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_net_set_timeout(EnlngVal conn,
                                                     EnlngVal timeout_val) {
  enlng_sock_t c = enlng_need_conn("net_set_timeout", conn);
  int64_t ms = enlng_need_whole("net_set_timeout", timeout_val);
  ENLNG_NET_OK();
  if (enlng_sock_set_timeout_ms(c, ms) != 0)
    enlng_throw("net_set_timeout: failed to set socket timeout.");
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_net_poll(EnlngVal conns_val,
                                              EnlngVal timeout_val) {
  EnlngList *conns = enlng_need_list("net_poll", conns_val);
  int64_t ms = enlng_need_whole("net_poll", timeout_val);
  ENLNG_NET_OK();
  int n = conns->count;
  if (n == 0)
    return enlng_make_list(enlng_list_create());
  if (ms < -1)
    ms = -1;

  enlng_sock_t *socks = (enlng_sock_t *)malloc(sizeof(enlng_sock_t) * (size_t)n);
  uint8_t *ready = (uint8_t *)calloc((size_t)n, 1);
  if (!socks || !ready) {
    free(socks);
    free(ready);
    enlng_out_of_memory(sizeof(enlng_sock_t) * (size_t)n);
  }
  for (int i = 0; i < n; i++) {
    if (conns->items[i].type != ENLNG_VAL_INT) {
      free(socks);
      free(ready);
      enlng_throw("net_poll: every item in conns_list must be a socket connection.");
    }
    socks[i] = (enlng_sock_t)conns->items[i].as.i;
  }

  int poll_err = 0;
#if defined(__EMSCRIPTEN__)
  free(socks);
  free(ready);
  enlng_net_unavailable();
  return enlng_make_null();
#elif defined(_WIN32)
  if (enlng_ws.poll_) {
    EnlngWSAPollFd *pfds =
        (EnlngWSAPollFd *)calloc((size_t)n, sizeof(EnlngWSAPollFd));
    if (!pfds) {
      free(socks);
      free(ready);
      enlng_out_of_memory(sizeof(EnlngWSAPollFd) * (size_t)n);
    }
    for (int i = 0; i < n; i++) {
      pfds[i].fd = socks[i];
      pfds[i].events = ENLNG_POLLRDNORM;
      pfds[i].revents = 0;
    }
    enlng_wait_begin();
    int pr = enlng_ws.poll_(pfds, (ULONG)n, ms > 0x7fffffffLL ? 0x7fffffff : (int)ms);
    enlng_wait_end();
    if (pr < 0) {
      poll_err = 1;
    } else if (pr > 0) {
      for (int i = 0; i < n; i++) {
        if (pfds[i].revents &
            (ENLNG_POLLIN | ENLNG_POLLERR | ENLNG_POLLHUP | ENLNG_POLLNVAL)) {
          ready[i] = 1;
        }
      }
    }
    free(pfds);
  } else if (enlng_ws.select_) {
    int limit = n < (int)FD_SETSIZE ? n : (int)FD_SETSIZE;
    fd_set rd;
    FD_ZERO(&rd);
    for (int i = 0; i < limit; i++) {
      if (socks[i] != ENLNG_BAD_SOCK && rd.fd_count < (unsigned int)FD_SETSIZE)
        rd.fd_array[rd.fd_count++] = socks[i];
    }
    struct timeval tv;
    struct timeval *ptv = NULL;
    if (ms >= 0) {
      tv.tv_sec = (long)(ms / 1000);
      tv.tv_usec = (long)((ms % 1000) * 1000);
      ptv = &tv;
    }
    enlng_wait_begin();
    int sr = enlng_ws.select_(0, &rd, NULL, NULL, ptv);
    enlng_wait_end();
    if (sr < 0) {
      poll_err = 1;
    } else if (sr > 0) {
      for (int i = 0; i < limit; i++) {
        if (socks[i] != ENLNG_BAD_SOCK) {
          for (unsigned int k = 0; k < rd.fd_count; k++) {
            if (rd.fd_array[k] == socks[i]) {
              ready[i] = 1;
              break;
            }
          }
        }
      }
    }
  } else {
    poll_err = 1;
  }
#else
  struct pollfd *pfds = (struct pollfd *)calloc((size_t)n, sizeof(struct pollfd));
  if (!pfds) {
    free(socks);
    free(ready);
    enlng_out_of_memory(sizeof(struct pollfd) * (size_t)n);
  }
  for (int i = 0; i < n; i++) {
    pfds[i].fd = (int)socks[i];
    pfds[i].events = POLLIN;
    pfds[i].revents = 0;
  }
  enlng_wait_begin();
  int pr;
  do {
    pr = poll(pfds, (nfds_t)n, ms > 0x7fffffffLL ? 0x7fffffff : (int)ms);
  } while (pr < 0 && errno == EINTR);
  enlng_wait_end();
  if (pr < 0) {
    poll_err = 1;
  } else if (pr > 0) {
    for (int i = 0; i < n; i++) {
      if (pfds[i].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL))
        ready[i] = 1;
    }
  }
  free(pfds);
#endif
  if (poll_err) {
    free(socks);
    free(ready);
    enlng_throw("net_poll: failed polling sockets.");
  }
  EnlngList *out = enlng_list_create();
  for (int i = 0; i < n; i++) {
    if (ready[i])
      enlng_list_push(out, enlng_make_int((int64_t)socks[i]));
  }
  free(socks);
  free(ready);
  return enlng_make_list(out);
}

static inline EnlngVal enlng_builtin_udp_open(EnlngVal port_val) {
  int64_t p = enlng_need_whole("udp_open", port_val);
  if (p < 0 || p > 65535)
    enlng_throw("udp_open: port must be a whole number from 0 to 65535.");
  ENLNG_NET_OK();
#if defined(__EMSCRIPTEN__)
  return enlng_make_null();
#else
#ifdef _WIN32
  enlng_sock_t s = enlng_sk_socket(AF_INET, ENLNG_SOCK_DGRAM, 0);
#else
  enlng_sock_t s = enlng_sk_socket(AF_INET, SOCK_DGRAM, 0);
#endif
  if (s == ENLNG_BAD_SOCK)
    enlng_throw("udp_open: could not open UDP socket.");
  enlng_sk_reuse(s);
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = enlng_sk_htons((int)p);
  a.sin_addr.s_addr = INADDR_ANY;
  if (enlng_sk_bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
    enlng_sk_close(s);
    char msg[200];
    snprintf(msg, sizeof(msg), "udp_open: could not bind UDP port %d.", (int)p);
    enlng_throw(msg);
  }
  return enlng_make_int((int64_t)s);
#endif
}

static inline EnlngVal enlng_builtin_udp_send(EnlngVal sock_val, EnlngVal host_val,
                                              EnlngVal port_val, EnlngVal data_val) {
  enlng_sock_t s = enlng_need_conn("udp_send", sock_val);
  const char *host = enlng_need_text("udp_send", host_val);
  int p = enlng_need_port(port_val);
  const uint8_t *payload = NULL;
  size_t plen = 0;
  enlng_as_byte_slice("udp_send", data_val, &payload, &plen);
  ENLNG_NET_OK();
#if defined(__EMSCRIPTEN__)
  (void)s; (void)host; (void)p; (void)payload; (void)plen;
  return enlng_make_null();
#else
  char port_str[16];
  snprintf(port_str, sizeof(port_str), "%d", p);
  const char *send_ptr = (plen > 0 && payload) ? (const char *)payload : "";
  int sent = -1;
#ifdef _WIN32
  if (enlng_ws.getaddrinfo_ && enlng_ws.freeaddrinfo_ && enlng_ws.sendto_) {
    EnlngAddrInfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = ENLNG_AF_UNSPEC;
    hints.ai_socktype = ENLNG_SOCK_DGRAM;
    EnlngAddrInfo *res = NULL;
    if (enlng_ws.getaddrinfo_(host, port_str, &hints, &res) != 0 || !res) {
      char msg[300];
      snprintf(msg, sizeof(msg), "udp_send: could not resolve '%s'.", host);
      enlng_throw(msg);
    }
    sent = enlng_ws.sendto_(s, send_ptr, (int)plen, 0, res->ai_addr,
                            (int)res->ai_addrlen);
    enlng_ws.freeaddrinfo_(res);
  } else if (enlng_ws.host_ && enlng_ws.sendto_) {
    struct hostent *he = enlng_ws.host_(host);
    if (!he || !he->h_addr_list || !he->h_addr_list[0])
      enlng_throw("udp_send: could not resolve host.");
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = enlng_sk_htons(p);
    memcpy(&a.sin_addr, he->h_addr_list[0], 4);
    sent = enlng_ws.sendto_(s, send_ptr, (int)plen, 0,
                            (struct sockaddr *)&a, sizeof(a));
  }
#else
  struct addrinfo hints, *res = NULL;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_DGRAM;
  if (getaddrinfo(host, port_str, &hints, &res) != 0 || !res) {
    char msg[300];
    snprintf(msg, sizeof(msg), "udp_send: could not resolve '%s'.", host);
    enlng_throw(msg);
  }
  ssize_t r;
  do {
    r = sendto(s, send_ptr, plen, 0, res->ai_addr, res->ai_addrlen);
  } while (r < 0 && errno == EINTR);
  sent = (int)r;
  freeaddrinfo(res);
#endif
  if (sent < 0)
    enlng_throw("udp_send: sendto failed.");
  return enlng_make_int((int64_t)sent);
#endif
}

static inline EnlngVal enlng_builtin_udp_recv(EnlngVal sock_val, EnlngVal max_val) {
  enlng_sock_t s = enlng_need_conn("udp_recv", sock_val);
  int64_t maxb = enlng_need_whole("udp_recv", max_val);
  if (maxb < 1 || maxb > 65536)
    enlng_throw("udp_recv: max_bytes must be between 1 and 65536.");
  ENLNG_NET_OK();
#if defined(__EMSCRIPTEN__)
  (void)s;
  return enlng_make_null();
#else
  char *buf = (char *)malloc((size_t)maxb);
  if (!buf)
    enlng_out_of_memory((size_t)maxb);
#ifdef _WIN32
  EnlngSockAddrStorage peer;
  memset(&peer, 0, sizeof(peer));
  int peer_len = (int)sizeof(peer);
  enlng_wait_begin();
  int n = enlng_ws.recvfrom_
              ? enlng_ws.recvfrom_(s, buf, (int)maxb, 0,
                                   (struct sockaddr *)&peer, &peer_len)
              : -1;
  int werr = (n < 0 && enlng_ws.last_err_) ? enlng_ws.last_err_() : 0;
  enlng_wait_end();
  if (n < 0) {
    free(buf);
    if (werr == ENLNG_WSAEWOULDBLOCK || werr == ENLNG_WSAETIMEDOUT ||
        werr == ENLNG_WSAECONNRESET) {
      EnlngVal m = enlng_make_map(enlng_map_create());
      enlng_map_set(m, "data", enlng_make_string(""));
      enlng_map_set(m, "host", enlng_make_string(""));
      enlng_map_set(m, "port", enlng_make_int(0));
      return m;
    }
    enlng_throw("udp_recv: recvfrom failed.");
  }
  char ipbuf[64] = "";
  int peer_port = 0;
  if (peer.ss_family == AF_INET) {
    const struct sockaddr_in *sa4 = (const struct sockaddr_in *)&peer;
    peer_port = (int)enlng_sk_ntohs(sa4->sin_port);
    if (enlng_ws.inet_ntop_) {
      enlng_ws.inet_ntop_(AF_INET, &sa4->sin_addr, ipbuf, sizeof(ipbuf));
    } else {
      const uint8_t *b = (const uint8_t *)&sa4->sin_addr;
      snprintf(ipbuf, sizeof(ipbuf), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
    }
  } else if (peer.ss_family == ENLNG_AF_INET6) {
    const EnlngSockAddrIn6 *sa6 = (const EnlngSockAddrIn6 *)&peer;
    peer_port = (int)enlng_sk_ntohs(sa6->sin6_port);
    if (enlng_ws.inet_ntop_) {
      enlng_ws.inet_ntop_(ENLNG_AF_INET6, sa6->sin6_addr, ipbuf, sizeof(ipbuf));
    } else {
      const uint8_t *b = sa6->sin6_addr;
      snprintf(ipbuf, sizeof(ipbuf), "%x:%x:%x:%x:%x:%x:%x:%x",
               (b[0] << 8) | b[1], (b[2] << 8) | b[3],
               (b[4] << 8) | b[5], (b[6] << 8) | b[7],
               (b[8] << 8) | b[9], (b[10] << 8) | b[11],
               (b[12] << 8) | b[13], (b[14] << 8) | b[15]);
    }
  }
#else
  struct sockaddr_storage peer;
  memset(&peer, 0, sizeof(peer));
  socklen_t peer_len = sizeof(peer);
  enlng_wait_begin();
  ssize_t nr;
  do {
    nr = recvfrom(s, buf, (size_t)maxb, 0, (struct sockaddr *)&peer, &peer_len);
  } while (nr < 0 && errno == EINTR);
  int perr = errno;
  enlng_wait_end();
  if (nr < 0) {
    free(buf);
    if (perr == EAGAIN || perr == EWOULDBLOCK) {
      EnlngVal m = enlng_make_map(enlng_map_create());
      enlng_map_set(m, "data", enlng_make_string(""));
      enlng_map_set(m, "host", enlng_make_string(""));
      enlng_map_set(m, "port", enlng_make_int(0));
      return m;
    }
    enlng_throw("udp_recv: recvfrom failed.");
  }
  size_t n = (size_t)nr;
  char ipbuf[64] = "";
  int peer_port = 0;
  if (peer.ss_family == AF_INET) {
    const struct sockaddr_in *sa4 = (const struct sockaddr_in *)&peer;
    peer_port = (int)ntohs(sa4->sin_port);
    inet_ntop(AF_INET, &sa4->sin_addr, ipbuf, sizeof(ipbuf));
  } else if (peer.ss_family == AF_INET6) {
    const struct sockaddr_in6 *sa6 = (const struct sockaddr_in6 *)&peer;
    peer_port = (int)ntohs(sa6->sin6_port);
    inet_ntop(AF_INET6, &sa6->sin6_addr, ipbuf, sizeof(ipbuf));
  }
#endif
  enlng_gc_hold++;
  EnlngVal data_str = enlng_make_string_len(buf, (size_t)n);
  free(buf);
  EnlngVal host_str = enlng_make_string(ipbuf);
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "data", data_str);
  enlng_map_set(m, "host", host_str);
  enlng_map_set(m, "port", enlng_make_int((int64_t)peer_port));
  enlng_gc_hold--;
  return m;
#endif
}

static inline EnlngVal enlng_builtin_udp_close(EnlngVal sock_val) {
  enlng_sock_t s = enlng_need_conn("udp_close", sock_val);
  ENLNG_NET_OK();
  enlng_sk_close(s);
  return enlng_make_null();
}

/* --- HTTP/1.1 & HTTPS client: http_request(method, url, headers_map, body, timeout_ms) --- */
#define ENLNG_HTTP_MAX_CAP ((size_t)64u * 1024u * 1024u)

static inline int enlng_ci_eq(const char *a, const char *b) {
  while (*a && *b) {
    if (tolower((unsigned char)*a) != tolower((unsigned char)*b))
      return 0;
    a++;
    b++;
  }
  return *a == '\0' && *b == '\0';
}

static inline int enlng_ci_contains(const char *hay, const char *needle) {
  size_t nl = strlen(needle);
  if (nl == 0)
    return 1;
  for (const char *p = hay; *p; p++) {
    size_t i = 0;
    while (i < nl && p[i] &&
           tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
      i++;
    }
    if (i == nl)
      return 1;
  }
  return 0;
}

static inline int enlng_http_parse_url(const char *url, bool *is_https,
                                       char *host, size_t host_sz,
                                       bool *is_ipv6, int *port,
                                       char *path, size_t path_sz) {
  const char *p = url;
  if (strncmp(p, "http://", 7) == 0) {
    *is_https = false;
    p += 7;
    *port = 80;
  } else if (strncmp(p, "https://", 8) == 0) {
    *is_https = true;
    p += 8;
    *port = 443;
  } else {
    return -1;
  }
  *is_ipv6 = false;
  const char *auth_end = p;
  while (*auth_end && *auth_end != '/' && *auth_end != '?' && *auth_end != '#')
    auth_end++;
  if (auth_end == p)
    return -1;
  if (*p == '[') {
    const char *rb = (const char *)memchr(p + 1, ']', (size_t)(auth_end - (p + 1)));
    if (!rb || rb == p + 1)
      return -1;
    size_t hlen = (size_t)(rb - (p + 1));
    if (hlen >= host_sz)
      return -1;
    memcpy(host, p + 1, hlen);
    host[hlen] = '\0';
    *is_ipv6 = true;
    if (rb + 1 < auth_end) {
      if (rb[1] != ':' || rb + 2 >= auth_end)
        return -1;
      long pv = 0;
      for (const char *q = rb + 2; q < auth_end; q++) {
        if (!isdigit((unsigned char)*q))
          return -1;
        pv = pv * 10 + (*q - '0');
        if (pv > 65535)
          return -1;
      }
      if (pv < 1)
        return -1;
      *port = (int)pv;
    }
  } else {
    const char *colon = (const char *)memchr(p, ':', (size_t)(auth_end - p));
    const char *hend = colon ? colon : auth_end;
    size_t hlen = (size_t)(hend - p);
    if (hlen == 0 || hlen >= host_sz)
      return -1;
    memcpy(host, p, hlen);
    host[hlen] = '\0';
    if (colon) {
      if (colon + 1 >= auth_end)
        return -1;
      long pv = 0;
      for (const char *q = colon + 1; q < auth_end; q++) {
        if (!isdigit((unsigned char)*q))
          return -1;
        pv = pv * 10 + (*q - '0');
        if (pv > 65535)
          return -1;
      }
      if (pv < 1)
        return -1;
      *port = (int)pv;
    }
  }
  const char *frag = strchr(auth_end, '#');
  size_t plen = frag ? (size_t)(frag - auth_end) : strlen(auth_end);
  if (plen == 0) {
    if (path_sz < 2)
      return -1;
    strcpy(path, "/");
  } else if (auth_end[0] == '?') {
    if (plen + 2 > path_sz)
      return -1;
    path[0] = '/';
    memcpy(path + 1, auth_end, plen);
    path[plen + 1] = '\0';
  } else {
    if (plen + 1 > path_sz)
      return -1;
    memcpy(path, auth_end, plen);
    path[plen] = '\0';
  }
  return 0;
}

static inline int enlng_http_buf_append(char **buf, size_t *len, size_t *cap,
                                        const void *src, size_t n) {
  if (n == 0)
    return 0;
  if (*len > ENLNG_HTTP_MAX_CAP || n > ENLNG_HTTP_MAX_CAP - *len)
    return -2;
  if (*len + n + 1u > *cap) {
    size_t ncap = *cap ? *cap * 2u : 8192u;
    while (ncap < *len + n + 1u) {
      if (ncap > ENLNG_HTTP_MAX_CAP / 2u) {
        ncap = ENLNG_HTTP_MAX_CAP + 1u;
        break;
      }
      ncap *= 2u;
    }
    if (ncap > ENLNG_HTTP_MAX_CAP + 1u)
      ncap = ENLNG_HTTP_MAX_CAP + 1u;
    char *nb = (char *)realloc(*buf, ncap);
    if (!nb)
      return -1;
    *buf = nb;
    *cap = ncap;
  }
  memcpy(*buf + *len, src, n);
  *len += n;
  (*buf)[*len] = '\0';
  return 0;
}

static inline int enlng_http_find_hdr_end(const char *buf, size_t len,
                                          size_t *sep_len) {
  for (size_t i = 0; i + 1u < len; i++) {
    if (i + 3u < len && buf[i] == '\r' && buf[i + 1u] == '\n' &&
        buf[i + 2u] == '\r' && buf[i + 3u] == '\n') {
      *sep_len = 4u;
      return (int)i;
    }
    if (buf[i] == '\n' && buf[i + 1u] == '\n') {
      *sep_len = 2u;
      return (int)i;
    }
  }
  return -1;
}

/* Returns 1 if full chunked body decoded into out_body, 0 if more bytes needed, -1 on malformed/OOM */
static inline int enlng_http_decode_chunks(const char *src, size_t src_len,
                                           char **out_body, size_t *out_len) {
  size_t out_cap = 0;
  *out_body = NULL;
  *out_len = 0;
  size_t pos = 0;
  for (;;) {
    size_t line_end = pos;
    int found_nl = 0;
    while (line_end + 1u < src_len) {
      if (src[line_end] == '\r' && src[line_end + 1u] == '\n') {
        found_nl = 1;
        break;
      }
      line_end++;
    }
    if (!found_nl) {
      free(*out_body);
      *out_body = NULL;
      *out_len = 0;
      return 0;
    }
    size_t chunk_sz = 0;
    int got_digit = 0;
    for (size_t k = pos; k < line_end; k++) {
      char ch = src[k];
      if (ch == ';' || ch == ' ' || ch == '\t')
        break;
      int d = enlng_hex_nibble((unsigned char)ch);
      if (d < 0) {
        free(*out_body);
        *out_body = NULL;
        return -1;
      }
      got_digit = 1;
      if (chunk_sz > (ENLNG_HTTP_MAX_CAP >> 4)) {
        free(*out_body);
        *out_body = NULL;
        return -1;
      }
      chunk_sz = (chunk_sz << 4) | (size_t)d;
    }
    if (!got_digit) {
      free(*out_body);
      *out_body = NULL;
      return -1;
    }
    pos = line_end + 2u;
    if (chunk_sz == 0) {
      /* Must see final CRLF (either immediately or after trailer lines) */
      if (pos + 2u <= src_len && src[pos] == '\r' && src[pos + 1u] == '\n')
        return 1;
      for (size_t k = pos; k + 3u < src_len; k++) {
        if (src[k] == '\r' && src[k + 1u] == '\n' &&
            src[k + 2u] == '\r' && src[k + 3u] == '\n')
          return 1;
      }
      free(*out_body);
      *out_body = NULL;
      *out_len = 0;
      return 0;
    }
    if (src_len - pos < chunk_sz + 2u) {
      free(*out_body);
      *out_body = NULL;
      *out_len = 0;
      return 0;
    }
    if (enlng_http_buf_append(out_body, out_len, &out_cap, src + pos, chunk_sz) != 0) {
      free(*out_body);
      *out_body = NULL;
      return -1;
    }
    pos += chunk_sz;
    if (src[pos] != '\r' || src[pos + 1u] != '\n') {
      free(*out_body);
      *out_body = NULL;
      return -1;
    }
    pos += 2u;
  }
}

typedef struct {
  char *k;
  char *v;
} EnlngHttpHdr;

typedef struct {
  int status;
  EnlngHttpHdr *hdrs;
  int nhdrs;
  int cap_hdrs;
  bool is_chunked;
  bool has_cl;
  size_t content_len;
} EnlngHttpRespHead;

static inline void enlng_http_free_head(EnlngHttpRespHead *hd) {
  for (int i = 0; i < hd->nhdrs; i++) {
    free(hd->hdrs[i].k);
    free(hd->hdrs[i].v);
  }
  free(hd->hdrs);
  hd->hdrs = NULL;
  hd->nhdrs = 0;
  hd->cap_hdrs = 0;
}

static inline int enlng_http_parse_head(const char *raw, size_t hlen,
                                        EnlngHttpRespHead *hd) {
  memset(hd, 0, sizeof(*hd));
  size_t pos = 0;
  size_t line_end = 0;
  while (line_end < hlen && raw[line_end] != '\n')
    line_end++;
  size_t clean_end = (line_end > 0 && raw[line_end - 1u] == '\r') ? line_end - 1u : line_end;
  if (clean_end < 8 || strncmp(raw, "HTTP/", 5) != 0)
    return -1;
  const char *sp = (const char *)memchr(raw, ' ', clean_end);
  if (!sp)
    return -1;
  while (sp < raw + clean_end && *sp == ' ')
    sp++;
  int st = 0, got_st = 0;
  while (sp < raw + clean_end && isdigit((unsigned char)*sp)) {
    st = st * 10 + (*sp - '0');
    got_st = 1;
    sp++;
  }
  if (!got_st)
    return -1;
  hd->status = st;
  pos = (line_end < hlen) ? line_end + 1u : hlen;
  while (pos < hlen) {
    line_end = pos;
    while (line_end < hlen && raw[line_end] != '\n')
      line_end++;
    size_t ce = (line_end > pos && raw[line_end - 1u] == '\r') ? line_end - 1u : line_end;
    if (ce > pos) {
      const char *colon = (const char *)memchr(raw + pos, ':', ce - pos);
      if (colon && colon > raw + pos) {
        size_t ks = pos, ke = (size_t)(colon - raw);
        while (ke > ks && (raw[ke - 1u] == ' ' || raw[ke - 1u] == '\t'))
          ke--;
        while (ks < ke && (raw[ks] == ' ' || raw[ks] == '\t'))
          ks++;
        size_t vs = (size_t)(colon - raw) + 1u, ve = ce;
        while (vs < ve && (raw[vs] == ' ' || raw[vs] == '\t'))
          vs++;
        while (ve > vs && (raw[ve - 1u] == ' ' || raw[ve - 1u] == '\t'))
          ve--;
        if (ke > ks) {
          size_t kl = ke - ks, vl = ve - vs;
          char *kdup = (char *)malloc(kl + 1u);
          char *vdup = (char *)malloc(vl + 1u);
          if (!kdup || !vdup) {
            free(kdup);
            free(vdup);
            enlng_http_free_head(hd);
            return -1;
          }
          for (size_t i = 0; i < kl; i++)
            kdup[i] = (char)tolower((unsigned char)raw[ks + i]);
          kdup[kl] = '\0';
          if (vl > 0)
            memcpy(vdup, raw + vs, vl);
          vdup[vl] = '\0';
          if (strcmp(kdup, "transfer-encoding") == 0 &&
              enlng_ci_contains(vdup, "chunked")) {
            hd->is_chunked = true;
          } else if (strcmp(kdup, "content-length") == 0) {
            char *ep = NULL;
            unsigned long long clv = strtoull(vdup, &ep, 10);
            if (ep && ep != vdup && clv <= (unsigned long long)ENLNG_HTTP_MAX_CAP) {
              hd->has_cl = true;
              hd->content_len = (size_t)clv;
            }
          }
          if (hd->nhdrs >= hd->cap_hdrs) {
            int ncap = hd->cap_hdrs ? hd->cap_hdrs * 2 : 16;
            EnlngHttpHdr *nh = (EnlngHttpHdr *)realloc(
                hd->hdrs, sizeof(EnlngHttpHdr) * (size_t)ncap);
            if (!nh) {
              free(kdup);
              free(vdup);
              enlng_http_free_head(hd);
              return -1;
            }
            hd->hdrs = nh;
            hd->cap_hdrs = ncap;
          }
          hd->hdrs[hd->nhdrs].k = kdup;
          hd->hdrs[hd->nhdrs].v = vdup;
          hd->nhdrs++;
        }
      }
    }
    pos = (line_end < hlen) ? line_end + 1u : hlen;
  }
  return 0;
}

static inline EnlngVal enlng_http_build_result(const EnlngHttpRespHead *hd,
                                               const char *body, size_t blen) {
  enlng_gc_hold++;
  EnlngVal hmap = enlng_make_map(enlng_map_create());
  for (int i = 0; i < hd->nhdrs; i++) {
    enlng_map_set(hmap, hd->hdrs[i].k, enlng_make_string(hd->hdrs[i].v));
  }
  EnlngVal bstr = enlng_make_string_len(body ? body : "", blen);
  EnlngVal res = enlng_make_map(enlng_map_create());
  enlng_map_set(res, "status", enlng_make_int((int64_t)hd->status));
  enlng_map_set(res, "headers", hmap);
  enlng_map_set(res, "body", bstr);
  enlng_gc_hold--;
  return res;
}

static inline EnlngVal enlng_builtin_http_request(EnlngVal method_val,
                                                  EnlngVal url_val,
                                                  EnlngVal headers_val,
                                                  EnlngVal body_val,
                                                  EnlngVal timeout_val) {
  const char *method = enlng_need_text("http_request", method_val);
  size_t mlen = enlng_str_val_len(method_val);
  if (mlen == 0 || strlen(method) != mlen)
    enlng_throw("http_request: method must be a non-empty token.");
  for (size_t i = 0; i < mlen; i++) {
    unsigned char c = (unsigned char)method[i];
    if (c <= 0x20u || c == 0x7fu)
      enlng_throw("http_request: invalid character in HTTP method.");
  }

  const char *url = enlng_need_text("http_request", url_val);
  size_t ulen = enlng_str_val_len(url_val);
  if (strlen(url) != ulen)
    enlng_throw("http_request: URL cannot contain NUL bytes.");
  for (size_t i = 0; i < ulen; i++) {
    unsigned char c = (unsigned char)url[i];
    if (c < 0x20u || c == 0x7fu)
      enlng_throw("http_request: invalid control character in URL.");
  }

  bool is_https = false, is_ipv6 = false;
  char host[512], path[4096];
  int port = 80;
  if (enlng_http_parse_url(url, &is_https, host, sizeof(host), &is_ipv6, &port,
                           path, sizeof(path)) != 0) {
    enlng_throw("http_request: invalid http:// or https:// URL.");
  }

  int64_t timeout_ms = 30000;
  if (timeout_val.type != ENLNG_VAL_NULL) {
    timeout_ms = enlng_need_whole("http_request", timeout_val);
    if (timeout_ms <= 0)
      timeout_ms = 30000;
  }

  if (headers_val.type != ENLNG_VAL_NULL &&
      (headers_val.type != ENLNG_VAL_MAP || !headers_val.as.m)) {
    enlng_throw("http_request: headers must be a map or null.");
  }

  const uint8_t *body_ptr = NULL;
  size_t body_len = 0;
  bool auto_json_ct = false;
  EnlngVal json_body = enlng_make_null();
  if (body_val.type == ENLNG_VAL_NULL) {
    body_ptr = NULL;
    body_len = 0;
  } else if (body_val.type == ENLNG_VAL_STRING && body_val.as.s) {
    body_ptr = (const uint8_t *)body_val.as.s;
    body_len = enlng_str_val_len(body_val);
  } else if (body_val.type == ENLNG_VAL_BYTES && body_val.as.bytes) {
    body_ptr = body_val.as.bytes->data;
    body_len = body_val.as.bytes->len;
  } else if (body_val.type == ENLNG_VAL_LIST || body_val.type == ENLNG_VAL_MAP) {
    json_body = enlng_builtin_to_json(body_val);
    body_ptr = (const uint8_t *)json_body.as.s;
    body_len = json_body.as.s ? enlng_str_val_len(json_body) : 0;
    auto_json_ct = true;
  } else {
    enlng_throw("http_request: body must be text, bytes, list, map, or null.");
  }
  (void)json_body;

  bool has_host = false, has_conn = false, has_cl = false, has_ct = false;
  EnlngBuf uhdrs = {NULL, 0, 0};
  enlng_buf_add(&uhdrs, "");
  if (headers_val.type == ENLNG_VAL_MAP && headers_val.as.m) {
    EnlngMap *hm = headers_val.as.m;
    for (int i = 0; i < hm->capacity; i++) {
      EnlngMapEntry *e = &hm->entries[i];
      if (e->state != ENLNG_MAP_OCCUPIED)
        continue;
      const char *hk = enlng_entry_key(e);
      if (!hk || !*hk || strpbrk(hk, "\r\n:") != NULL) {
        free(uhdrs.s);
        enlng_throw("http_request: invalid header name.");
      }
      EnlngVal hv = enlng_builtin_to_text(e->val);
      const char *hvs = hv.as.s ? hv.as.s : "";
      if (strpbrk(hvs, "\r\n") != NULL) {
        free(uhdrs.s);
        enlng_throw("http_request: invalid newline in header value.");
      }
      if (enlng_ci_eq(hk, "host")) has_host = true;
      else if (enlng_ci_eq(hk, "connection")) has_conn = true;
      else if (enlng_ci_eq(hk, "content-length")) has_cl = true;
      else if (enlng_ci_eq(hk, "content-type")) has_ct = true;
      enlng_buf_add(&uhdrs, hk);
      enlng_buf_add(&uhdrs, ": ");
      enlng_buf_add(&uhdrs, hvs);
      enlng_buf_add(&uhdrs, "\r\n");
    }
  }

#if defined(__EMSCRIPTEN__)
  free(uhdrs.s);
  enlng_net_unavailable();
  return enlng_make_null();
#else
  if (!is_https) {
    ENLNG_NET_OK();
    int dns_failed = 0;
    enlng_sock_t s = enlng_connect_tcp_host_port(host, port, &dns_failed);
    if (s == ENLNG_BAD_SOCK) {
      free(uhdrs.s);
      char msg[300];
      snprintf(msg, sizeof(msg), "http_request: could not connect to '%s' port %d.",
               host, port);
      enlng_throw(msg);
    }
    (void)enlng_sock_set_timeout_ms(s, timeout_ms);

    EnlngBuf req = {NULL, 0, 0};
    enlng_buf_add(&req, method);
    enlng_buf_add(&req, " ");
    enlng_buf_add(&req, path);
    enlng_buf_add(&req, " HTTP/1.1\r\n");
    if (!has_host) {
      char hline[600];
      if (is_ipv6 && port != 80)
        snprintf(hline, sizeof(hline), "Host: [%s]:%d\r\n", host, port);
      else if (is_ipv6)
        snprintf(hline, sizeof(hline), "Host: [%s]\r\n", host);
      else if (port != 80)
        snprintf(hline, sizeof(hline), "Host: %s:%d\r\n", host, port);
      else
        snprintf(hline, sizeof(hline), "Host: %s\r\n", host);
      enlng_buf_add(&req, hline);
    }
    if (!has_conn)
      enlng_buf_add(&req, "Connection: close\r\n");
    enlng_buf_add(&req, uhdrs.s);
    free(uhdrs.s);
    if (auto_json_ct && !has_ct)
      enlng_buf_add(&req, "Content-Type: application/json\r\n");
    if (!has_cl && (body_len > 0 || enlng_ci_eq(method, "POST") ||
                    enlng_ci_eq(method, "PUT") || enlng_ci_eq(method, "PATCH"))) {
      char cl_line[64];
      snprintf(cl_line, sizeof(cl_line), "Content-Length: %lu\r\n",
               (unsigned long)body_len);
      enlng_buf_add(&req, cl_line);
    }
    enlng_buf_add(&req, "\r\n");

    enlng_wait_begin();
    int send_err = 0;
    size_t sent = 0;
    while (sent < req.n) {
      int n = (int)enlng_sk_send(s, req.s + sent, req.n - sent);
      if (n <= 0) {
        send_err = 1;
        break;
      }
      sent += (size_t)n;
    }
    sent = 0;
    while (!send_err && sent < body_len && body_ptr) {
      size_t chunk = body_len - sent;
      if (chunk > 65536u)
        chunk = 65536u;
      int n = (int)enlng_sk_send(s, (const char *)(body_ptr + sent), chunk);
      if (n <= 0) {
        send_err = 1;
        break;
      }
      sent += (size_t)n;
    }
    free(req.s);

    char *raw = NULL;
    size_t raw_len = 0, raw_cap = 0;
    int hdr_pos = -1;
    size_t sep_len = 0;
    EnlngHttpRespHead hd;
    memset(&hd, 0, sizeof(hd));
    int parsed_head = 0;
    char *chunked_body = NULL;
    size_t chunked_len = 0;
    int chunk_state = 0;
    int recv_oom = 0;

    if (!send_err) {
      char tmp[8192];
      for (;;) {
        int n = (int)enlng_sk_recv(s, tmp, sizeof(tmp));
        if (n <= 0)
          break;
        int ap = enlng_http_buf_append(&raw, &raw_len, &raw_cap, tmp, (size_t)n);
        if (ap != 0) {
          recv_oom = 1;
          break;
        }
        if (!parsed_head) {
          hdr_pos = enlng_http_find_hdr_end(raw, raw_len, &sep_len);
          if (hdr_pos >= 0) {
            if (enlng_http_parse_head(raw, (size_t)hdr_pos, &hd) != 0) {
              recv_oom = 2;
              break;
            }
            parsed_head = 1;
          }
        }
        if (parsed_head) {
          size_t bstart = (size_t)hdr_pos + sep_len;
          size_t bhave = raw_len - bstart;
          if (hd.is_chunked) {
            chunk_state = enlng_http_decode_chunks(raw + bstart, bhave,
                                                   &chunked_body, &chunked_len);
            if (chunk_state == 1 || chunk_state < 0)
              break;
          } else if (hd.has_cl && bhave >= hd.content_len) {
            break;
          }
        }
      }
    }
    enlng_sk_close(s);
    enlng_wait_end();

    if (send_err) {
      free(raw);
      free(chunked_body);
      enlng_http_free_head(&hd);
      enlng_throw("http_request: failed sending HTTP request.");
    }
    if (recv_oom == 1) {
      free(raw);
      free(chunked_body);
      enlng_http_free_head(&hd);
      enlng_throw("http_request: response exceeded 64 MB limit or out of memory.");
    }
    if (!parsed_head || recv_oom == 2 || chunk_state < 0) {
      free(raw);
      free(chunked_body);
      enlng_http_free_head(&hd);
      enlng_throw("http_request: malformed HTTP response.");
    }
    size_t bstart = (size_t)hdr_pos + sep_len;
    size_t bhave = raw_len - bstart;
    const char *final_body = "";
    size_t final_len = 0;
    if (hd.is_chunked) {
      if (chunk_state == 1) {
        final_body = chunked_body ? chunked_body : "";
        final_len = chunked_len;
      } else {
        free(raw);
        free(chunked_body);
        enlng_http_free_head(&hd);
        enlng_throw("http_request: truncated chunked HTTP response.");
      }
    } else {
      final_body = raw + bstart;
      final_len = (hd.has_cl && bhave > hd.content_len) ? hd.content_len : bhave;
    }
    EnlngVal res = enlng_http_build_result(&hd, final_body, final_len);
    free(raw);
    free(chunked_body);
    enlng_http_free_head(&hd);
    return res;
  }

  /* HTTPS implementation */
#ifdef _WIN32
  typedef void *HINTERNET_E;
  static struct {
    int ready;
    HINTERNET_E (WINAPI *open_)(const WCHAR *, DWORD, const WCHAR *, const WCHAR *, DWORD);
    BOOL (WINAPI *set_timeouts_)(HINTERNET_E, int, int, int, int);
    HINTERNET_E (WINAPI *connect_)(HINTERNET_E, const WCHAR *, WORD, DWORD);
    HINTERNET_E (WINAPI *open_req_)(HINTERNET_E, const WCHAR *, const WCHAR *, const WCHAR *, const WCHAR *, const WCHAR **, DWORD);
    BOOL (WINAPI *add_hdrs_)(HINTERNET_E, const WCHAR *, DWORD, DWORD);
    BOOL (WINAPI *send_req_)(HINTERNET_E, const WCHAR *, DWORD, void *, DWORD, DWORD, ULONG_PTR);
    BOOL (WINAPI *recv_resp_)(HINTERNET_E, void *);
    BOOL (WINAPI *query_hdrs_)(HINTERNET_E, DWORD, const WCHAR *, void *, DWORD *, DWORD *);
    BOOL (WINAPI *query_data_)(HINTERNET_E, DWORD *);
    BOOL (WINAPI *read_data_)(HINTERNET_E, void *, DWORD, DWORD *);
    BOOL (WINAPI *close_)(HINTERNET_E);
  } wh;
  if (!wh.ready) {
    HMODULE hm = LoadLibraryA("winhttp.dll");
    if (!hm) {
      free(uhdrs.s);
      enlng_throw("http_request: could not load winhttp.dll for HTTPS.");
    }
#define ENLNG_WH_LOAD(f, n)                                                   \
  do {                                                                        \
    union { FARPROC fp; void *p; } u_;                                        \
    u_.fp = GetProcAddress(hm, n);                                            \
    *(void **)&wh.f = u_.p;                                                   \
  } while (0)
    ENLNG_WH_LOAD(open_, "WinHttpOpen");
    ENLNG_WH_LOAD(set_timeouts_, "WinHttpSetTimeouts");
    ENLNG_WH_LOAD(connect_, "WinHttpConnect");
    ENLNG_WH_LOAD(open_req_, "WinHttpOpenRequest");
    ENLNG_WH_LOAD(add_hdrs_, "WinHttpAddRequestHeaders");
    ENLNG_WH_LOAD(send_req_, "WinHttpSendRequest");
    ENLNG_WH_LOAD(recv_resp_, "WinHttpReceiveResponse");
    ENLNG_WH_LOAD(query_hdrs_, "WinHttpQueryHeaders");
    ENLNG_WH_LOAD(query_data_, "WinHttpQueryDataAvailable");
    ENLNG_WH_LOAD(read_data_, "WinHttpReadData");
    ENLNG_WH_LOAD(close_, "WinHttpCloseHandle");
#undef ENLNG_WH_LOAD
    if (!wh.open_ || !wh.connect_ || !wh.open_req_ || !wh.send_req_ ||
        !wh.recv_resp_ || !wh.query_hdrs_ || !wh.read_data_ || !wh.close_) {
      free(uhdrs.s);
      enlng_throw("http_request: winhttp.dll missing required exports.");
    }
    wh.ready = 1;
  }

  if (auto_json_ct && !has_ct)
    enlng_buf_add(&uhdrs, "Content-Type: application/json\r\n");

  int wml = MultiByteToWideChar(CP_UTF8, 0, method, -1, NULL, 0);
  int whl = MultiByteToWideChar(CP_UTF8, 0, host, -1, NULL, 0);
  int wpl = MultiByteToWideChar(CP_UTF8, 0, path, -1, NULL, 0);
  int whdl = uhdrs.n > 0 ? MultiByteToWideChar(CP_UTF8, 0, uhdrs.s, -1, NULL, 0) : 0;
  WCHAR *wm = (WCHAR *)malloc(sizeof(WCHAR) * (size_t)(wml > 0 ? wml : 1));
  WCHAR *whost = (WCHAR *)malloc(sizeof(WCHAR) * (size_t)(whl > 0 ? whl : 1));
  WCHAR *wpath = (WCHAR *)malloc(sizeof(WCHAR) * (size_t)(wpl > 0 ? wpl : 1));
  WCHAR *whdrs = whdl > 0 ? (WCHAR *)malloc(sizeof(WCHAR) * (size_t)whdl) : NULL;
  if (!wm || !whost || !wpath || (whdl > 0 && !whdrs)) {
    free(uhdrs.s); free(wm); free(whost); free(wpath); free(whdrs);
    enlng_out_of_memory(4096u);
  }
  MultiByteToWideChar(CP_UTF8, 0, method, -1, wm, wml);
  MultiByteToWideChar(CP_UTF8, 0, host, -1, whost, whl);
  MultiByteToWideChar(CP_UTF8, 0, path, -1, wpath, wpl);
  if (whdrs)
    MultiByteToWideChar(CP_UTF8, 0, uhdrs.s, -1, whdrs, whdl);
  free(uhdrs.s);

  HINTERNET_E hSess = wh.open_(L"enlng/2026.3", 0, NULL, NULL, 0);
  HINTERNET_E hConn = NULL, hReq = NULL;
  if (hSess && wh.set_timeouts_) {
    int tmo = timeout_ms > 0x7fffffffLL ? 0x7fffffff : (int)timeout_ms;
    wh.set_timeouts_(hSess, tmo, tmo, tmo, tmo);
  }
  if (hSess)
    hConn = wh.connect_(hSess, whost, (WORD)port, 0);
  if (hConn)
    hReq = wh.open_req_(hConn, wm, wpath, NULL, NULL, NULL, 0x00800000u /* WINHTTP_FLAG_SECURE */);
  free(wm); free(whost); free(wpath);

  BOOL req_ok = (hReq != NULL);
  if (req_ok && whdrs && wh.add_hdrs_)
    wh.add_hdrs_(hReq, whdrs, (DWORD)-1, 0x20000000u | 0x80000000u);
  free(whdrs);

  DWORD status_code = 0;
  char *raw_hdrs = NULL;
  char *body_buf = NULL;
  size_t body_got = 0, body_cap = 0;
  DWORD win_err = 0;

  if (req_ok) {
    enlng_wait_begin();
    req_ok = wh.send_req_(hReq, NULL, 0, (void *)body_ptr, (DWORD)body_len,
                          (DWORD)body_len, 0);
    if (req_ok)
      req_ok = wh.recv_resp_(hReq, NULL);
    if (!req_ok)
      win_err = GetLastError();
    if (req_ok) {
      DWORD sc_sz = sizeof(status_code);
      wh.query_hdrs_(hReq, 19u | 0x20000000u /* STATUS_CODE | NUMBER */,
                     NULL, &status_code, &sc_sz, NULL);
      DWORD hsz = 0;
      wh.query_hdrs_(hReq, 22u /* RAW_HEADERS_CRLF */, NULL, NULL, &hsz, NULL);
      if (hsz > 0) {
        WCHAR *wraw = (WCHAR *)malloc(hsz);
        if (wraw && wh.query_hdrs_(hReq, 22u, NULL, wraw, &hsz, NULL)) {
          int u8len = WideCharToMultiByte(CP_UTF8, 0, wraw, -1, NULL, 0, NULL, NULL);
          if (u8len > 0) {
            raw_hdrs = (char *)malloc((size_t)u8len);
            if (raw_hdrs)
              WideCharToMultiByte(CP_UTF8, 0, wraw, -1, raw_hdrs, u8len, NULL, NULL);
          }
        }
        free(wraw);
      }
      for (;;) {
        DWORD avail = 0;
        if (wh.query_data_ && !wh.query_data_(hReq, &avail))
          break;
        if (wh.query_data_ && avail == 0)
          break;
        DWORD want = avail > 0 && avail < 65536u ? avail : 8192u;
        char *tmp = (char *)malloc(want);
        if (!tmp)
          break;
        DWORD rd = 0;
        BOOL rok = wh.read_data_(hReq, tmp, want, &rd);
        if (!rok || rd == 0) {
          free(tmp);
          break;
        }
        int ap = enlng_http_buf_append(&body_buf, &body_got, &body_cap, tmp, (size_t)rd);
        free(tmp);
        if (ap != 0)
          break;
      }
    }
    enlng_wait_end();
  } else {
    win_err = GetLastError();
  }

  if (hReq) wh.close_(hReq);
  if (hConn) wh.close_(hConn);
  if (hSess) wh.close_(hSess);

  if (!req_ok) {
    free(raw_hdrs);
    free(body_buf);
    char msg[256];
    snprintf(msg, sizeof(msg), "http_request: HTTPS request failed (error %lu).",
             (unsigned long)win_err);
    enlng_throw(msg);
  }

  EnlngHttpRespHead hd;
  memset(&hd, 0, sizeof(hd));
  if (raw_hdrs) {
    (void)enlng_http_parse_head(raw_hdrs, strlen(raw_hdrs), &hd);
    free(raw_hdrs);
  }
  hd.status = (int)status_code;
  EnlngVal res = enlng_http_build_result(&hd, body_buf ? body_buf : "", body_got);
  free(body_buf);
  enlng_http_free_head(&hd);
  return res;
#else
  /* POSIX HTTPS via safe fork + execvp("curl", argv), zero shell */
  EnlngList *cargv = enlng_list_create();
  enlng_list_push(cargv, enlng_make_string("curl"));
  enlng_list_push(cargv, enlng_make_string("-s"));
  enlng_list_push(cargv, enlng_make_string("-S"));
  enlng_list_push(cargv, enlng_make_string("-i"));
  char tmo_str[32];
  double tmo_sec = (double)timeout_ms / 1000.0;
  if (tmo_sec < 0.1) tmo_sec = 0.1;
  snprintf(tmo_str, sizeof(tmo_str), "%.3f", tmo_sec);
  enlng_list_push(cargv, enlng_make_string("--max-time"));
  enlng_list_push(cargv, enlng_make_string(tmo_str));
  enlng_list_push(cargv, enlng_make_string("-X"));
  enlng_list_push(cargv, enlng_make_string(method));
  if (headers_val.type == ENLNG_VAL_MAP && headers_val.as.m) {
    EnlngMap *hm = headers_val.as.m;
    for (int i = 0; i < hm->capacity; i++) {
      EnlngMapEntry *e = &hm->entries[i];
      if (e->state != ENLNG_MAP_OCCUPIED)
        continue;
      const char *hk = enlng_entry_key(e);
      EnlngVal hv = enlng_builtin_to_text(e->val);
      const char *hvs = hv.as.s ? hv.as.s : "";
      EnlngBuf hb = {NULL, 0, 0};
      enlng_buf_add(&hb, hk);
      enlng_buf_add(&hb, ": ");
      enlng_buf_add(&hb, hvs);
      enlng_list_push(cargv, enlng_make_string("-H"));
      enlng_list_push(cargv, enlng_make_string(hb.s));
      free(hb.s);
    }
  }
  free(uhdrs.s);
  if (auto_json_ct && !has_ct) {
    enlng_list_push(cargv, enlng_make_string("-H"));
    enlng_list_push(cargv, enlng_make_string("Content-Type: application/json"));
  }
  EnlngVal stdin_v = enlng_make_null();
  if (body_len > 0 && body_ptr) {
    enlng_list_push(cargv, enlng_make_string("--data-binary"));
    enlng_list_push(cargv, enlng_make_string("@-"));
    EnlngBytes *bb = enlng_bytes_create(body_len);
    memcpy(bb->data, body_ptr, body_len);
    stdin_v = enlng_make_bytes(bb);
  }
  enlng_list_push(cargv, enlng_make_string("--"));
  enlng_list_push(cargv, enlng_make_string(url));

  EnlngVal pres = enlng_builtin_exec_process(enlng_make_list(cargv), stdin_v);
  int64_t pcode = enlng_map_get(pres, "code").as.i;
  EnlngVal pout = enlng_map_get(pres, "stdout");
  EnlngVal perr = enlng_map_get(pres, "stderr");
  if (pcode != 0 || pout.type != ENLNG_VAL_STRING || !pout.as.s) {
    char msg[400];
    snprintf(msg, sizeof(msg), "http_request: HTTPS request failed: %.300s",
             (perr.type == ENLNG_VAL_STRING && perr.as.s && *perr.as.s)
                 ? perr.as.s
                 : "curl error");
    enlng_throw(msg);
  }
  const char *raw = pout.as.s;
  size_t raw_len = enlng_str_val_len(pout);
  size_t pos = 0;
  EnlngHttpRespHead hd;
  memset(&hd, 0, sizeof(hd));
  for (;;) {
    size_t sep = 0;
    int hend = enlng_http_find_hdr_end(raw + pos, raw_len - pos, &sep);
    if (hend < 0)
      enlng_throw("http_request: malformed HTTPS response.");
    EnlngHttpRespHead tmp_hd;
    if (enlng_http_parse_head(raw + pos, (size_t)hend, &tmp_hd) != 0)
      enlng_throw("http_request: malformed HTTPS status/headers.");
    pos += (size_t)hend + sep;
    if (tmp_hd.status == 100) {
      enlng_http_free_head(&tmp_hd);
      continue;
    }
    hd = tmp_hd;
    break;
  }
  EnlngVal res = enlng_http_build_result(&hd, raw + pos, raw_len - pos);
  enlng_http_free_head(&hd);
  return res;
#endif
#endif
}

/* serve answer on port 8080: calls answer with each request and sends back
   what it gives. The request is a map with method, path and body. The answer
   is text, or a map with status, body and type. */
static inline EnlngVal enlng_builtin_serve(EnlngVal fn, EnlngVal port) {
  if (fn.type != ENLNG_VAL_FUNC)
    enlng_throw("'serve' needs a function that answers each request.");
  if (!enlng_call_hook)
    enlng_throw("'serve' is not available here.");
  EnlngVal server = enlng_builtin_net_listen(port);
  enlng_sock_t s = (enlng_sock_t)server.as.i;
  const char *limit_env = getenv("ENLNG_SERVE_LIMIT");
  long limit = limit_env ? atol(limit_env) : 0, served = 0;
  printf("Serving on http://localhost:%d (press Ctrl+C to stop)\n", (int)port.as.i);
  fflush(stdout);
  for (;;) {
    enlng_wait_begin();
    enlng_sock_t c = enlng_sk_accept(s);
    enlng_wait_end();
    if (c == ENLNG_BAD_SOCK)
      continue;
    char *req = (char *)malloc(65536);
    int got = 0;
    while (got < 65535) {
      enlng_wait_begin();
      int n = (int)enlng_sk_recv(c, req + got, 65535 - got);
      enlng_wait_end();
      if (n <= 0)
        break;
      got += n;
      req[got] = '\0';
      char *end = strstr(req, "\r\n\r\n");
      if (end) {
        const char *cl = strstr(req, "Content-Length:");
        if (!cl)
          cl = strstr(req, "content-length:");
        long need = cl ? atol(cl + 15) : 0;
        if ((long)(got - (end + 4 - req)) >= need)
          break;
      }
    }
    req[got] = '\0';
    char method[16] = "", path[2048] = "";
    sscanf(req, "%15s %2047s", method, path);
    char *body = strstr(req, "\r\n\r\n");
    EnlngMap *m = enlng_map_create();
    EnlngVal mv = enlng_make_map(m);
    enlng_map_set(mv, "method", enlng_make_string(method));
    enlng_map_set(mv, "path", enlng_make_string(path));
    enlng_map_set(mv, "body", enlng_make_string(body ? body + 4 : ""));
    free(req);
    EnlngVal r = enlng_call_hook(fn, 1, &mv);
    int status = 200;
    const char *type = NULL;
    EnlngVal bodyv = r;
    if (r.type == ENLNG_VAL_MAP && (enlng_map_has(r, "status") || enlng_map_has(r, "body"))) {
      if (enlng_map_has(r, "status"))
        status = (int)enlng_val_to_int(enlng_map_get(r, "status"));
      if (enlng_map_has(r, "type") && enlng_map_get(r, "type").type == ENLNG_VAL_STRING)
        type = enlng_map_get(r, "type").as.s;
      bodyv = enlng_map_has(r, "body") ? enlng_map_get(r, "body") : enlng_make_string("");
    }
    EnlngVal bt = bodyv.type == ENLNG_VAL_STRING ? bodyv
                  : (bodyv.type == ENLNG_VAL_MAP || bodyv.type == ENLNG_VAL_LIST)
                      ? enlng_builtin_to_json(bodyv)
                      : enlng_builtin_to_text(bodyv);
    const char *b = bt.as.s ? bt.as.s : "";
    if (!type)
      type = b[0] == '<' ? "text/html; charset=utf-8"
             : (b[0] == '{' || b[0] == '[') ? "application/json"
                                            : "text/plain; charset=utf-8";
    char head[512];
    snprintf(head, sizeof(head),
             "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
             status, status == 200 ? "OK" : status == 404 ? "Not Found" : "Status", type,
             (unsigned long)strlen(b));
    enlng_builtin_net_send(enlng_make_string(head), enlng_make_int((int64_t)c));
    enlng_builtin_net_send(bt, enlng_make_int((int64_t)c));
    enlng_sk_close(c);
    served++;
    if (limit > 0 && served >= limit)
      break;
  }
  enlng_sk_close(s);
  return enlng_make_null();
}

/*
 * =====================================================================
 *   ENLANG WAVE 2 MILESTONE 1: CONCURRENCY, STW SAFEPOINT GC & BUILTINS
 *   src/wave2_concurrency.inc - Staging file to splice into src/enlng_runtime.h
 *
 *   Pure portable ANSI C99, zero Python, zero extra -l flags.
 *   Compiles cleanly on 32-bit MinGW GCC 6.3.0, MinGW64, Clang, Linux GCC,
 *   Apple Clang, and Emscripten WASM (__EMSCRIPTEN__).
 *
 *   SPLICE MAP FOR src/enlng_runtime.h:
 *   1. Line ~135 (before enlng_gc_link): forward-declare:
 *        static void enlng_heap_lock(void);
 *        static void enlng_heap_unlock(void);
 *      Update enlng_gc_link() to wrap list insertion + counters with
 *      enlng_heap_lock() / enlng_heap_unlock(), and add
 *      enlng_gc_link_bytes(EnlngObj *o, int kind, size_t bytes) used by
 *      enlng_alloc_string_cap() and enlng_bytes_create() so enlng_gc_bytes_new
 *      is also updated inside L2 (enlng_heap_mtx).
 *   2. Line ~286 (enlng_str_mark_shared): use atomic relaxed store:
 *        #if defined(__GNUC__) || defined(__clang__)
 *          __atomic_store_n(&h->shared, 1, __ATOMIC_RELAXED);
 *        #else
 *          h->shared = 1;
 *        #endif
 *      And in enlng_val_add_self() (~1950): load h->shared with relaxed load.
 *   3. Line ~1303-1357:
 *      - Make `enlng_gc_hold` thread-local (`static ENLNG_TLS int enlng_gc_hold = 0;`).
 *      - Make `enlng_native_roots` thread-local (`static ENLNG_TLS EnlngRootFrame *enlng_native_roots = NULL;`).
 *      - Forward-declare `enlng_gc_safepoint(void)` and `enlng_gc_collect_stw(void)`.
 *      - In `enlng_gc_due()`, read `enlng_gc_new`, `enlng_gc_live`, `enlng_gc_bytes_new`,
 *        `enlng_gc_bytes_live` safely (atomic relaxed loads on GCC/Clang).
 *      - In `enlng_gc_collect_native()`, call `enlng_gc_safepoint()` then
 *        `if (enlng_gc_due()) enlng_gc_collect_stw();`.
 *   4. Line ~1795-1828: Replace coarse GIL lock with no-op compatibility stubs
 *      (if any legacy FFI caller invokes enlng_gil_lock/unlock) and wire
 *      `enlng_wait_begin()` -> `enlng_thread_park()`,
 *      `enlng_wait_end()`   -> `enlng_thread_unpark()`.
 *   5. Line ~14907 (`enlng_gc_mark_runtime_roots`): call
 *      `enlng_gc_mark_concurrency_roots();`.
 *   6. Line ~17045-17193: Splice `#include "wave2_concurrency.inc"` (replacing
 *      old `enlng_together_run`, `enlng_together_thread`, `enlng_builtin_run_together`).
 *   7. Line ~17221 (`ENLNG_MORE_BUILTINS3`): add `ENLNG_CONCURRENCY_BUILTINS(X)`.
 * =====================================================================
 */

#ifndef ENLNG_WAVE2_CONCURRENCY_INC
#define ENLNG_WAVE2_CONCURRENCY_INC 1
#ifndef ENLNG_NATIVE_THREAD_HOOKS_DEFINED
#define ENLNG_NATIVE_THREAD_HOOKS_DEFINED 1
#endif

/* =====================================================================
 * 1. CROSS-PLATFORM MUTEX & CONDVAR (ZERO EXTRA -l FLAGS, WIN7+ / MINGW 6.3.0)
 *
 * Strict Lock Hierarchy: L1 < L2 < L3
 *   L1 = enlng_gc_coord_mtx
 *   L2 = enlng_heap_mtx
 *   L3 = per-channel / per-task / user mutex / per-atomic (32b) /
 *        enlng_select_mtx / enlng_task_any_mtx / table registries
 * Never acquire a lower-numbered lock while holding a higher-numbered lock.
 * ===================================================================== */

#if defined(_WIN32)
typedef struct {
  CRITICAL_SECTION cs;
} EnlngMtx;

/* Pointer-sized ABI-exact mirror of Win32 CONDITION_VARIABLE so MinGW.org
   GCC 6.3.0 compiles cleanly with default _WIN32_WINNT headers. */
typedef struct {
  void *ptr;
} EnlngWinCV;

typedef struct {
  EnlngWinCV cv;
} EnlngCond;

typedef void(WINAPI *EnlngWinInitCVFn)(EnlngWinCV *);
typedef BOOL(WINAPI *EnlngWinSleepCVCSFn)(EnlngWinCV *, PCRITICAL_SECTION, DWORD);
typedef void(WINAPI *EnlngWinWakeCVFn)(EnlngWinCV *);
typedef ULONGLONG(WINAPI *EnlngWinTick64Fn)(void);

static EnlngWinInitCVFn enlng_win_init_cv = NULL;
static EnlngWinSleepCVCSFn enlng_win_sleep_cv_cs = NULL;
static EnlngWinWakeCVFn enlng_win_wake_cv = NULL;
static EnlngWinWakeCVFn enlng_win_wake_all_cv = NULL;
static EnlngWinTick64Fn enlng_win_tick64 = NULL;

static void enlng_win_load_cv_procs(void) {
  HMODULE k32 = GetModuleHandleA("kernel32.dll");
  if (!k32)
    return;
  FARPROC p_init = GetProcAddress(k32, "InitializeConditionVariable");
  FARPROC p_sleep = GetProcAddress(k32, "SleepConditionVariableCS");
  FARPROC p_wake = GetProcAddress(k32, "WakeConditionVariable");
  FARPROC p_wake_all = GetProcAddress(k32, "WakeAllConditionVariable");
  FARPROC p_tick64 = GetProcAddress(k32, "GetTickCount64");
  if (p_init)
    memcpy(&enlng_win_init_cv, &p_init, sizeof(enlng_win_init_cv));
  if (p_sleep)
    memcpy(&enlng_win_sleep_cv_cs, &p_sleep, sizeof(enlng_win_sleep_cv_cs));
  if (p_wake)
    memcpy(&enlng_win_wake_cv, &p_wake, sizeof(enlng_win_wake_cv));
  if (p_wake_all)
    memcpy(&enlng_win_wake_all_cv, &p_wake_all, sizeof(enlng_win_wake_all_cv));
  if (p_tick64)
    memcpy(&enlng_win_tick64, &p_tick64, sizeof(enlng_win_tick64));
}

static inline void enlng_mtx_init(EnlngMtx *m) {
  InitializeCriticalSection(&m->cs);
}
static inline void enlng_mtx_destroy(EnlngMtx *m) {
  DeleteCriticalSection(&m->cs);
}
static inline void enlng_mtx_lock(EnlngMtx *m) {
  EnterCriticalSection(&m->cs);
}
static inline void enlng_mtx_unlock(EnlngMtx *m) {
  LeaveCriticalSection(&m->cs);
}

static inline void enlng_cond_init(EnlngCond *c) {
  c->cv.ptr = NULL;
  if (enlng_win_init_cv)
    enlng_win_init_cv(&c->cv);
}
static inline void enlng_cond_destroy(EnlngCond *c) { (void)c; }

static inline void enlng_cond_wait(EnlngCond *c, EnlngMtx *m) {
  if (enlng_win_sleep_cv_cs) {
    enlng_win_sleep_cv_cs(&c->cv, &m->cs, INFINITE);
  } else {
    enlng_mtx_unlock(m);
    Sleep(1);
    enlng_mtx_lock(m);
  }
}

static inline bool enlng_cond_timedwait(EnlngCond *c, EnlngMtx *m, int64_t ms) {
  if (ms < 0) {
    enlng_cond_wait(c, m);
    return true;
  }
  DWORD dms = (ms > 0x7fffffffLL) ? (DWORD)0x7fffffffUL : (DWORD)ms;
  if (enlng_win_sleep_cv_cs) {
    BOOL ok = enlng_win_sleep_cv_cs(&c->cv, &m->cs, dms);
    if (!ok && GetLastError() == ERROR_TIMEOUT)
      return false;
    return true;
  }
  enlng_mtx_unlock(m);
  Sleep(dms > 0 ? dms : 0);
  enlng_mtx_lock(m);
  return false;
}

static inline void enlng_cond_signal(EnlngCond *c) {
  if (enlng_win_wake_cv)
    enlng_win_wake_cv(&c->cv);
}
static inline void enlng_cond_broadcast(EnlngCond *c) {
  if (enlng_win_wake_all_cv)
    enlng_win_wake_all_cv(&c->cv);
}

static inline uint64_t enlng_mono_ms(void) {
  if (enlng_win_tick64)
    return (uint64_t)enlng_win_tick64();
  return (uint64_t)GetTickCount();
}

#elif !defined(__EMSCRIPTEN__)

typedef struct {
  pthread_mutex_t pm;
} EnlngMtx;

typedef struct {
  pthread_cond_t pc;
} EnlngCond;

static inline void enlng_mtx_init(EnlngMtx *m) {
  pthread_mutex_init(&m->pm, NULL);
}
static inline void enlng_mtx_destroy(EnlngMtx *m) {
  pthread_mutex_destroy(&m->pm);
}
static inline void enlng_mtx_lock(EnlngMtx *m) {
  pthread_mutex_lock(&m->pm);
}
static inline void enlng_mtx_unlock(EnlngMtx *m) {
  pthread_mutex_unlock(&m->pm);
}

static inline void enlng_cond_init(EnlngCond *c) {
  pthread_cond_init(&c->pc, NULL);
}
static inline void enlng_cond_destroy(EnlngCond *c) {
  pthread_cond_destroy(&c->pc);
}
static inline void enlng_cond_wait(EnlngCond *c, EnlngMtx *m) {
  pthread_cond_wait(&c->pc, &m->pm);
}

static inline bool enlng_cond_timedwait(EnlngCond *c, EnlngMtx *m, int64_t ms) {
  if (ms < 0) {
    enlng_cond_wait(c, m);
    return true;
  }
  struct timeval tv;
  gettimeofday(&tv, NULL);
  struct timespec ts;
  ts.tv_sec = tv.tv_sec + (time_t)(ms / 1000);
  long nsec = (long)tv.tv_usec * 1000L + (long)((ms % 1000) * 1000000L);
  if (nsec >= 1000000000L) {
    ts.tv_sec += 1;
    nsec -= 1000000000L;
  }
  ts.tv_nsec = nsec;
  int rc = pthread_cond_timedwait(&c->pc, &m->pm, &ts);
  return rc != ETIMEDOUT;
}

static inline void enlng_cond_signal(EnlngCond *c) {
  pthread_cond_signal(&c->pc);
}
static inline void enlng_cond_broadcast(EnlngCond *c) {
  pthread_cond_broadcast(&c->pc);
}

static inline uint64_t enlng_mono_ms(void) {
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (uint64_t)tv.tv_sec * 1000ULL + (uint64_t)(tv.tv_usec / 1000);
}

#else /* __EMSCRIPTEN__ */

typedef struct {
  int dummy;
} EnlngMtx;
typedef struct {
  int dummy;
} EnlngCond;

static inline void enlng_mtx_init(EnlngMtx *m) { (void)m; }
static inline void enlng_mtx_destroy(EnlngMtx *m) { (void)m; }
static inline void enlng_mtx_lock(EnlngMtx *m) { (void)m; }
static inline void enlng_mtx_unlock(EnlngMtx *m) { (void)m; }
static inline void enlng_cond_init(EnlngCond *c) { (void)c; }
static inline void enlng_cond_destroy(EnlngCond *c) { (void)c; }
static inline void enlng_cond_wait(EnlngCond *c, EnlngMtx *m) {
  (void)c;
  (void)m;
}
static inline bool enlng_cond_timedwait(EnlngCond *c, EnlngMtx *m, int64_t ms) {
  (void)c;
  (void)m;
  (void)ms;
  return false;
}
static inline void enlng_cond_signal(EnlngCond *c) { (void)c; }
static inline void enlng_cond_broadcast(EnlngCond *c) { (void)c; }

static inline uint64_t enlng_mono_ms(void) {
  return (uint64_t)time(NULL) * 1000ULL;
}

#endif

/* =====================================================================
 * 2. LOCK HIERARCHY INSTANCES & ONE-TIME INIT
 * ===================================================================== */

static EnlngMtx enlng_gc_coord_mtx; /* L1: STW coordination & thread registry */
static EnlngMtx enlng_heap_mtx;     /* L2: GC linked list & GC counters */
static EnlngCond enlng_gc_cv;       /* L1 condvar: safepoints & resume */

static EnlngMtx enlng_select_mtx;   /* L3: channel_select notification seq */
static EnlngCond enlng_select_cv;
static uint64_t enlng_select_seq = 0;

static EnlngMtx enlng_task_any_mtx; /* L3: await_any notification seq */
static EnlngCond enlng_task_any_cv;
static uint64_t enlng_task_any_seq = 0;

static EnlngMtx enlng_chan_tbl_mtx; /* L3: channel handle table */
static EnlngMtx enlng_mtx_tbl_mtx;  /* L3: user mutex handle table */
static EnlngMtx enlng_atom_tbl_mtx; /* L3: atomic handle table */
static EnlngMtx enlng_task_tbl_mtx; /* L3: task handle table */

static void enlng_conc_do_init(void) {
#if defined(_WIN32)
  enlng_win_load_cv_procs();
#endif
  enlng_mtx_init(&enlng_gc_coord_mtx);
  enlng_mtx_init(&enlng_heap_mtx);
  enlng_cond_init(&enlng_gc_cv);
  enlng_mtx_init(&enlng_select_mtx);
  enlng_cond_init(&enlng_select_cv);
  enlng_mtx_init(&enlng_task_any_mtx);
  enlng_cond_init(&enlng_task_any_cv);
  enlng_mtx_init(&enlng_chan_tbl_mtx);
  enlng_mtx_init(&enlng_mtx_tbl_mtx);
  enlng_mtx_init(&enlng_atom_tbl_mtx);
  enlng_mtx_init(&enlng_task_tbl_mtx);
  if (enlng_gc_stress < 0) {
    const char *e = getenv("ENLNG_GC_STRESS");
    enlng_gc_stress = (e && e[0] == '1') ? 1 : 0;
  }
}

#if defined(_WIN32)
static LONG enlng_conc_init_state = 0;
static inline void enlng_conc_init(void) {
  if (InterlockedCompareExchange(&enlng_conc_init_state, 0, 0) == 2)
    return;
  if (InterlockedCompareExchange(&enlng_conc_init_state, 1, 0) == 0) {
    enlng_conc_do_init();
    InterlockedExchange(&enlng_conc_init_state, 2);
  } else {
    while (InterlockedCompareExchange(&enlng_conc_init_state, 0, 0) != 2)
      Sleep(0);
  }
}
#elif !defined(__EMSCRIPTEN__)
static pthread_once_t enlng_conc_once = PTHREAD_ONCE_INIT;
static int enlng_conc_inited_fast = 0;
static inline void enlng_conc_init(void) {
#if defined(__GNUC__) || defined(__clang__)
  if (__builtin_expect(__atomic_load_n(&enlng_conc_inited_fast, __ATOMIC_ACQUIRE), 1))
    return;
#endif
  pthread_once(&enlng_conc_once, enlng_conc_do_init);
#if defined(__GNUC__) || defined(__clang__)
  __atomic_store_n(&enlng_conc_inited_fast, 1, __ATOMIC_RELEASE);
#endif
}
#else
static int enlng_conc_inited_fast = 0;
static inline void enlng_conc_init(void) {
  if (!enlng_conc_inited_fast) {
    enlng_conc_do_init();
    enlng_conc_inited_fast = 1;
  }
}
#endif

static inline void enlng_conc_enable_mt(void) {
#if defined(__GNUC__) || defined(__clang__)
  __atomic_store_n(&enlng_mt_active, 1, __ATOMIC_RELEASE);
#else
  enlng_mt_active = 1;
#endif
  enlng_conc_init();
}

static void enlng_heap_lock(void) {
  if (!enlng_mt_active)
    return;
  enlng_conc_init();
  enlng_mtx_lock(&enlng_heap_mtx);
}

static void enlng_heap_unlock(void) {
  if (!enlng_mt_active)
    return;
  enlng_mtx_unlock(&enlng_heap_mtx);
}

/* =====================================================================
 * 3. STW SAFEPOINT GC + UNIFIED THREAD REGISTRY
 * ===================================================================== */

typedef void (*EnlngThreadMarkFn)(void *ctx);

typedef struct EnlngThread {
  struct EnlngThread *next;
  EnlngThreadMarkFn mark_fn;
  void *ctx;
  EnlngRootFrame *saved_native_roots;
  int parked;
  int in_safepoint;
  int park_depth;
  int native_enter_depth;
} EnlngThread;

static EnlngThread *enlng_thread_list = NULL;
static ENLNG_TLS EnlngThread *enlng_cur_thread = NULL;

static int enlng_stw_requested = 0;
static int enlng_stw_in_progress = 0;

static void enlng_gc_mark_root_frames(EnlngRootFrame *head) {
  for (EnlngRootFrame *f = head; f; f = f->prev) {
    if (f->slots) {
      for (int j = 0; j < f->count; j++) {
        if (f->slots[j])
          enlng_gc_mark_val(*f->slots[j]);
      }
    }
  }
}

static void enlng_native_mark_thread_roots(void *ctx) {
  (void)ctx;
  /* Native shadow root frames are automatically marked via
     t->saved_native_roots for every registered thread during STW GC. */
}

static EnlngThread *enlng_thread_register(EnlngThreadMarkFn mark_fn, void *ctx) {
  enlng_conc_init();
  EnlngThread *t = (EnlngThread *)calloc(1, sizeof(EnlngThread));
  if (!t)
    enlng_out_of_memory(sizeof(EnlngThread));
  t->mark_fn = mark_fn;
  t->ctx = ctx;
  t->saved_native_roots = enlng_native_roots;
  enlng_mtx_lock(&enlng_gc_coord_mtx);
  while (enlng_stw_in_progress)
    enlng_cond_wait(&enlng_gc_cv, &enlng_gc_coord_mtx);
  t->next = enlng_thread_list;
  enlng_thread_list = t;
  enlng_mtx_unlock(&enlng_gc_coord_mtx);
  enlng_cur_thread = t;
  return t;
}

static void enlng_thread_unregister(EnlngThread *t) {
  if (!t)
    return;
  enlng_conc_init();
  t->saved_native_roots = enlng_native_roots;
  enlng_mtx_lock(&enlng_gc_coord_mtx);
  if (enlng_stw_in_progress) {
    t->in_safepoint = 1;
    enlng_cond_broadcast(&enlng_gc_cv);
    while (enlng_stw_in_progress)
      enlng_cond_wait(&enlng_gc_cv, &enlng_gc_coord_mtx);
  }
  EnlngThread **link = &enlng_thread_list;
  while (*link) {
    if (*link == t) {
      *link = t->next;
      break;
    }
    link = &(*link)->next;
  }
  enlng_cond_broadcast(&enlng_gc_cv);
  enlng_mtx_unlock(&enlng_gc_coord_mtx);
  if (enlng_cur_thread == t)
    enlng_cur_thread = NULL;
  free(t);
}

static void enlng_native_thread_enter(void) {
  enlng_conc_init();
  EnlngThread *t = enlng_cur_thread;
  if (t) {
    t->native_enter_depth++;
    return;
  }
  t = enlng_thread_register(enlng_native_mark_thread_roots, NULL);
  t->native_enter_depth = 1;
}

static void enlng_native_thread_leave(void) {
  EnlngThread *t = enlng_cur_thread;
  if (!t)
    return;
  if (t->native_enter_depth > 1) {
    t->native_enter_depth--;
    return;
  }
  t->native_enter_depth = 0;
  enlng_thread_unregister(t);
}

static void enlng_thread_park(void) {
  EnlngThread *t = enlng_cur_thread;
  if (!t)
    return;
  if (t->park_depth > 0) {
    t->park_depth++;
    return;
  }
  t->park_depth = 1;
  t->saved_native_roots = enlng_native_roots;
  enlng_mtx_lock(&enlng_gc_coord_mtx);
  t->parked = 1;
  enlng_cond_broadcast(&enlng_gc_cv);
  enlng_mtx_unlock(&enlng_gc_coord_mtx);
}

static void enlng_thread_unpark(void) {
  EnlngThread *t = enlng_cur_thread;
  if (!t)
    return;
  if (t->park_depth > 1) {
    t->park_depth--;
    return;
  }
  enlng_mtx_lock(&enlng_gc_coord_mtx);
  while (enlng_stw_in_progress)
    enlng_cond_wait(&enlng_gc_cv, &enlng_gc_coord_mtx);
  t->parked = 0;
  t->park_depth = 0;
  enlng_mtx_unlock(&enlng_gc_coord_mtx);
}

static void enlng_gc_safepoint_slow(void) {
  enlng_conc_init();
  EnlngThread *self = enlng_cur_thread;
  if (self)
    self->saved_native_roots = enlng_native_roots;
  enlng_mtx_lock(&enlng_gc_coord_mtx);
  if (self) {
    self->in_safepoint = 1;
    enlng_cond_broadcast(&enlng_gc_cv);
  }
  while (enlng_stw_in_progress)
    enlng_cond_wait(&enlng_gc_cv, &enlng_gc_coord_mtx);
  if (self)
    self->in_safepoint = 0;
  enlng_mtx_unlock(&enlng_gc_coord_mtx);
}

static inline void enlng_gc_safepoint(void) {
#if defined(__EMSCRIPTEN__)
  return;
#elif defined(__GNUC__) || defined(__clang__)
  if (__builtin_expect(!enlng_mt_active, 1))
    return;
  if (__builtin_expect(__atomic_load_n(&enlng_stw_requested, __ATOMIC_RELAXED) != 0, 0))
    enlng_gc_safepoint_slow();
#else
  if (!enlng_mt_active)
    return;
  if (*(volatile int *)&enlng_stw_requested != 0)
    enlng_gc_safepoint_slow();
#endif
}

static void enlng_gc_collect_stw(void) {
  enlng_conc_init();
  EnlngThread *self = enlng_cur_thread;
  if (self)
    self->saved_native_roots = enlng_native_roots;

  enlng_mtx_lock(&enlng_gc_coord_mtx); /* L1 */

  if (enlng_stw_in_progress) {
    if (self) {
      self->in_safepoint = 1;
      enlng_cond_broadcast(&enlng_gc_cv);
    }
    while (enlng_stw_in_progress)
      enlng_cond_wait(&enlng_gc_cv, &enlng_gc_coord_mtx);
    if (self)
      self->in_safepoint = 0;
    enlng_mtx_unlock(&enlng_gc_coord_mtx);
    return;
  }

  if (!enlng_gc_due()) {
    enlng_mtx_unlock(&enlng_gc_coord_mtx);
    return;
  }

  enlng_stw_in_progress = 1;
#if defined(__GNUC__) || defined(__clang__)
  __atomic_store_n(&enlng_stw_requested, 1, __ATOMIC_RELEASE);
#else
  *(volatile int *)&enlng_stw_requested = 1;
#endif
  if (self)
    self->in_safepoint = 1;

  for (;;) {
    bool all_stopped = true;
    for (EnlngThread *t = enlng_thread_list; t; t = t->next) {
      if (t != self && !t->parked && !t->in_safepoint) {
        all_stopped = false;
        break;
      }
    }
    if (all_stopped)
      break;
    enlng_cond_wait(&enlng_gc_cv, &enlng_gc_coord_mtx);
  }

  enlng_mtx_lock(&enlng_heap_mtx); /* L2 */

  if (enlng_native_globals) {
    for (int i = 0; i < enlng_native_global_count; i++) {
      if (enlng_native_globals[i])
        enlng_gc_mark_val(*enlng_native_globals[i]);
    }
  }
  for (EnlngThread *t = enlng_thread_list; t; t = t->next) {
    if (t->mark_fn)
      t->mark_fn(t->ctx);
    enlng_gc_mark_root_frames(t->saved_native_roots);
  }
  if (!self)
    enlng_gc_mark_root_frames(enlng_native_roots);
  enlng_gc_mark_runtime_roots();
  enlng_gc_sweep();

  enlng_mtx_unlock(&enlng_heap_mtx); /* L2 */

#if defined(__GNUC__) || defined(__clang__)
  __atomic_store_n(&enlng_stw_requested, 0, __ATOMIC_RELEASE);
#else
  *(volatile int *)&enlng_stw_requested = 0;
#endif
  enlng_stw_in_progress = 0;
  if (self)
    self->in_safepoint = 0;
  enlng_cond_broadcast(&enlng_gc_cv);
  enlng_mtx_unlock(&enlng_gc_coord_mtx); /* L1 */
}

/* =====================================================================
 * 4. CHANNELS, MUTEXES, ATOMICS, TASKS & POOLS
 * ===================================================================== */

typedef struct {
  EnlngMtx mtx;
  EnlngCond cv_not_empty;
  EnlngCond cv_not_full;
  EnlngVal *queue;
  int cap;  /* 0 = unbounded, >0 = bounded */
  int qcap; /* allocated ring buffer capacity */
  int head;
  int count;
  int closed;
} EnlngChannel;

static EnlngChannel **enlng_chan_tbl = NULL;
static int enlng_chan_count = 0;
static int enlng_chan_cap = 0;

static EnlngChannel *enlng_chan_lookup(const char *who, EnlngVal ch_val) {
  if (ch_val.type != ENLNG_VAL_INT) {
    char msg[160];
    snprintf(msg, sizeof(msg), "'%s' needs a channel handle.", who);
    enlng_throw(msg);
  }
  int64_t id = ch_val.as.i;
  enlng_conc_init();
  enlng_mtx_lock(&enlng_chan_tbl_mtx);
  EnlngChannel *ch = (id >= 1 && id <= enlng_chan_count) ? enlng_chan_tbl[id - 1] : NULL;
  enlng_mtx_unlock(&enlng_chan_tbl_mtx);
  if (!ch) {
    char msg[160];
    snprintf(msg, sizeof(msg), "'%s': invalid channel handle.", who);
    enlng_throw(msg);
  }
  return ch;
}

static inline void enlng_select_notify(void) {
  enlng_mtx_lock(&enlng_select_mtx);
  enlng_select_seq++;
  enlng_cond_broadcast(&enlng_select_cv);
  enlng_mtx_unlock(&enlng_select_mtx);
}

static inline EnlngVal enlng_builtin_channel(EnlngVal cap_val) {
  if (cap_val.type != ENLNG_VAL_INT || cap_val.as.i < 0)
    enlng_throw("'channel' needs a whole number capacity >= 0 (0 for unbounded).");
  if (cap_val.as.i > 1048576)
    enlng_throw("'channel' capacity exceeds 1048576.");
  int cap = (int)cap_val.as.i;
  int qcap = cap > 0 ? cap : 16;
  enlng_conc_init();
  EnlngChannel *ch = (EnlngChannel *)calloc(1, sizeof(EnlngChannel));
  if (!ch)
    enlng_out_of_memory(sizeof(EnlngChannel));
  ch->queue = (EnlngVal *)malloc(sizeof(EnlngVal) * (size_t)qcap);
  if (!ch->queue) {
    free(ch);
    enlng_out_of_memory(sizeof(EnlngVal) * (size_t)qcap);
  }
  ch->cap = cap;
  ch->qcap = qcap;
  enlng_mtx_init(&ch->mtx);
  enlng_cond_init(&ch->cv_not_empty);
  enlng_cond_init(&ch->cv_not_full);

  enlng_mtx_lock(&enlng_chan_tbl_mtx);
  if (enlng_chan_count >= enlng_chan_cap) {
    int nc = enlng_chan_cap ? enlng_chan_cap * 2 : 64;
    EnlngChannel **nt = (EnlngChannel **)realloc(
        enlng_chan_tbl, sizeof(EnlngChannel *) * (size_t)nc);
    if (!nt) {
      enlng_mtx_unlock(&enlng_chan_tbl_mtx);
      free(ch->queue);
      free(ch);
      enlng_out_of_memory(sizeof(EnlngChannel *) * (size_t)nc);
    }
    enlng_chan_tbl = nt;
    enlng_chan_cap = nc;
  }
  enlng_chan_tbl[enlng_chan_count++] = ch;
  int64_t id = (int64_t)enlng_chan_count;
  enlng_mtx_unlock(&enlng_chan_tbl_mtx);
  return enlng_make_int(id);
}

static inline EnlngVal enlng_builtin_channel_send(EnlngVal ch_val, EnlngVal val) {
  EnlngVal *slots[2] = { &ch_val, &val };
  EnlngRootFrame rf = { enlng_native_roots, slots, 2 };
  enlng_native_roots = &rf;

  EnlngChannel *ch = enlng_chan_lookup("channel_send", ch_val);
  enlng_str_mark_shared(val);

  enlng_mtx_lock(&ch->mtx);
#if defined(__EMSCRIPTEN__)
  if (!ch->closed && ch->cap > 0 && ch->count >= ch->cap) {
    enlng_mtx_unlock(&ch->mtx);
    enlng_native_roots = rf.prev;
    enlng_throw("channel_send: bounded channel is full (cannot block in single-threaded browser mode).");
  }
#endif
  while (!ch->closed && ch->cap > 0 && ch->count >= ch->cap) {
    enlng_mtx_unlock(&ch->mtx);
    enlng_thread_park();
    enlng_mtx_lock(&ch->mtx);
    if (!ch->closed && ch->count >= ch->cap)
      enlng_cond_wait(&ch->cv_not_full, &ch->mtx);
    enlng_mtx_unlock(&ch->mtx);
    enlng_thread_unpark();
    enlng_mtx_lock(&ch->mtx);
  }
  if (ch->closed) {
    enlng_mtx_unlock(&ch->mtx);
    enlng_native_roots = rf.prev;
    enlng_throw("Cannot send on a closed channel.");
  }
  if (ch->cap == 0 && ch->count >= ch->qcap) {
    int nqcap = ch->qcap * 2;
    EnlngVal *nq = (EnlngVal *)malloc(sizeof(EnlngVal) * (size_t)nqcap);
    if (!nq) {
      enlng_mtx_unlock(&ch->mtx);
      enlng_native_roots = rf.prev;
      enlng_out_of_memory(sizeof(EnlngVal) * (size_t)nqcap);
    }
    for (int i = 0; i < ch->count; i++)
      nq[i] = ch->queue[(ch->head + i) % ch->qcap];
    free(ch->queue);
    ch->queue = nq;
    ch->qcap = nqcap;
    ch->head = 0;
  }
  int tail = (ch->head + ch->count) % ch->qcap;
  ch->queue[tail] = val;
  ch->count++;
  enlng_cond_signal(&ch->cv_not_empty);
  enlng_mtx_unlock(&ch->mtx);

  enlng_select_notify();
  enlng_native_roots = rf.prev;
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_channel_recv(EnlngVal ch_val) {
  EnlngVal *slots[1] = { &ch_val };
  EnlngRootFrame rf = { enlng_native_roots, slots, 1 };
  enlng_native_roots = &rf;

  EnlngChannel *ch = enlng_chan_lookup("channel_recv", ch_val);
  enlng_mtx_lock(&ch->mtx);
#if defined(__EMSCRIPTEN__)
  if (ch->count == 0 && !ch->closed) {
    enlng_mtx_unlock(&ch->mtx);
    enlng_native_roots = rf.prev;
    enlng_throw("channel_recv: channel is empty (cannot block in single-threaded browser mode).");
  }
#endif
  while (ch->count == 0 && !ch->closed) {
    enlng_mtx_unlock(&ch->mtx);
    enlng_thread_park();
    enlng_mtx_lock(&ch->mtx);
    if (ch->count == 0 && !ch->closed)
      enlng_cond_wait(&ch->cv_not_empty, &ch->mtx);
    enlng_mtx_unlock(&ch->mtx);
    enlng_thread_unpark();
    enlng_mtx_lock(&ch->mtx);
  }
  EnlngVal out = enlng_make_null();
  if (ch->count > 0) {
    out = ch->queue[ch->head];
    ch->head = (ch->head + 1) % ch->qcap;
    ch->count--;
    enlng_cond_signal(&ch->cv_not_full);
  }
  enlng_mtx_unlock(&ch->mtx);
  enlng_native_roots = rf.prev;
  return out;
}

static inline EnlngVal enlng_builtin_channel_try_recv(EnlngVal ch_val) {
  EnlngChannel *ch = enlng_chan_lookup("channel_try_recv", ch_val);
  EnlngVal val = enlng_make_null();
  bool ok = false;
  bool closed = false;

  enlng_mtx_lock(&ch->mtx);
  if (ch->count > 0) {
    val = ch->queue[ch->head];
    ch->head = (ch->head + 1) % ch->qcap;
    ch->count--;
    ok = true;
    enlng_cond_signal(&ch->cv_not_full);
  } else if (ch->closed) {
    closed = true;
  }
  enlng_mtx_unlock(&ch->mtx);

  EnlngVal *slots[1] = { &val };
  EnlngRootFrame rf = { enlng_native_roots, slots, 1 };
  enlng_native_roots = &rf;
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "ok", enlng_make_bool(ok));
  enlng_map_set(m, "value", val);
  enlng_map_set(m, "closed", enlng_make_bool(closed));
  enlng_native_roots = rf.prev;
  return m;
}

static inline EnlngVal enlng_builtin_channel_close(EnlngVal ch_val) {
  EnlngChannel *ch = enlng_chan_lookup("channel_close", ch_val);
  enlng_mtx_lock(&ch->mtx);
  ch->closed = 1;
  enlng_cond_broadcast(&ch->cv_not_empty);
  enlng_cond_broadcast(&ch->cv_not_full);
  enlng_mtx_unlock(&ch->mtx);
  enlng_select_notify();
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_channel_select(EnlngVal channels_val,
                                                    EnlngVal timeout_val) {
  if (channels_val.type != ENLNG_VAL_LIST || !channels_val.as.l)
    enlng_throw("'channel_select' needs a list of channels.");
  if (timeout_val.type != ENLNG_VAL_INT)
    enlng_throw("'channel_select' needs an integer timeout in milliseconds.");
  int64_t timeout_ms = timeout_val.as.i;

  EnlngVal *slots[2] = { &channels_val, NULL };
  EnlngVal got_val = enlng_make_null();
  slots[1] = &got_val;
  EnlngRootFrame rf = { enlng_native_roots, slots, 2 };
  enlng_native_roots = &rf;

  EnlngList *list = channels_val.as.l;
  int n = list->count;
  if (n == 0 && timeout_ms < 0) {
    enlng_native_roots = rf.prev;
    enlng_throw("'channel_select' cannot wait forever on an empty channel list.");
  }

  EnlngChannel *stack_chs[32];
  EnlngChannel **chs = (n <= 32) ? stack_chs
                                 : (EnlngChannel **)malloc(sizeof(EnlngChannel *) * (size_t)n);
  if (!chs) {
    enlng_native_roots = rf.prev;
    enlng_out_of_memory(sizeof(EnlngChannel *) * (size_t)n);
  }
  for (int i = 0; i < n; i++)
    chs[i] = enlng_chan_lookup("channel_select", list->items[i]);

  uint64_t start_ms = (timeout_ms > 0) ? enlng_mono_ms() : 0;

  for (;;) {
    enlng_mtx_lock(&enlng_select_mtx);
    uint64_t seq = enlng_select_seq;
    enlng_mtx_unlock(&enlng_select_mtx);

    /* First pass: prefer any channel with buffered data ready. */
    for (int i = 0; i < n; i++) {
      enlng_mtx_lock(&chs[i]->mtx);
      if (chs[i]->count > 0) {
        got_val = chs[i]->queue[chs[i]->head];
        chs[i]->head = (chs[i]->head + 1) % chs[i]->qcap;
        chs[i]->count--;
        enlng_cond_signal(&chs[i]->cv_not_full);
        enlng_mtx_unlock(&chs[i]->mtx);
        if (chs != stack_chs)
          free(chs);
        EnlngVal m = enlng_make_map(enlng_map_create());
        enlng_map_set(m, "index", enlng_make_int((int64_t)i));
        enlng_map_set(m, "value", got_val);
        enlng_map_set(m, "closed", enlng_make_bool(false));
        enlng_native_roots = rf.prev;
        return m;
      }
      enlng_mtx_unlock(&chs[i]->mtx);
    }

    /* Second pass: check if any channel is closed. */
    for (int i = 0; i < n; i++) {
      enlng_mtx_lock(&chs[i]->mtx);
      bool closed = (chs[i]->count == 0 && chs[i]->closed != 0);
      enlng_mtx_unlock(&chs[i]->mtx);
      if (closed) {
        if (chs != stack_chs)
          free(chs);
        EnlngVal m = enlng_make_map(enlng_map_create());
        enlng_map_set(m, "index", enlng_make_int((int64_t)i));
        enlng_map_set(m, "value", enlng_make_null());
        enlng_map_set(m, "closed", enlng_make_bool(true));
        enlng_native_roots = rf.prev;
        return m;
      }
    }

    if (timeout_ms == 0)
      break;
#if defined(__EMSCRIPTEN__)
    if (timeout_ms < 0) {
      if (chs != stack_chs)
        free(chs);
      enlng_native_roots = rf.prev;
      enlng_throw("channel_select: no channel ready (cannot block forever in single-threaded browser mode).");
    }
    break;
#endif

    int64_t rem = -1;
    if (timeout_ms > 0) {
      uint64_t elapsed = enlng_mono_ms() - start_ms;
      if (elapsed >= (uint64_t)timeout_ms)
        break;
      rem = (int64_t)((uint64_t)timeout_ms - elapsed);
    }

    enlng_thread_park();
    enlng_mtx_lock(&enlng_select_mtx);
    bool timed_out = false;
    if (enlng_select_seq == seq) {
      if (rem < 0)
        enlng_cond_wait(&enlng_select_cv, &enlng_select_mtx);
      else
        timed_out = !enlng_cond_timedwait(&enlng_select_cv, &enlng_select_mtx, rem);
    }
    enlng_mtx_unlock(&enlng_select_mtx);
    enlng_thread_unpark();

    if (timed_out && timeout_ms > 0) {
      /* Perform one final poll after wakeup/timeout before returning null. */
      uint64_t elapsed = enlng_mono_ms() - start_ms;
      if (elapsed >= (uint64_t)timeout_ms) {
        for (int i = 0; i < n; i++) {
          enlng_mtx_lock(&chs[i]->mtx);
          if (chs[i]->count > 0) {
            got_val = chs[i]->queue[chs[i]->head];
            chs[i]->head = (chs[i]->head + 1) % chs[i]->qcap;
            chs[i]->count--;
            enlng_cond_signal(&chs[i]->cv_not_full);
            enlng_mtx_unlock(&chs[i]->mtx);
            if (chs != stack_chs)
              free(chs);
            EnlngVal m = enlng_make_map(enlng_map_create());
            enlng_map_set(m, "index", enlng_make_int((int64_t)i));
            enlng_map_set(m, "value", got_val);
            enlng_map_set(m, "closed", enlng_make_bool(false));
            enlng_native_roots = rf.prev;
            return m;
          }
          bool closed = (chs[i]->closed != 0);
          enlng_mtx_unlock(&chs[i]->mtx);
          if (closed) {
            if (chs != stack_chs)
              free(chs);
            EnlngVal m = enlng_make_map(enlng_map_create());
            enlng_map_set(m, "index", enlng_make_int((int64_t)i));
            enlng_map_set(m, "value", enlng_make_null());
            enlng_map_set(m, "closed", enlng_make_bool(true));
            enlng_native_roots = rf.prev;
            return m;
          }
        }
        break;
      }
    }
  }

  if (chs != stack_chs)
    free(chs);
  enlng_native_roots = rf.prev;
  return enlng_make_null();
}

/* --- User Mutexes --- */
typedef struct {
  EnlngMtx mtx; /* L3 internal guard only */
  EnlngCond cv;
  int locked;
} EnlngUserMutex;

static EnlngUserMutex **enlng_umtx_tbl = NULL;
static int enlng_umtx_count = 0;
static int enlng_umtx_cap = 0;

static EnlngUserMutex *enlng_umtx_lookup(const char *who, EnlngVal mv) {
  if (mv.type != ENLNG_VAL_INT) {
    char msg[160];
    snprintf(msg, sizeof(msg), "'%s' needs a mutex handle.", who);
    enlng_throw(msg);
  }
  int64_t id = mv.as.i;
  enlng_conc_init();
  enlng_mtx_lock(&enlng_mtx_tbl_mtx);
  EnlngUserMutex *um = (id >= 1 && id <= enlng_umtx_count) ? enlng_umtx_tbl[id - 1] : NULL;
  enlng_mtx_unlock(&enlng_mtx_tbl_mtx);
  if (!um) {
    char msg[160];
    snprintf(msg, sizeof(msg), "'%s': invalid mutex handle.", who);
    enlng_throw(msg);
  }
  return um;
}

static inline EnlngVal enlng_builtin_mutex_new(void) {
  enlng_conc_init();
  EnlngUserMutex *um = (EnlngUserMutex *)calloc(1, sizeof(EnlngUserMutex));
  if (!um)
    enlng_out_of_memory(sizeof(EnlngUserMutex));
  enlng_mtx_init(&um->mtx);
  enlng_cond_init(&um->cv);
  enlng_mtx_lock(&enlng_mtx_tbl_mtx);
  if (enlng_umtx_count >= enlng_umtx_cap) {
    int nc = enlng_umtx_cap ? enlng_umtx_cap * 2 : 64;
    EnlngUserMutex **nt = (EnlngUserMutex **)realloc(
        enlng_umtx_tbl, sizeof(EnlngUserMutex *) * (size_t)nc);
    if (!nt) {
      enlng_mtx_unlock(&enlng_mtx_tbl_mtx);
      free(um);
      enlng_out_of_memory(sizeof(EnlngUserMutex *) * (size_t)nc);
    }
    enlng_umtx_tbl = nt;
    enlng_umtx_cap = nc;
  }
  enlng_umtx_tbl[enlng_umtx_count++] = um;
  int64_t id = (int64_t)enlng_umtx_count;
  enlng_mtx_unlock(&enlng_mtx_tbl_mtx);
  return enlng_make_int(id);
}

static inline EnlngVal enlng_builtin_mutex_lock(EnlngVal mv) {
  EnlngUserMutex *um = enlng_umtx_lookup("mutex_lock", mv);
  enlng_mtx_lock(&um->mtx);
#if defined(__EMSCRIPTEN__)
  if (um->locked) {
    enlng_mtx_unlock(&um->mtx);
    enlng_throw("mutex_lock: mutex already locked (cannot block in single-threaded browser mode).");
  }
#endif
  while (um->locked) {
    enlng_mtx_unlock(&um->mtx);
    enlng_thread_park();
    enlng_mtx_lock(&um->mtx);
    if (um->locked)
      enlng_cond_wait(&um->cv, &um->mtx);
    enlng_mtx_unlock(&um->mtx);
    enlng_thread_unpark();
    enlng_mtx_lock(&um->mtx);
  }
  um->locked = 1;
  enlng_mtx_unlock(&um->mtx);
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_mutex_unlock(EnlngVal mv) {
  EnlngUserMutex *um = enlng_umtx_lookup("mutex_unlock", mv);
  enlng_mtx_lock(&um->mtx);
  if (!um->locked) {
    enlng_mtx_unlock(&um->mtx);
    enlng_throw("mutex_unlock: mutex is not locked.");
  }
  um->locked = 0;
  enlng_cond_signal(&um->cv);
  enlng_mtx_unlock(&um->mtx);
  return enlng_make_null();
}

/* --- Atomics (64-bit lock-free on 64-bit targets, mutex-backed on 32-bit x86 so zero -latomic) --- */
#if !defined(__EMSCRIPTEN__) && (defined(__GNUC__) || defined(__clang__)) && \
    (defined(__x86_64__) || defined(_M_X64) || defined(__aarch64__) || \
     defined(_LP64) || defined(__LP64__))
#define ENLNG_ATOMIC_64_LOCKFREE 1
#else
#define ENLNG_ATOMIC_64_LOCKFREE 0
#endif

typedef struct {
  int64_t val;
#if !ENLNG_ATOMIC_64_LOCKFREE && !defined(__EMSCRIPTEN__)
  EnlngMtx mtx;
#endif
} EnlngAtomic;

static EnlngAtomic **enlng_atom_tbl = NULL;
static int enlng_atom_count = 0;
static int enlng_atom_cap = 0;

static EnlngAtomic *enlng_atom_lookup(const char *who, EnlngVal av) {
  if (av.type != ENLNG_VAL_INT) {
    char msg[160];
    snprintf(msg, sizeof(msg), "'%s' needs an atomic handle.", who);
    enlng_throw(msg);
  }
  int64_t id = av.as.i;
  enlng_conc_init();
  enlng_mtx_lock(&enlng_atom_tbl_mtx);
  EnlngAtomic *at = (id >= 1 && id <= enlng_atom_count) ? enlng_atom_tbl[id - 1] : NULL;
  enlng_mtx_unlock(&enlng_atom_tbl_mtx);
  if (!at) {
    char msg[160];
    snprintf(msg, sizeof(msg), "'%s': invalid atomic handle.", who);
    enlng_throw(msg);
  }
  return at;
}

static inline EnlngVal enlng_builtin_atomic_new(EnlngVal init_val) {
  if (init_val.type != ENLNG_VAL_INT)
    enlng_throw("'atomic_new' needs a whole number initial value.");
  enlng_conc_init();
  EnlngAtomic *at = (EnlngAtomic *)calloc(1, sizeof(EnlngAtomic));
  if (!at)
    enlng_out_of_memory(sizeof(EnlngAtomic));
  at->val = init_val.as.i;
#if !ENLNG_ATOMIC_64_LOCKFREE && !defined(__EMSCRIPTEN__)
  enlng_mtx_init(&at->mtx);
#endif
  enlng_mtx_lock(&enlng_atom_tbl_mtx);
  if (enlng_atom_count >= enlng_atom_cap) {
    int nc = enlng_atom_cap ? enlng_atom_cap * 2 : 64;
    EnlngAtomic **nt = (EnlngAtomic **)realloc(
        enlng_atom_tbl, sizeof(EnlngAtomic *) * (size_t)nc);
    if (!nt) {
      enlng_mtx_unlock(&enlng_atom_tbl_mtx);
      free(at);
      enlng_out_of_memory(sizeof(EnlngAtomic *) * (size_t)nc);
    }
    enlng_atom_tbl = nt;
    enlng_atom_cap = nc;
  }
  enlng_atom_tbl[enlng_atom_count++] = at;
  int64_t id = (int64_t)enlng_atom_count;
  enlng_mtx_unlock(&enlng_atom_tbl_mtx);
  return enlng_make_int(id);
}

static inline EnlngVal enlng_builtin_atomic_load(EnlngVal av) {
  EnlngAtomic *at = enlng_atom_lookup("atomic_load", av);
#if defined(__EMSCRIPTEN__)
  return enlng_make_int(at->val);
#elif ENLNG_ATOMIC_64_LOCKFREE
  return enlng_make_int(__atomic_load_n(&at->val, __ATOMIC_SEQ_CST));
#else
  enlng_mtx_lock(&at->mtx);
  int64_t v = at->val;
  enlng_mtx_unlock(&at->mtx);
  return enlng_make_int(v);
#endif
}

static inline EnlngVal enlng_builtin_atomic_store(EnlngVal av, EnlngVal vv) {
  if (vv.type != ENLNG_VAL_INT)
    enlng_throw("'atomic_store' needs a whole number value.");
  EnlngAtomic *at = enlng_atom_lookup("atomic_store", av);
#if defined(__EMSCRIPTEN__)
  at->val = vv.as.i;
#elif ENLNG_ATOMIC_64_LOCKFREE
  __atomic_store_n(&at->val, vv.as.i, __ATOMIC_SEQ_CST);
#else
  enlng_mtx_lock(&at->mtx);
  at->val = vv.as.i;
  enlng_mtx_unlock(&at->mtx);
#endif
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_atomic_add(EnlngVal av, EnlngVal delta_val) {
  if (delta_val.type != ENLNG_VAL_INT)
    enlng_throw("'atomic_add' needs a whole number delta.");
  EnlngAtomic *at = enlng_atom_lookup("atomic_add", av);
#if defined(__EMSCRIPTEN__)
  at->val += delta_val.as.i;
  return enlng_make_int(at->val);
#elif ENLNG_ATOMIC_64_LOCKFREE
  int64_t nv = __atomic_add_fetch(&at->val, delta_val.as.i, __ATOMIC_SEQ_CST);
  return enlng_make_int(nv);
#else
  enlng_mtx_lock(&at->mtx);
  at->val += delta_val.as.i;
  int64_t nv = at->val;
  enlng_mtx_unlock(&at->mtx);
  return enlng_make_int(nv);
#endif
}

static inline EnlngVal enlng_builtin_atomic_cas(EnlngVal av, EnlngVal exp_val,
                                                EnlngVal des_val) {
  if (exp_val.type != ENLNG_VAL_INT || des_val.type != ENLNG_VAL_INT)
    enlng_throw("'atomic_cas' needs whole numbers for expected and desired values.");
  EnlngAtomic *at = enlng_atom_lookup("atomic_cas", av);
  int64_t expected = exp_val.as.i;
  int64_t desired = des_val.as.i;
#if defined(__EMSCRIPTEN__)
  if (at->val == expected) {
    at->val = desired;
    return enlng_make_bool(true);
  }
  return enlng_make_bool(false);
#elif ENLNG_ATOMIC_64_LOCKFREE
  bool ok = __atomic_compare_exchange_n(&at->val, &expected, desired, false,
                                        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
  return enlng_make_bool(ok);
#else
  enlng_mtx_lock(&at->mtx);
  bool ok = false;
  if (at->val == expected) {
    at->val = desired;
    ok = true;
  }
  enlng_mtx_unlock(&at->mtx);
  return enlng_make_bool(ok);
#endif
}

/* --- Tasks, Pools, cpu_count, await_all, await_any, run_together --- */
static EnlngVal (*enlng_thread_call_hook)(EnlngVal f, char *err, size_t errsz,
                                          int *failed) = NULL;

#ifndef ENLNG_THREAD_STACK
#define ENLNG_THREAD_STACK ((size_t)8 * 1024 * 1024)
#endif

typedef struct {
  EnlngMtx mtx;
  EnlngCond cv;
  EnlngVal fn;
  EnlngVal result;
  int done;
  int failed;
  char err[512];
} EnlngTask;

static EnlngTask **enlng_task_tbl = NULL;
static int enlng_task_count = 0;
static int enlng_task_cap = 0;

static EnlngTask *enlng_task_lookup(const char *who, EnlngVal tv) {
  if (tv.type != ENLNG_VAL_INT) {
    char msg[160];
    snprintf(msg, sizeof(msg), "'%s' needs a task handle.", who);
    enlng_throw(msg);
  }
  int64_t id = tv.as.i;
  enlng_conc_init();
  enlng_mtx_lock(&enlng_task_tbl_mtx);
  EnlngTask *tk = (id >= 1 && id <= enlng_task_count) ? enlng_task_tbl[id - 1] : NULL;
  enlng_mtx_unlock(&enlng_task_tbl_mtx);
  if (!tk) {
    char msg[160];
    snprintf(msg, sizeof(msg), "'%s': invalid task handle.", who);
    enlng_throw(msg);
  }
  return tk;
}

static inline void enlng_task_any_notify(void) {
  enlng_mtx_lock(&enlng_task_any_mtx);
  enlng_task_any_seq++;
  enlng_cond_broadcast(&enlng_task_any_cv);
  enlng_mtx_unlock(&enlng_task_any_mtx);
}

static ENLNG_TLS EnlngVal *enlng_thread_out_slot = NULL;
static ENLNG_TLS EnlngMtx *enlng_thread_out_mtx = NULL;

static inline void enlng_thread_publish_ret(EnlngVal r) {
  enlng_str_mark_shared(r);
  if (enlng_thread_out_slot) {
    if (enlng_thread_out_mtx)
      enlng_mtx_lock(enlng_thread_out_mtx);
    *enlng_thread_out_slot = r;
    if (enlng_thread_out_mtx)
      enlng_mtx_unlock(enlng_thread_out_mtx);
  }
}

static void enlng_exec_fn_isolated(EnlngVal fn, EnlngVal *out_slot, EnlngMtx *out_mtx,
                                   int *out_failed, char *err_buf, size_t err_sz) {
  EnlngVal r = enlng_make_null();
  int failed = 0;
  if (enlng_thread_call_hook) {
    enlng_thread_out_slot = out_slot;
    enlng_thread_out_mtx = out_mtx;
    r = enlng_thread_call_hook(fn, err_buf, err_sz, &failed);
    (void)r;
    enlng_thread_out_slot = NULL;
    enlng_thread_out_mtx = NULL;
  } else {
    enlng_native_thread_enter();
    EnlngVal *slots[1] = { &r };
    EnlngRootFrame rf = { enlng_native_roots, slots, 1 };
    enlng_native_roots = &rf;
    int saved = enlng_try_stack.eg_depth;
    EnlngRootFrame * volatile saved_roots = enlng_native_roots;
    int saved_trace = enlng_trace_depth();
    if (saved >= ENLNG_MAX_TRY) {
      failed = 1;
      snprintf(err_buf, err_sz, "Too many 'try' blocks inside each other.");
    } else {
      enlng_try_stack.eg_depth = saved + 1;
      if (setjmp(enlng_try_stack.eg_jb[saved]) == 0) {
        r = enlng_call_hook(fn, 0, NULL);
      } else {
        failed = 1;
        snprintf(err_buf, err_sz, "%s", enlng_try_stack.eg_msg);
      }
      enlng_try_stack.eg_depth = saved;
      enlng_native_roots = saved_roots;
      enlng_trace_restore(saved_trace);
    }
    enlng_str_mark_shared(r);
    if (out_slot) {
      if (out_mtx)
        enlng_mtx_lock(out_mtx);
      *out_slot = r;
      if (out_mtx)
        enlng_mtx_unlock(out_mtx);
    }
    enlng_native_roots = rf.prev;
    enlng_native_thread_leave();
  }
  *out_failed = failed;
}

static void enlng_task_run(EnlngTask *tk) {
  int failed = 0;
  char err[512];
  err[0] = '\0';
  enlng_exec_fn_isolated(tk->fn, &tk->result, &tk->mtx, &failed, err, sizeof(err));

  enlng_mtx_lock(&tk->mtx);
  tk->failed = failed;
  if (failed)
    snprintf(tk->err, sizeof(tk->err), "%s", err);
  tk->done = 1;
  enlng_cond_broadcast(&tk->cv);
  enlng_mtx_unlock(&tk->mtx);

  enlng_task_any_notify();
}

#if defined(_WIN32)
static DWORD WINAPI enlng_task_thread(LPVOID arg) {
  enlng_task_run((EnlngTask *)arg);
  return 0;
}
#elif !defined(__EMSCRIPTEN__)
static void *enlng_task_thread(void *arg) {
  enlng_task_run((EnlngTask *)arg);
  return NULL;
}
#endif

static inline EnlngVal enlng_builtin_cpu_count(void) {
#if defined(_WIN32)
  SYSTEM_INFO si;
  GetSystemInfo(&si);
  int64_t n = si.dwNumberOfProcessors > 0 ? (int64_t)si.dwNumberOfProcessors : 1;
  return enlng_make_int(n);
#elif defined(__EMSCRIPTEN__)
  return enlng_make_int(1);
#else
  long n = sysconf(_SC_NPROCESSORS_ONLN);
  return enlng_make_int(n > 0 ? (int64_t)n : 1);
#endif
}

static inline EnlngVal enlng_builtin_spawn_task(EnlngVal fn) {
  if (fn.type != ENLNG_VAL_FUNC || !fn.as.fn)
    enlng_throw("'spawn_task' needs a function.");
  if (!enlng_call_hook && !enlng_thread_call_hook)
    enlng_throw("'spawn_task' is not available here.");

  EnlngVal *slots[1] = { &fn };
  EnlngRootFrame rf = { enlng_native_roots, slots, 1 };
  enlng_native_roots = &rf;

  enlng_conc_init();
  enlng_str_mark_shared(fn);

  EnlngTask *tk = (EnlngTask *)calloc(1, sizeof(EnlngTask));
  if (!tk) {
    enlng_native_roots = rf.prev;
    enlng_out_of_memory(sizeof(EnlngTask));
  }
  enlng_mtx_init(&tk->mtx);
  enlng_cond_init(&tk->cv);
  tk->fn = fn;
  tk->result = enlng_make_null();

  enlng_mtx_lock(&enlng_task_tbl_mtx);
  if (enlng_task_count >= enlng_task_cap) {
    int nc = enlng_task_cap ? enlng_task_cap * 2 : 64;
    EnlngTask **nt = (EnlngTask **)realloc(
        enlng_task_tbl, sizeof(EnlngTask *) * (size_t)nc);
    if (!nt) {
      enlng_mtx_unlock(&enlng_task_tbl_mtx);
      enlng_native_roots = rf.prev;
      free(tk);
      enlng_out_of_memory(sizeof(EnlngTask *) * (size_t)nc);
    }
    enlng_task_tbl = nt;
    enlng_task_cap = nc;
  }
  enlng_task_tbl[enlng_task_count++] = tk;
  int64_t id = (int64_t)enlng_task_count;
  enlng_mtx_unlock(&enlng_task_tbl_mtx);

  fflush(stdout);
  enlng_conc_enable_mt();
#if defined(__EMSCRIPTEN__)
  enlng_task_run(tk);
#elif defined(_WIN32)
  HANDLE h = CreateThread(NULL, ENLNG_THREAD_STACK, enlng_task_thread, tk,
                          STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
  if (h)
    CloseHandle(h);
  else
    enlng_task_run(tk);
#else
  pthread_t pt;
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, ENLNG_THREAD_STACK);
  if (pthread_create(&pt, &attr, enlng_task_thread, tk) == 0)
    pthread_detach(pt);
  else
    enlng_task_run(tk);
  pthread_attr_destroy(&attr);
#endif

  enlng_native_roots = rf.prev;
  return enlng_make_int(id);
}

static inline EnlngVal enlng_builtin_task_join(EnlngVal tv) {
  EnlngVal *slots[1] = { &tv };
  EnlngRootFrame rf = { enlng_native_roots, slots, 1 };
  enlng_native_roots = &rf;

  EnlngTask *tk = enlng_task_lookup("task_join", tv);
  enlng_mtx_lock(&tk->mtx);
#if defined(__EMSCRIPTEN__)
  if (!tk->done) {
    enlng_mtx_unlock(&tk->mtx);
    enlng_native_roots = rf.prev;
    enlng_throw("task_join: task is not done (cannot block in single-threaded browser mode).");
  }
#endif
  while (!tk->done) {
    enlng_mtx_unlock(&tk->mtx);
    enlng_thread_park();
    enlng_mtx_lock(&tk->mtx);
    if (!tk->done)
      enlng_cond_wait(&tk->cv, &tk->mtx);
    enlng_mtx_unlock(&tk->mtx);
    enlng_thread_unpark();
    enlng_mtx_lock(&tk->mtx);
  }
  int failed = tk->failed;
  char err[512];
  if (failed)
    snprintf(err, sizeof(err), "%s", tk->err);
  EnlngVal res = tk->result;
  enlng_mtx_unlock(&tk->mtx);

  enlng_native_roots = rf.prev;
  if (failed)
    enlng_throw(err);
  return res;
}

static inline EnlngVal enlng_builtin_task_done(EnlngVal tv) {
  EnlngTask *tk = enlng_task_lookup("task_done", tv);
  enlng_mtx_lock(&tk->mtx);
  int done = tk->done;
  enlng_mtx_unlock(&tk->mtx);
  return enlng_make_bool(done != 0);
}

static inline EnlngVal enlng_builtin_await_all(EnlngVal tasks_val) {
  if (tasks_val.type != ENLNG_VAL_LIST || !tasks_val.as.l)
    enlng_throw("'await_all' needs a list of task handles.");
  int n = tasks_val.as.l->count;
  EnlngList *out = enlng_list_create();
  for (int i = 0; i < n; i++)
    enlng_list_push(out, enlng_make_null());
  EnlngVal outv = enlng_make_list(out);

  EnlngVal *slots[2] = { &tasks_val, &outv };
  EnlngRootFrame rf = { enlng_native_roots, slots, 2 };
  enlng_native_roots = &rf;

  for (int i = 0; i < n; i++) {
    EnlngVal r = enlng_builtin_task_join(tasks_val.as.l->items[i]);
    enlng_str_mark_shared(r);
    out->items[i] = r;
  }

  enlng_native_roots = rf.prev;
  return outv;
}

static inline EnlngVal enlng_builtin_await_any(EnlngVal tasks_val) {
  if (tasks_val.type != ENLNG_VAL_LIST || !tasks_val.as.l)
    enlng_throw("'await_any' needs a list of task handles.");
  int n = tasks_val.as.l->count;
  if (n == 0)
    enlng_throw("'await_any' needs at least one task handle.");

  EnlngVal got_val = enlng_make_null();
  EnlngVal *slots[2] = { &tasks_val, &got_val };
  EnlngRootFrame rf = { enlng_native_roots, slots, 2 };
  enlng_native_roots = &rf;

  EnlngTask *stack_tks[32];
  EnlngTask **tks = (n <= 32) ? stack_tks
                              : (EnlngTask **)malloc(sizeof(EnlngTask *) * (size_t)n);
  if (!tks) {
    enlng_native_roots = rf.prev;
    enlng_out_of_memory(sizeof(EnlngTask *) * (size_t)n);
  }
  for (int i = 0; i < n; i++)
    tks[i] = enlng_task_lookup("await_any", tasks_val.as.l->items[i]);

  for (;;) {
    enlng_mtx_lock(&enlng_task_any_mtx);
    uint64_t seq = enlng_task_any_seq;
    enlng_mtx_unlock(&enlng_task_any_mtx);

    for (int i = 0; i < n; i++) {
      enlng_mtx_lock(&tks[i]->mtx);
      if (tks[i]->done) {
        int failed = tks[i]->failed;
        char err[512];
        if (failed)
          snprintf(err, sizeof(err), "%s", tks[i]->err);
        got_val = tks[i]->result;
        enlng_mtx_unlock(&tks[i]->mtx);
        if (tks != stack_tks)
          free(tks);
        if (failed) {
          enlng_native_roots = rf.prev;
          enlng_throw(err);
        }
        EnlngVal m = enlng_make_map(enlng_map_create());
        enlng_map_set(m, "index", enlng_make_int((int64_t)i));
        enlng_map_set(m, "value", got_val);
        enlng_native_roots = rf.prev;
        return m;
      }
      enlng_mtx_unlock(&tks[i]->mtx);
    }

    enlng_thread_park();
#if defined(__EMSCRIPTEN__)
    enlng_thread_unpark();
    if (tks != stack_tks)
      free(tks);
    enlng_native_roots = rf.prev;
    enlng_throw("await_any: no task completed (cannot block in single-threaded browser mode).");
#endif
    enlng_mtx_lock(&enlng_task_any_mtx);
    if (enlng_task_any_seq == seq)
      enlng_cond_wait(&enlng_task_any_cv, &enlng_task_any_mtx);
    enlng_mtx_unlock(&enlng_task_any_mtx);
    enlng_thread_unpark();
  }
}

typedef struct {
  EnlngVal fn;
  EnlngList *out;
  int i;
  int failed;
  char err[512];
} EnlngTogetherJob;

static void enlng_together_run(EnlngTogetherJob *j) {
  int failed = 0;
  enlng_exec_fn_isolated(j->fn, &j->out->items[j->i], NULL, &failed, j->err, sizeof(j->err));
  j->failed = failed;
}

#if defined(_WIN32)
static DWORD WINAPI enlng_together_thread(LPVOID arg) {
  enlng_together_run((EnlngTogetherJob *)arg);
  return 0;
}
#elif !defined(__EMSCRIPTEN__)
static void *enlng_together_thread(void *arg) {
  enlng_together_run((EnlngTogetherJob *)arg);
  return NULL;
}
#endif

typedef struct {
  EnlngMtx mtx;
  EnlngTogetherJob *jobs;
  int n;
  int next_idx;
} EnlngPoolCtx;

static void enlng_pool_run_worker(EnlngPoolCtx *pc) {
  for (;;) {
    enlng_mtx_lock(&pc->mtx);
    int idx = pc->next_idx++;
    enlng_mtx_unlock(&pc->mtx);
    if (idx >= pc->n)
      break;
    enlng_together_run(&pc->jobs[idx]);
  }
}

#if defined(_WIN32)
static DWORD WINAPI enlng_pool_thread(LPVOID arg) {
  enlng_pool_run_worker((EnlngPoolCtx *)arg);
  return 0;
}
#elif !defined(__EMSCRIPTEN__)
static void *enlng_pool_thread(void *arg) {
  enlng_pool_run_worker((EnlngPoolCtx *)arg);
  return NULL;
}
#endif

static inline EnlngVal enlng_builtin_run_pool(EnlngVal fns, EnlngVal max_workers_val) {
  if (fns.type != ENLNG_VAL_LIST || !fns.as.l)
    enlng_throw("'run_pool' needs a list of functions.");
  if (max_workers_val.type != ENLNG_VAL_INT || max_workers_val.as.i < 1)
    enlng_throw("'run_pool' needs max_workers >= 1.");
  int n = fns.as.l->count;
  for (int i = 0; i < n; i++) {
    if (fns.as.l->items[i].type != ENLNG_VAL_FUNC)
      enlng_throw("'run_pool' needs a list of functions.");
  }
  if (!enlng_call_hook && !enlng_thread_call_hook)
    enlng_throw("'run_pool' is not available here.");

  enlng_conc_init();
  EnlngList *out = enlng_list_create();
  for (int i = 0; i < n; i++)
    enlng_list_push(out, enlng_make_null());
  EnlngVal outv = enlng_make_list(out);
  if (n == 0)
    return outv;

  EnlngVal *slots[2] = { &fns, &outv };
  EnlngRootFrame rf = { enlng_native_roots, slots, 2 };
  enlng_native_roots = &rf;

  EnlngPoolCtx pc;
  enlng_mtx_init(&pc.mtx);
  pc.n = n;
  pc.next_idx = 0;
  pc.jobs = (EnlngTogetherJob *)calloc((size_t)n, sizeof(EnlngTogetherJob));
  if (!pc.jobs) {
    enlng_mtx_destroy(&pc.mtx);
    enlng_native_roots = rf.prev;
    enlng_out_of_memory(sizeof(EnlngTogetherJob) * (size_t)n);
  }
  for (int i = 0; i < n; i++) {
    enlng_str_mark_shared(fns.as.l->items[i]);
    pc.jobs[i].fn = fns.as.l->items[i];
    pc.jobs[i].out = out;
    pc.jobs[i].i = i;
  }

  int nw = (int64_t)max_workers_val.as.i > (int64_t)n ? n : (int)max_workers_val.as.i;
  fflush(stdout);
  enlng_conc_enable_mt();
#if defined(__EMSCRIPTEN__)
  enlng_pool_run_worker(&pc);
#elif defined(_WIN32)
  HANDLE *th = (HANDLE *)calloc((size_t)nw, sizeof(HANDLE));
  int launched = 0;
  for (int w = 0; w < nw; w++) {
    th[w] = CreateThread(NULL, ENLNG_THREAD_STACK, enlng_pool_thread, &pc,
                         STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (th[w])
      launched++;
  }
  if (launched == 0)
    enlng_pool_run_worker(&pc);
  enlng_thread_park();
  for (int w = 0; w < nw; w++) {
    if (th[w]) {
      WaitForSingleObject(th[w], INFINITE);
      CloseHandle(th[w]);
    }
  }
  enlng_thread_unpark();
  free(th);
#else
  pthread_t *th = (pthread_t *)calloc((size_t)nw, sizeof(pthread_t));
  bool *started = (bool *)calloc((size_t)nw, sizeof(bool));
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, ENLNG_THREAD_STACK);
  int launched = 0;
  for (int w = 0; w < nw; w++) {
    started[w] = pthread_create(&th[w], &attr, enlng_pool_thread, &pc) == 0;
    if (started[w])
      launched++;
  }
  if (launched == 0)
    enlng_pool_run_worker(&pc);
  enlng_thread_park();
  for (int w = 0; w < nw; w++) {
    if (started[w])
      pthread_join(th[w], NULL);
  }
  enlng_thread_unpark();
  pthread_attr_destroy(&attr);
  free(started);
  free(th);
#endif

  enlng_mtx_destroy(&pc.mtx);
  for (int i = 0; i < n; i++) {
    if (pc.jobs[i].failed) {
      char msg[512];
      snprintf(msg, sizeof(msg), "%s", pc.jobs[i].err);
      free(pc.jobs);
      enlng_native_roots = rf.prev;
      fflush(stdout);
      enlng_throw(msg);
    }
  }
  free(pc.jobs);
  enlng_native_roots = rf.prev;
  fflush(stdout);
  return outv;
}

/* run together: true multi-core parallel execution with STW GC safety (no GIL). */
static inline EnlngVal enlng_builtin_run_together(EnlngVal fns) {
  if (fns.type != ENLNG_VAL_LIST || !fns.as.l)
    enlng_throw("'run together' needs a list of functions.");
  int n = fns.as.l->count;
  for (int i = 0; i < n; i++)
    if (fns.as.l->items[i].type != ENLNG_VAL_FUNC)
      enlng_throw("'run together' needs a list of functions.");
  if (!enlng_call_hook && !enlng_thread_call_hook)
    enlng_throw("'run together' is not available here.");

  enlng_conc_init();
  EnlngList *out = enlng_list_create();
  for (int i = 0; i < n; i++)
    enlng_list_push(out, enlng_make_null());
  EnlngVal outv = enlng_make_list(out);
  if (n == 0)
    return outv;

  EnlngVal *slots[2] = { &fns, &outv };
  EnlngRootFrame rf = { enlng_native_roots, slots, 2 };
  enlng_native_roots = &rf;

  EnlngTogetherJob *jobs = (EnlngTogetherJob *)calloc((size_t)n, sizeof(EnlngTogetherJob));
  if (!jobs) {
    enlng_native_roots = rf.prev;
    enlng_out_of_memory(sizeof(EnlngTogetherJob) * (size_t)n);
  }
  for (int i = 0; i < n; i++) {
    enlng_str_mark_shared(fns.as.l->items[i]);
    jobs[i].fn = fns.as.l->items[i];
    jobs[i].out = out;
    jobs[i].i = i;
  }

  fflush(stdout);
  enlng_conc_enable_mt();
#if defined(__EMSCRIPTEN__)
  for (int i = 0; i < n; i++)
    enlng_together_run(&jobs[i]);
#elif defined(_WIN32)
  HANDLE *th = (HANDLE *)calloc((size_t)n, sizeof(HANDLE));
  for (int i = 0; i < n; i++) {
    th[i] = CreateThread(NULL, ENLNG_THREAD_STACK, enlng_together_thread, &jobs[i],
                         STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
  }
  for (int i = 0; i < n; i++) {
    if (!th[i])
      enlng_together_run(&jobs[i]);
  }
  enlng_thread_park();
  for (int i = 0; i < n; i++) {
    if (th[i]) {
      WaitForSingleObject(th[i], INFINITE);
      CloseHandle(th[i]);
    }
  }
  enlng_thread_unpark();
  free(th);
#else
  pthread_t *th = (pthread_t *)calloc((size_t)n, sizeof(pthread_t));
  bool *started = (bool *)calloc((size_t)n, sizeof(bool));
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, ENLNG_THREAD_STACK);
  for (int i = 0; i < n; i++) {
    started[i] = pthread_create(&th[i], &attr, enlng_together_thread, &jobs[i]) == 0;
  }
  for (int i = 0; i < n; i++) {
    if (!started[i])
      enlng_together_run(&jobs[i]);
  }
  enlng_thread_park();
  for (int i = 0; i < n; i++) {
    if (started[i])
      pthread_join(th[i], NULL);
  }
  enlng_thread_unpark();
  pthread_attr_destroy(&attr);
  free(started);
  free(th);
#endif

  for (int i = 0; i < n; i++) {
    if (jobs[i].failed) {
      char msg[512];
      snprintf(msg, sizeof(msg), "%s", jobs[i].err);
      free(jobs);
      enlng_native_roots = rf.prev;
      fflush(stdout);
      enlng_throw(msg);
    }
  }
  free(jobs);
  enlng_native_roots = rf.prev;
  fflush(stdout);
  return outv;
}

static void enlng_gc_mark_concurrency_roots(void) {
  enlng_mtx_lock(&enlng_chan_tbl_mtx);
  for (int i = 0; i < enlng_chan_count; i++) {
    EnlngChannel *ch = enlng_chan_tbl[i];
    if (!ch)
      continue;
    enlng_mtx_lock(&ch->mtx);
    for (int k = 0; k < ch->count; k++)
      enlng_gc_mark_val(ch->queue[(ch->head + k) % ch->qcap]);
    enlng_mtx_unlock(&ch->mtx);
  }
  enlng_mtx_unlock(&enlng_chan_tbl_mtx);

  enlng_mtx_lock(&enlng_task_tbl_mtx);
  for (int i = 0; i < enlng_task_count; i++) {
    EnlngTask *tk = enlng_task_tbl[i];
    if (!tk)
      continue;
    enlng_mtx_lock(&tk->mtx);
    enlng_gc_mark_val(tk->fn);
    enlng_gc_mark_val(tk->result);
    enlng_mtx_unlock(&tk->mtx);
  }
  enlng_mtx_unlock(&enlng_task_tbl_mtx);
}

#define ENLNG_CONCURRENCY_BUILTINS(X)                                         \
  X(channel, 1) X(channel_send, 2) X(channel_recv, 1) X(channel_try_recv, 1)  \
  X(channel_close, 1) X(channel_select, 2)                                    \
  X(mutex_new, 0) X(mutex_lock, 1) X(mutex_unlock, 1)                         \
  X(atomic_new, 1) X(atomic_load, 1) X(atomic_store, 2) X(atomic_add, 2)      \
  X(atomic_cas, 3)                                                            \
  X(spawn_task, 1) X(task_join, 1) X(task_done, 1) X(run_pool, 2)             \
  X(cpu_count, 0) X(await_all, 1) X(await_any, 1)

#endif /* ENLNG_WAVE2_CONCURRENCY_INC */

/* =====================================================================
 *   ENLANG WAVE 2 MILESTONE 2 - NATIVE OS EVENT-LOOP REACTOR
 *   src/wave2_reactor.inc - Staging include for src/enlng_runtime.h
 *
 *   Integration note for src/enlng_runtime.h top headers:
 *     #ifdef __linux__
 *     #include <sys/epoll.h>
 *     #endif
 *     #if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) \
 *         || defined(__NetBSD__) || defined(__DragonFly__)
 *     #include <sys/event.h>
 *     #endif
 * ===================================================================== */

#ifndef ENLNG_WAVE2_REACTOR_INC
#define ENLNG_WAVE2_REACTOR_INC

#define ENLNG_REACTOR_READ 1u
#define ENLNG_REACTOR_WRITE 2u
#define ENLNG_MAX_REACTORS 128
#define ENLNG_REACTOR_MAX_EVENTS 1024

#if defined(_WIN32)
#define ENLNG_REACTOR_WIN_FIONBIO ((long)0x8004667EUL)
#define ENLNG_REACTOR_WIN_POLLWRNORM 0x0010
#endif

typedef struct {
  enlng_sock_t fd;
  uint8_t mask;
} EnlngReactorEntry;

typedef struct {
  bool active;
  uint32_t gen;
  EnlngReactorEntry *fds;
  int count;
  int cap;
#if defined(__linux__) && !defined(__EMSCRIPTEN__)
  int epfd;
#elif (defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||  \
       defined(__NetBSD__) || defined(__DragonFly__)) &&                      \
    !defined(__EMSCRIPTEN__)
  int kq;
#endif
} EnlngReactorSlot;

static EnlngReactorSlot enlng_reactors[ENLNG_MAX_REACTORS];

#if defined(_WIN32)
static CRITICAL_SECTION enlng_reactor_mtx;
static volatile LONG enlng_reactor_mtx_state = 0; /* 0=uninit, 1=initing, 2=ready */

static inline void enlng_reactor_lock(void) {
  if (enlng_reactor_mtx_state != 2) {
    if (InterlockedCompareExchange(&enlng_reactor_mtx_state, 1, 0) == 0) {
      InitializeCriticalSection(&enlng_reactor_mtx);
      InterlockedExchange(&enlng_reactor_mtx_state, 2);
    } else {
      while (enlng_reactor_mtx_state != 2)
        Sleep(0);
    }
  }
  EnterCriticalSection(&enlng_reactor_mtx);
}

static inline void enlng_reactor_unlock(void) {
  LeaveCriticalSection(&enlng_reactor_mtx);
}

typedef int(WINAPI *EnlngIoctlsocketFn)(SOCKET, long, unsigned long *);
static EnlngIoctlsocketFn enlng_reactor_ioctlsocket_fn = NULL;

static inline EnlngIoctlsocketFn enlng_reactor_get_ioctlsocket(void) {
  if (!enlng_reactor_ioctlsocket_fn) {
    ENLNG_NET_OK();
    HMODULE hm = GetModuleHandleA("ws2_32.dll");
    if (!hm)
      hm = LoadLibraryA("ws2_32.dll");
    if (hm) {
      union {
        FARPROC fp;
        EnlngIoctlsocketFn fn;
      } u_;
      u_.fp = GetProcAddress(hm, "ioctlsocket");
      enlng_reactor_ioctlsocket_fn = u_.fn;
    }
  }
  return enlng_reactor_ioctlsocket_fn;
}
#elif !defined(__EMSCRIPTEN__)
static pthread_mutex_t enlng_reactor_mtx = PTHREAD_MUTEX_INITIALIZER;
static inline void enlng_reactor_lock(void) {
  pthread_mutex_lock(&enlng_reactor_mtx);
}
static inline void enlng_reactor_unlock(void) {
  pthread_mutex_unlock(&enlng_reactor_mtx);
}
#else
static inline void enlng_reactor_lock(void) {}
static inline void enlng_reactor_unlock(void) {}
#endif

static inline uint8_t enlng_reactor_parse_events(const char *fn, EnlngVal ev) {
  if (ev.type != ENLNG_VAL_STRING || !ev.as.s) {
    char msg[200];
    snprintf(msg, sizeof(msg),
             "%s: events must be \"read\", \"write\", or \"readwrite\", got %s.",
             fn, enlng_kind(ev));
    enlng_throw(msg);
  }
  if (strcmp(ev.as.s, "read") == 0)
    return ENLNG_REACTOR_READ;
  if (strcmp(ev.as.s, "write") == 0)
    return ENLNG_REACTOR_WRITE;
  if (strcmp(ev.as.s, "readwrite") == 0)
    return ENLNG_REACTOR_READ | ENLNG_REACTOR_WRITE;
  char msg[240];
  snprintf(msg, sizeof(msg),
           "%s: invalid events '%s' (expected \"read\", \"write\", or \"readwrite\").",
           fn, ev.as.s);
  enlng_throw(msg);
  return 0;
}

static inline int enlng_reactor_decode_handle(EnlngVal r_val, uint32_t *out_gen) {
  if (r_val.type != ENLNG_VAL_INT || r_val.as.i <= 0)
    return -1;
  int64_t h = r_val.as.i;
  int idx = (int)(h & 0x3FF) - 1;
  if (idx < 0 || idx >= ENLNG_MAX_REACTORS)
    return -1;
  *out_gen = (uint32_t)(h >> 10);
  return idx;
}

/* Must be called with enlng_reactor_lock() held. Throws after unlocking on invalid handle. */
static inline EnlngReactorSlot *enlng_reactor_get_locked(const char *fn,
                                                         EnlngVal r_val) {
  uint32_t gen = 0;
  int idx = enlng_reactor_decode_handle(r_val, &gen);
  if (idx < 0 || !enlng_reactors[idx].active ||
      enlng_reactors[idx].gen != gen) {
    enlng_reactor_unlock();
    char msg[200];
    snprintf(msg, sizeof(msg), "%s: invalid or closed reactor handle.", fn);
    enlng_throw(msg);
  }
  return &enlng_reactors[idx];
}

static inline int enlng_reactor_find_fd(const EnlngReactorSlot *slot,
                                        enlng_sock_t fd) {
  for (int i = 0; i < slot->count; i++) {
    if (slot->fds[i].fd == fd)
      return i;
  }
  return -1;
}

static inline bool enlng_reactor_ensure_cap(EnlngReactorSlot *slot) {
  if (slot->count < slot->cap)
    return true;
  int ncap = slot->cap > 0 ? slot->cap * 2 : 64;
  EnlngReactorEntry *narr = (EnlngReactorEntry *)realloc(
      slot->fds, sizeof(EnlngReactorEntry) * (size_t)ncap);
  if (!narr)
    return false;
  slot->fds = narr;
  slot->cap = ncap;
  return true;
}

static inline EnlngVal enlng_reactor_make_event(enlng_sock_t fd, bool readable,
                                                bool writable, bool closed) {
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "conn", enlng_make_int((int64_t)fd));
  enlng_map_set(m, "readable", enlng_make_bool(readable));
  enlng_map_set(m, "writable", enlng_make_bool(writable));
  enlng_map_set(m, "closed", enlng_make_bool(closed));
  return m;
}

#if !defined(__EMSCRIPTEN__) && !defined(_WIN32)
static inline int64_t enlng_reactor_mono_ms(void) {
#if defined(CLOCK_MONOTONIC)
  struct timespec ts;
  if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
    return (int64_t)ts.tv_sec * 1000LL + (int64_t)(ts.tv_nsec / 1000000L);
#endif
  struct timeval tv;
  gettimeofday(&tv, NULL);
  return (int64_t)tv.tv_sec * 1000LL + (int64_t)(tv.tv_usec / 1000L);
}
#endif

#if (defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||    \
     defined(__NetBSD__) || defined(__DragonFly__)) &&                        \
    !defined(__EMSCRIPTEN__)
static inline int enlng_kqueue_apply(int kq, enlng_sock_t fd, int16_t filter,
                                     uint16_t flags) {
  struct kevent kev;
  EV_SET(&kev, (uintptr_t)fd, filter, flags, 0, 0, NULL);
  int rc;
  do {
    rc = kevent(kq, &kev, 1, NULL, 0, NULL);
  } while (rc < 0 && errno == EINTR);
  return rc;
}
#endif

/* net_set_nonblocking(conn, enabled) -> bool */
static inline EnlngVal enlng_builtin_net_set_nonblocking(EnlngVal conn_val,
                                                         EnlngVal enabled_val) {
  enlng_sock_t c = enlng_need_conn("net_set_nonblocking", conn_val);
  bool en = false;
  if (enabled_val.type == ENLNG_VAL_BOOL) {
    en = enabled_val.as.b;
  } else if (enabled_val.type == ENLNG_VAL_INT) {
    en = (enabled_val.as.i != 0);
  } else {
    char msg[200];
    snprintf(msg, sizeof(msg),
             "'net_set_nonblocking' needs true or false, but got %s.",
             enlng_kind(enabled_val));
    enlng_throw(msg);
  }
#if defined(__EMSCRIPTEN__)
  (void)c;
  (void)en;
  enlng_net_unavailable();
  return enlng_make_bool(false);
#elif defined(_WIN32)
  ENLNG_NET_OK();
  if (c == ENLNG_BAD_SOCK)
    return enlng_make_bool(false);
  EnlngIoctlsocketFn fn = enlng_reactor_get_ioctlsocket();
  if (!fn)
    enlng_throw("net_set_nonblocking: ioctlsocket is unavailable in ws2_32.dll.");
  unsigned long mode = en ? 1UL : 0UL;
  int rc = fn(c, ENLNG_REACTOR_WIN_FIONBIO, &mode);
  return enlng_make_bool(rc == 0);
#else
  if ((int)c < 0)
    return enlng_make_bool(false);
  int flags = fcntl((int)c, F_GETFL, 0);
  if (flags < 0)
    return enlng_make_bool(false);
  int nflags = en ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK);
  if (fcntl((int)c, F_SETFL, nflags) < 0)
    return enlng_make_bool(false);
  return enlng_make_bool(true);
#endif
}

/* reactor_new() -> int reactor handle */
static inline EnlngVal enlng_builtin_reactor_new(void) {
#if defined(__EMSCRIPTEN__)
  enlng_net_unavailable();
  return enlng_make_int(-1);
#else
  ENLNG_NET_OK();
  enlng_reactor_lock();
  int idx = -1;
  for (int i = 0; i < ENLNG_MAX_REACTORS; i++) {
    if (!enlng_reactors[i].active) {
      idx = i;
      break;
    }
  }
  if (idx < 0) {
    enlng_reactor_unlock();
    enlng_throw("reactor_new: maximum number of concurrent reactors (128) reached.");
  }

  EnlngReactorSlot *slot = &enlng_reactors[idx];
  EnlngReactorEntry *fds =
      (EnlngReactorEntry *)malloc(sizeof(EnlngReactorEntry) * 64);
  if (!fds) {
    enlng_reactor_unlock();
    enlng_out_of_memory(sizeof(EnlngReactorEntry) * 64);
  }

#if defined(__linux__)
  int epfd = epoll_create1(EPOLL_CLOEXEC);
  if (epfd < 0) {
    free(fds);
    enlng_reactor_unlock();
    enlng_throw("reactor_new: epoll_create1 failed.");
  }
  slot->epfd = epfd;
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||   \
    defined(__NetBSD__) || defined(__DragonFly__)
  int kq = kqueue();
  if (kq < 0) {
    free(fds);
    enlng_reactor_unlock();
    enlng_throw("reactor_new: kqueue failed.");
  }
  slot->kq = kq;
#endif

  slot->fds = fds;
  slot->count = 0;
  slot->cap = 64;
  slot->active = true;
  int64_t handle = ((int64_t)slot->gen << 10) | (int64_t)(idx + 1);
  enlng_reactor_unlock();
  return enlng_make_int(handle);
#endif
}

/* reactor_add(r, conn, events) -> bool */
static inline EnlngVal enlng_builtin_reactor_add(EnlngVal r_val,
                                                 EnlngVal conn_val,
                                                 EnlngVal events_val) {
#if defined(__EMSCRIPTEN__)
  (void)r_val;
  (void)conn_val;
  (void)events_val;
  enlng_net_unavailable();
  return enlng_make_bool(false);
#else
  enlng_sock_t c = enlng_need_conn("reactor_add", conn_val);
  uint8_t mask = enlng_reactor_parse_events("reactor_add", events_val);
  if (c == ENLNG_BAD_SOCK)
    enlng_throw("reactor_add: invalid socket connection.");

  enlng_reactor_lock();
  EnlngReactorSlot *slot = enlng_reactor_get_locked("reactor_add", r_val);
  if (enlng_reactor_find_fd(slot, c) >= 0) {
    enlng_reactor_unlock();
    return enlng_make_bool(false);
  }
  if (!enlng_reactor_ensure_cap(slot)) {
    enlng_reactor_unlock();
    enlng_out_of_memory(sizeof(EnlngReactorEntry));
  }

#if defined(__linux__)
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  ev.data.fd = (int)c;
  if (mask & ENLNG_REACTOR_READ)
    ev.events |= EPOLLIN;
  if (mask & ENLNG_REACTOR_WRITE)
    ev.events |= EPOLLOUT;
#ifdef EPOLLRDHUP
  ev.events |= EPOLLRDHUP;
#endif
  if (epoll_ctl(slot->epfd, EPOLL_CTL_ADD, (int)c, &ev) < 0) {
    enlng_reactor_unlock();
    return enlng_make_bool(false);
  }
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||   \
    defined(__NetBSD__) || defined(__DragonFly__)
  if (mask & ENLNG_REACTOR_READ) {
    if (enlng_kqueue_apply(slot->kq, c, EVFILT_READ, EV_ADD | EV_ENABLE) < 0) {
      enlng_reactor_unlock();
      return enlng_make_bool(false);
    }
  }
  if (mask & ENLNG_REACTOR_WRITE) {
    if (enlng_kqueue_apply(slot->kq, c, EVFILT_WRITE, EV_ADD | EV_ENABLE) < 0) {
      if (mask & ENLNG_REACTOR_READ)
        enlng_kqueue_apply(slot->kq, c, EVFILT_READ, EV_DELETE);
      enlng_reactor_unlock();
      return enlng_make_bool(false);
    }
  }
#endif

  slot->fds[slot->count].fd = c;
  slot->fds[slot->count].mask = mask;
  slot->count++;
  enlng_reactor_unlock();
  return enlng_make_bool(true);
#endif
}

/* reactor_mod(r, conn, events) -> bool */
static inline EnlngVal enlng_builtin_reactor_mod(EnlngVal r_val,
                                                 EnlngVal conn_val,
                                                 EnlngVal events_val) {
#if defined(__EMSCRIPTEN__)
  (void)r_val;
  (void)conn_val;
  (void)events_val;
  enlng_net_unavailable();
  return enlng_make_bool(false);
#else
  enlng_sock_t c = enlng_need_conn("reactor_mod", conn_val);
  uint8_t mask = enlng_reactor_parse_events("reactor_mod", events_val);

  enlng_reactor_lock();
  EnlngReactorSlot *slot = enlng_reactor_get_locked("reactor_mod", r_val);
  int pos = enlng_reactor_find_fd(slot, c);
  if (pos < 0) {
    enlng_reactor_unlock();
    return enlng_make_bool(false);
  }

#if defined(__linux__)
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  ev.data.fd = (int)c;
  if (mask & ENLNG_REACTOR_READ)
    ev.events |= EPOLLIN;
  if (mask & ENLNG_REACTOR_WRITE)
    ev.events |= EPOLLOUT;
#ifdef EPOLLRDHUP
  ev.events |= EPOLLRDHUP;
#endif
  if (epoll_ctl(slot->epfd, EPOLL_CTL_MOD, (int)c, &ev) < 0) {
    enlng_reactor_unlock();
    return enlng_make_bool(false);
  }
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||   \
    defined(__NetBSD__) || defined(__DragonFly__)
  uint8_t old_mask = slot->fds[pos].mask;
  if ((mask & ENLNG_REACTOR_READ) && !(old_mask & ENLNG_REACTOR_READ)) {
    if (enlng_kqueue_apply(slot->kq, c, EVFILT_READ, EV_ADD | EV_ENABLE) < 0) {
      enlng_reactor_unlock();
      return enlng_make_bool(false);
    }
  } else if (!(mask & ENLNG_REACTOR_READ) && (old_mask & ENLNG_REACTOR_READ)) {
    if (enlng_kqueue_apply(slot->kq, c, EVFILT_READ, EV_DELETE) < 0 &&
        errno != ENOENT) {
      enlng_reactor_unlock();
      return enlng_make_bool(false);
    }
  }
  if ((mask & ENLNG_REACTOR_WRITE) && !(old_mask & ENLNG_REACTOR_WRITE)) {
    if (enlng_kqueue_apply(slot->kq, c, EVFILT_WRITE, EV_ADD | EV_ENABLE) < 0) {
      enlng_reactor_unlock();
      return enlng_make_bool(false);
    }
  } else if (!(mask & ENLNG_REACTOR_WRITE) && (old_mask & ENLNG_REACTOR_WRITE)) {
    if (enlng_kqueue_apply(slot->kq, c, EVFILT_WRITE, EV_DELETE) < 0 &&
        errno != ENOENT) {
      enlng_reactor_unlock();
      return enlng_make_bool(false);
    }
  }
#endif

  slot->fds[pos].mask = mask;
  enlng_reactor_unlock();
  return enlng_make_bool(true);
#endif
}

/* reactor_remove(r, conn) -> bool */
static inline EnlngVal enlng_builtin_reactor_remove(EnlngVal r_val,
                                                    EnlngVal conn_val) {
#if defined(__EMSCRIPTEN__)
  (void)r_val;
  (void)conn_val;
  enlng_net_unavailable();
  return enlng_make_bool(false);
#else
  enlng_sock_t c = enlng_need_conn("reactor_remove", conn_val);

  enlng_reactor_lock();
  EnlngReactorSlot *slot = enlng_reactor_get_locked("reactor_remove", r_val);
  int pos = enlng_reactor_find_fd(slot, c);
  if (pos < 0) {
    enlng_reactor_unlock();
    return enlng_make_bool(false);
  }

#if defined(__linux__)
  (void)epoll_ctl(slot->epfd, EPOLL_CTL_DEL, (int)c, NULL);
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||   \
    defined(__NetBSD__) || defined(__DragonFly__)
  uint8_t old_mask = slot->fds[pos].mask;
  if (old_mask & ENLNG_REACTOR_READ)
    (void)enlng_kqueue_apply(slot->kq, c, EVFILT_READ, EV_DELETE);
  if (old_mask & ENLNG_REACTOR_WRITE)
    (void)enlng_kqueue_apply(slot->kq, c, EVFILT_WRITE, EV_DELETE);
#endif

  slot->fds[pos] = slot->fds[slot->count - 1];
  slot->count--;
  enlng_reactor_unlock();
  return enlng_make_bool(true);
#endif
}

/* reactor_wait(r, timeout_ms) -> list of {"conn", "readable", "writable", "closed"} */
static inline EnlngVal enlng_builtin_reactor_wait(EnlngVal r_val,
                                                  EnlngVal timeout_val) {
  int64_t ms = enlng_need_whole("reactor_wait", timeout_val);
  if (ms < -1)
    ms = -1;
  if (ms > 0x7fffffffLL)
    ms = 0x7fffffffLL;

#if defined(__EMSCRIPTEN__)
  (void)r_val;
  enlng_net_unavailable();
  return enlng_make_list(enlng_list_create());
#elif defined(__linux__)
  enlng_reactor_lock();
  EnlngReactorSlot *slot = enlng_reactor_get_locked("reactor_wait", r_val);
  int epfd = slot->epfd;
  int n = slot->count;
  enlng_reactor_unlock();

  if (n == 0) {
    if (ms > 0) {
      struct timespec ts;
      ts.tv_sec = (time_t)(ms / 1000);
      ts.tv_nsec = (long)((ms % 1000) * 1000000L);
      enlng_wait_begin();
      nanosleep(&ts, NULL);
      enlng_wait_end();
    }
    return enlng_make_list(enlng_list_create());
  }

  struct epoll_event *evs = (struct epoll_event *)calloc(
      ENLNG_REACTOR_MAX_EVENTS, sizeof(struct epoll_event));
  if (!evs)
    enlng_out_of_memory(ENLNG_REACTOR_MAX_EVENTS * sizeof(struct epoll_event));

  int64_t deadline = (ms > 0) ? (enlng_reactor_mono_ms() + ms) : 0;
  int rem_ms = (int)ms;
  int rc = 0;

  enlng_wait_begin();
  for (;;) {
    rc = epoll_wait(epfd, evs, ENLNG_REACTOR_MAX_EVENTS, rem_ms);
    if (rc >= 0 || errno != EINTR)
      break;
    if (ms == 0) {
      rc = 0;
      break;
    }
    if (ms > 0) {
      int64_t left = deadline - enlng_reactor_mono_ms();
      if (left <= 0) {
        rc = 0;
        break;
      }
      rem_ms = (int)left;
    }
  }
  enlng_wait_end();

  if (rc < 0) {
    free(evs);
    enlng_throw("reactor_wait: epoll_wait failed.");
  }

  EnlngList *out = enlng_list_create();
  for (int i = 0; i < rc; i++) {
    uint32_t ev = evs[i].events;
    bool readable = (ev & EPOLLIN) != 0;
    bool writable = (ev & EPOLLOUT) != 0;
    bool closed = (ev & (EPOLLERR | EPOLLHUP
#ifdef EPOLLRDHUP
                         | EPOLLRDHUP
#endif
                         )) != 0;
    enlng_list_push(out, enlng_reactor_make_event(
                             (enlng_sock_t)evs[i].data.fd, readable, writable,
                             closed));
  }
  free(evs);
  return enlng_make_list(out);
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||   \
    defined(__NetBSD__) || defined(__DragonFly__)
  enlng_reactor_lock();
  EnlngReactorSlot *slot = enlng_reactor_get_locked("reactor_wait", r_val);
  int kq = slot->kq;
  int n = slot->count;
  enlng_reactor_unlock();

  if (n == 0) {
    if (ms > 0) {
      struct timespec ts;
      ts.tv_sec = (time_t)(ms / 1000);
      ts.tv_nsec = (long)((ms % 1000) * 1000000L);
      enlng_wait_begin();
      nanosleep(&ts, NULL);
      enlng_wait_end();
    }
    return enlng_make_list(enlng_list_create());
  }

  struct kevent *evs = (struct kevent *)calloc(
      ENLNG_REACTOR_MAX_EVENTS, sizeof(struct kevent));
  if (!evs)
    enlng_out_of_memory(ENLNG_REACTOR_MAX_EVENTS * sizeof(struct kevent));

  int64_t deadline = (ms > 0) ? (enlng_reactor_mono_ms() + ms) : 0;
  int64_t rem_ms = ms;
  int rc = 0;

  enlng_wait_begin();
  for (;;) {
    struct timespec ts;
    struct timespec *pts = NULL;
    if (rem_ms >= 0) {
      ts.tv_sec = (time_t)(rem_ms / 1000);
      ts.tv_nsec = (long)((rem_ms % 1000) * 1000000L);
      pts = &ts;
    }
    rc = kevent(kq, NULL, 0, evs, ENLNG_REACTOR_MAX_EVENTS, pts);
    if (rc >= 0 || errno != EINTR)
      break;
    if (ms == 0) {
      rc = 0;
      break;
    }
    if (ms > 0) {
      int64_t left = deadline - enlng_reactor_mono_ms();
      if (left <= 0) {
        rc = 0;
        break;
      }
      rem_ms = left;
    }
  }
  enlng_wait_end();

  if (rc < 0) {
    free(evs);
    enlng_throw("reactor_wait: kevent failed.");
  }

  typedef struct {
    enlng_sock_t fd;
    bool readable;
    bool writable;
    bool closed;
  } EnlngKqueueCoal;

  EnlngKqueueCoal *coal =
      rc > 0 ? (EnlngKqueueCoal *)calloc((size_t)rc, sizeof(EnlngKqueueCoal))
             : NULL;
  if (rc > 0 && !coal) {
    free(evs);
    enlng_out_of_memory((size_t)rc * sizeof(EnlngKqueueCoal));
  }

  int ncoal = 0;
  for (int i = 0; i < rc; i++) {
    enlng_sock_t fd = (enlng_sock_t)evs[i].ident;
    int found = -1;
    for (int k = 0; k < ncoal; k++) {
      if (coal[k].fd == fd) {
        found = k;
        break;
      }
    }
    if (found < 0) {
      found = ncoal++;
      coal[found].fd = fd;
    }
    if (evs[i].filter == EVFILT_READ)
      coal[found].readable = true;
    else if (evs[i].filter == EVFILT_WRITE)
      coal[found].writable = true;
    if (evs[i].flags & (EV_EOF | EV_ERROR))
      coal[found].closed = true;
  }

  EnlngList *out = enlng_list_create();
  for (int k = 0; k < ncoal; k++) {
    enlng_list_push(out, enlng_reactor_make_event(coal[k].fd, coal[k].readable,
                                                  coal[k].writable,
                                                  coal[k].closed));
  }
  free(coal);
  free(evs);
  return enlng_make_list(out);
#elif defined(_WIN32)
  ENLNG_NET_OK();
  enlng_reactor_lock();
  EnlngReactorSlot *slot = enlng_reactor_get_locked("reactor_wait", r_val);
  int n = slot->count;
  EnlngReactorEntry *snap = NULL;
  if (n > 0) {
    snap = (EnlngReactorEntry *)malloc(sizeof(EnlngReactorEntry) * (size_t)n);
    if (!snap) {
      enlng_reactor_unlock();
      enlng_out_of_memory(sizeof(EnlngReactorEntry) * (size_t)n);
    }
    memcpy(snap, slot->fds, sizeof(EnlngReactorEntry) * (size_t)n);
  }
  enlng_reactor_unlock();

  /* WSAPoll fails with WSAEINVAL when nfds == 0 */
  if (n == 0) {
    if (ms > 0) {
      enlng_wait_begin();
      Sleep((DWORD)ms);
      enlng_wait_end();
    }
    return enlng_make_list(enlng_list_create());
  }

  if (enlng_ws.poll_) {
    EnlngWSAPollFd *pfds =
        (EnlngWSAPollFd *)calloc((size_t)n, sizeof(EnlngWSAPollFd));
    if (!pfds) {
      free(snap);
      enlng_out_of_memory((size_t)n * sizeof(EnlngWSAPollFd));
    }
    for (int i = 0; i < n; i++) {
      pfds[i].fd = (SOCKET)snap[i].fd;
      short ev = 0;
      if (snap[i].mask & ENLNG_REACTOR_READ)
        ev |= ENLNG_POLLRDNORM;
      if (snap[i].mask & ENLNG_REACTOR_WRITE)
        ev |= ENLNG_REACTOR_WIN_POLLWRNORM;
      pfds[i].events = ev;
      pfds[i].revents = 0;
    }

    enlng_wait_begin();
    int pr = enlng_ws.poll_(pfds, (ULONG)n, (int)ms);
    enlng_wait_end();

    if (pr < 0) {
      free(pfds);
      free(snap);
      enlng_throw("reactor_wait: WSAPoll failed.");
    }

    EnlngList *out = enlng_list_create();
    if (pr > 0) {
      for (int i = 0; i < n; i++) {
        short rev = pfds[i].revents;
        if (rev == 0)
          continue;
        bool readable = (rev & (ENLNG_POLLRDNORM | ENLNG_POLLRDBAND)) != 0;
        bool writable = (rev & ENLNG_REACTOR_WIN_POLLWRNORM) != 0;
        bool closed =
            (rev & (ENLNG_POLLERR | ENLNG_POLLHUP | ENLNG_POLLNVAL)) != 0;
        enlng_list_push(out, enlng_reactor_make_event(snap[i].fd, readable,
                                                      writable, closed));
      }
    }
    free(pfds);
    free(snap);
    return enlng_make_list(out);
  }

  if (enlng_ws.select_) {
    int limit = n < (int)FD_SETSIZE ? n : (int)FD_SETSIZE;
    fd_set rd, wr, ex;
    FD_ZERO(&rd);
    FD_ZERO(&wr);
    FD_ZERO(&ex);
    for (int i = 0; i < limit; i++) {
      SOCKET s = (SOCKET)snap[i].fd;
      if (s == INVALID_SOCKET)
        continue;
      if ((snap[i].mask & ENLNG_REACTOR_READ) &&
          rd.fd_count < (unsigned int)FD_SETSIZE)
        rd.fd_array[rd.fd_count++] = s;
      if ((snap[i].mask & ENLNG_REACTOR_WRITE) &&
          wr.fd_count < (unsigned int)FD_SETSIZE)
        wr.fd_array[wr.fd_count++] = s;
      if (ex.fd_count < (unsigned int)FD_SETSIZE)
        ex.fd_array[ex.fd_count++] = s;
    }
    struct timeval tv;
    struct timeval *ptv = NULL;
    if (ms >= 0) {
      tv.tv_sec = (long)(ms / 1000);
      tv.tv_usec = (long)((ms % 1000) * 1000);
      ptv = &tv;
    }
    enlng_wait_begin();
    int sr = enlng_ws.select_(0, &rd, &wr, &ex, ptv);
    enlng_wait_end();
    if (sr < 0) {
      free(snap);
      enlng_throw("reactor_wait: select failed.");
    }
    EnlngList *out = enlng_list_create();
    if (sr > 0) {
      for (int i = 0; i < limit; i++) {
        SOCKET s = (SOCKET)snap[i].fd;
        bool readable = false, writable = false, closed = false;
        for (unsigned int k = 0; k < rd.fd_count; k++) {
          if (rd.fd_array[k] == s) {
            readable = true;
            break;
          }
        }
        for (unsigned int k = 0; k < wr.fd_count; k++) {
          if (wr.fd_array[k] == s) {
            writable = true;
            break;
          }
        }
        for (unsigned int k = 0; k < ex.fd_count; k++) {
          if (ex.fd_array[k] == s) {
            closed = true;
            break;
          }
        }
        if (readable || writable || closed) {
          enlng_list_push(out, enlng_reactor_make_event(snap[i].fd, readable,
                                                        writable, closed));
        }
      }
    }
    free(snap);
    return enlng_make_list(out);
  }

  free(snap);
  enlng_throw("reactor_wait: neither WSAPoll nor select is available.");
  return enlng_make_list(enlng_list_create());
#endif
}

/* reactor_close(r) -> bool */
static inline EnlngVal enlng_builtin_reactor_close(EnlngVal r_val) {
  if (r_val.type != ENLNG_VAL_INT) {
    char msg[200];
    snprintf(msg, sizeof(msg),
             "'reactor_close' needs a reactor handle, but got %s.",
             enlng_kind(r_val));
    enlng_throw(msg);
  }
#if defined(__EMSCRIPTEN__)
  enlng_net_unavailable();
  return enlng_make_bool(false);
#else
  enlng_reactor_lock();
  uint32_t gen = 0;
  int idx = enlng_reactor_decode_handle(r_val, &gen);
  if (idx < 0 || !enlng_reactors[idx].active ||
      enlng_reactors[idx].gen != gen) {
    enlng_reactor_unlock();
    return enlng_make_bool(false);
  }
  EnlngReactorSlot *slot = &enlng_reactors[idx];
#if defined(__linux__)
  if (slot->epfd >= 0) {
    close(slot->epfd);
    slot->epfd = -1;
  }
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) ||   \
    defined(__NetBSD__) || defined(__DragonFly__)
  if (slot->kq >= 0) {
    close(slot->kq);
    slot->kq = -1;
  }
#endif
  free(slot->fds);
  slot->fds = NULL;
  slot->count = 0;
  slot->cap = 0;
  slot->active = false;
  slot->gen = (slot->gen + 1u) & 0xFFFFFu;
  enlng_reactor_unlock();
  return enlng_make_bool(true);
#endif
}

#define ENLNG_REACTOR_BUILTINS(X)                                             \
  X(net_set_nonblocking, 2)                                                   \
  X(reactor_new, 0)                                                           \
  X(reactor_add, 3)                                                           \
  X(reactor_mod, 3)                                                           \
  X(reactor_remove, 2)                                                        \
  X(reactor_wait, 2)                                                          \
  X(reactor_close, 1)

#endif /* ENLNG_WAVE2_REACTOR_INC */

/* =====================================================================
 *   ENLANG WAVE 2 MILESTONE 3 (Pure Portable ANSI C99)
 *   src/wave2_http_ws.inc:
 *     - RFC 3174 SHA-1 (sha1 + enlng_sha1_raw)
 *     - Transport Abstraction (EnlngHttpTransport + enlng_http_server_start_custom)
 *     - Production Multi-Threaded HTTP/1.1 Server, Router, Middleware,
 *       Traversal-Hardened Static File Server, Keep-Alive, Chunked, DoS Caps
 *     - Binary-Safe Multipart Parser (parse_multipart) & SSE (http_sse_format)
 *     - Full RFC 6455 WebSockets (Server + Client)
 * ===================================================================== */

#ifndef ENLNG_WAVE2_HTTP_WS_INC
#define ENLNG_WAVE2_HTTP_WS_INC

/* --- 0. Builtin Table Macro ------------------------------------------- */
#define ENLNG_HTTP_WS_BUILTINS(X)                                             \
  X(sha1, 1)                                                                  \
  X(http_server_new, 0)                                                       \
  X(http_route, 4)                                                            \
  X(http_use, 2)                                                              \
  X(http_serve_static, 3)                                                     \
  X(http_server_start, 2)                                                     \
  X(http_server_stop, 1)                                                      \
  X(http_server_port, 1)                                                      \
  X(_http_next, 1)                                                            \
  X(_http_conn_worker, 0)                                                     \
  X(parse_multipart, 2)                                                       \
  X(http_sse_format, 3)                                                       \
  X(ws_upgrade, 2)                                                            \
  X(ws_connect, 2)                                                            \
  X(ws_send_text, 2)                                                          \
  X(ws_send_bytes, 2)                                                         \
  X(ws_ping, 2)                                                               \
  X(ws_close, 3)                                                              \
  X(ws_recv, 1)

/* --- 1. RFC 3174 SHA-1 ------------------------------------------------- */
typedef struct {
  uint32_t h[5];
  uint64_t bits;
  uint8_t buf[64];
  size_t n;
} EnlngSha1;

static inline uint32_t enlng_sha1_rotl(uint32_t v, int n) {
  return (v << n) | (v >> (32 - n));
}

static inline void enlng_sha1_init(EnlngSha1 *s) {
  s->h[0] = 0x67452301u;
  s->h[1] = 0xEFCDAB89u;
  s->h[2] = 0x98BADCFEu;
  s->h[3] = 0x10325476u;
  s->h[4] = 0xC3D2E1F0u;
  s->bits = 0;
  s->n = 0;
}

static inline void enlng_sha1_block(EnlngSha1 *s, const uint8_t b[64]) {
  uint32_t w[80];
  for (int i = 0; i < 16; i++) {
    w[i] = ((uint32_t)b[i * 4 + 0] << 24) | ((uint32_t)b[i * 4 + 1] << 16) |
           ((uint32_t)b[i * 4 + 2] << 8) | ((uint32_t)b[i * 4 + 3]);
  }
  for (int i = 16; i < 80; i++) {
    w[i] = enlng_sha1_rotl(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
  }
  uint32_t a = s->h[0];
  uint32_t bv = s->h[1];
  uint32_t c = s->h[2];
  uint32_t d = s->h[3];
  uint32_t e = s->h[4];
  for (int i = 0; i < 80; i++) {
    uint32_t f, k;
    if (i < 20) {
      f = (bv & c) | ((~bv) & d);
      k = 0x5A827999u;
    } else if (i < 40) {
      f = bv ^ c ^ d;
      k = 0x6ED9EBA1u;
    } else if (i < 60) {
      f = (bv & c) | (bv & d) | (c & d);
      k = 0x8F1BBCDCu;
    } else {
      f = bv ^ c ^ d;
      k = 0xCA62C1D6u;
    }
    uint32_t temp = enlng_sha1_rotl(a, 5) + f + e + k + w[i];
    e = d;
    d = c;
    c = enlng_sha1_rotl(bv, 30);
    bv = a;
    a = temp;
  }
  s->h[0] += a;
  s->h[1] += bv;
  s->h[2] += c;
  s->h[3] += d;
  s->h[4] += e;
}

static inline void enlng_sha1_update(EnlngSha1 *s, const uint8_t *data, size_t len) {
  if (!data || len == 0)
    return;
  s->bits += (uint64_t)len * 8u;
  size_t i = 0;
  if (s->n > 0) {
    size_t take = 64u - s->n;
    if (take > len)
      take = len;
    memcpy(s->buf + s->n, data, take);
    s->n += take;
    i += take;
    if (s->n == 64u) {
      enlng_sha1_block(s, s->buf);
      s->n = 0;
    }
  }
  while (i + 64u <= len) {
    enlng_sha1_block(s, data + i);
    i += 64u;
  }
  if (i < len) {
    s->n = len - i;
    memcpy(s->buf, data + i, s->n);
  }
}

static inline void enlng_sha1_final(EnlngSha1 *s, uint8_t out[20]) {
  s->buf[s->n++] = 0x80u;
  if (s->n > 56u) {
    if (s->n < 64u)
      memset(s->buf + s->n, 0, 64u - s->n);
    enlng_sha1_block(s, s->buf);
    s->n = 0;
  }
  if (s->n < 56u)
    memset(s->buf + s->n, 0, 56u - s->n);
  for (int k = 0; k < 8; k++)
    s->buf[63 - k] = (uint8_t)(s->bits >> (8 * k));
  enlng_sha1_block(s, s->buf);
  for (int k = 0; k < 5; k++) {
    out[k * 4 + 0] = (uint8_t)(s->h[k] >> 24);
    out[k * 4 + 1] = (uint8_t)(s->h[k] >> 16);
    out[k * 4 + 2] = (uint8_t)(s->h[k] >> 8);
    out[k * 4 + 3] = (uint8_t)(s->h[k]);
  }
  memset(s, 0, sizeof(*s));
}

static inline void enlng_sha1_raw(const uint8_t *data, size_t len, uint8_t out[20]) {
  EnlngSha1 s;
  enlng_sha1_init(&s);
  enlng_sha1_update(&s, data, len);
  enlng_sha1_final(&s, out);
}

static inline EnlngVal enlng_builtin_sha1(EnlngVal input) {
  const uint8_t *p = NULL;
  size_t len = 0;
  enlng_as_byte_slice("sha1", input, &p, &len);
  uint8_t digest[20];
  enlng_sha1_raw(p, len, digest);
  return enlng_hex_lower(digest, 20u);
}

/* --- 2. Transport Abstraction ---------------------------------------- */
#ifndef ENLNG_HTTP_TRANSPORT_DEFINED
#define ENLNG_HTTP_TRANSPORT_DEFINED
typedef struct EnlngHttpTransport {
  void *ctx;
  int (*recv_fn)(void *ctx, uint8_t *buf, size_t len); /* >0 bytes, 0 EOF, -1 err/timeout */
  int (*send_fn)(void *ctx, const uint8_t *buf, size_t len); /* >0 sent, <=0 err */
  void (*close_fn)(void *ctx);
} EnlngHttpTransport;
#endif

/* --- 3. Standalone STW GC / Threading Compatibility -------------------- */
#if !defined(ENLNG_WAVE2_CONCURRENCY_INC) && !defined(ENLNG_NATIVE_THREAD_HOOKS_DEFINED)
static int enlng_http_standalone_gil_active = 0;
static inline void enlng_native_thread_enter(void) {
  if (enlng_threads_on > 0)
    enlng_gil_lock();
}
static inline void enlng_native_thread_leave(void) {
  if (enlng_threads_on > 0)
    enlng_gil_unlock();
}
static inline void enlng_http_standalone_enter_mt(void) {
  if (enlng_threads_on == 0) {
    enlng_gil_lock();
    enlng_threads_on++;
    enlng_http_standalone_gil_active++;
  }
}
static inline void enlng_http_standalone_leave_mt(void) {
  if (enlng_http_standalone_gil_active > 0) {
    enlng_http_standalone_gil_active--;
    if (enlng_threads_on > 0)
      enlng_threads_on--;
    if (enlng_threads_on == 0)
      enlng_gil_unlock();
  }
}
#else
static inline void enlng_http_standalone_enter_mt(void) {}
static inline void enlng_http_standalone_leave_mt(void) {}
#endif

/* Leaf mutex protecting HTTP/WS tables (never allocate GC objects or block I/O inside!) */
#if defined(_WIN32)
static CRITICAL_SECTION enlng_http_mtx;
static LONG enlng_http_mtx_state = 0;
static inline void enlng_http_lock(void) {
  for (;;) {
    LONG s = InterlockedCompareExchange(&enlng_http_mtx_state, 1, 0);
    if (s == 2)
      break;
    if (s == 0) {
      InitializeCriticalSection(&enlng_http_mtx);
      InterlockedExchange(&enlng_http_mtx_state, 2);
      break;
    }
    Sleep(0);
  }
  EnterCriticalSection(&enlng_http_mtx);
}
static inline void enlng_http_unlock(void) {
  LeaveCriticalSection(&enlng_http_mtx);
}
#elif !defined(__EMSCRIPTEN__)
static pthread_mutex_t enlng_http_mtx = PTHREAD_MUTEX_INITIALIZER;
static inline void enlng_http_lock(void) { pthread_mutex_lock(&enlng_http_mtx); }
static inline void enlng_http_unlock(void) { pthread_mutex_unlock(&enlng_http_mtx); }
#else
static inline void enlng_http_lock(void) {}
static inline void enlng_http_unlock(void) {}
#endif

/* --- 4. Pure-C Binary & String Helpers --------------------------------- */
static inline const uint8_t *enlng_memmem_c(const uint8_t *hay, size_t hlen,
                                            const uint8_t *needle, size_t nlen) {
  if (nlen == 0)
    return hay;
  if (!hay || !needle || hlen < nlen)
    return NULL;
  uint8_t first = needle[0];
  size_t limit = hlen - nlen;
  for (size_t i = 0; i <= limit; i++) {
    if (hay[i] == first && (nlen == 1u || memcmp(hay + i + 1u, needle + 1u, nlen - 1u) == 0))
      return hay + i;
  }
  return NULL;
}

static inline char *enlng_strdup_c(const char *s) {
  if (!s)
    s = "";
  size_t len = strlen(s);
  char *d = (char *)malloc(len + 1u);
  if (!d)
    enlng_out_of_memory(len + 1u);
  memcpy(d, s, len + 1u);
  return d;
}

static inline char *enlng_strndup_c(const char *s, size_t n) {
  char *d = (char *)malloc(n + 1u);
  if (!d)
    enlng_out_of_memory(n + 1u);
  if (n > 0 && s)
    memcpy(d, s, n);
  d[n] = '\0';
  return d;
}

/* URL-decode into malloc'd buffer. If plus_as_space is true, '+' -> ' '.
   Returns -1 if embedded NUL (%00) or invalid hex is encountered when strict_pct is true. */
static inline int enlng_url_decode(const char *src, size_t slen, bool plus_as_space,
                                   bool reject_nul, char **out, size_t *out_len) {
  char *buf = (char *)malloc(slen + 1u);
  if (!buf)
    return -1;
  size_t o = 0;
  for (size_t i = 0; i < slen; i++) {
    unsigned char c = (unsigned char)src[i];
    if (c == '\0' && reject_nul) {
      free(buf);
      return -1;
    }
    if (c == '%' && i + 2u < slen) {
      int hi = enlng_hex_nibble((unsigned char)src[i + 1u]);
      int lo = enlng_hex_nibble((unsigned char)src[i + 2u]);
      if (hi >= 0 && lo >= 0) {
        unsigned char dec = (unsigned char)((hi << 4) | lo);
        if (dec == 0 && reject_nul) {
          free(buf);
          return -1;
        }
        buf[o++] = (char)dec;
        i += 2u;
        continue;
      }
    }
    if (plus_as_space && c == '+')
      buf[o++] = ' ';
    else
      buf[o++] = (char)c;
  }
  buf[o] = '\0';
  *out = buf;
  if (out_len)
    *out_len = o;
  return 0;
}

/* --- 5. Multipart Parser & SSE Formatter ------------------------------- */
static inline int enlng_parse_ct_boundary(const char *ct, char **out_bnd, size_t *out_len) {
  if (!ct)
    return -1;
  const char *p = ct;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == ';')
      p++;
    if (!*p)
      break;
    const char *eq = strchr(p, '=');
    const char *semi = strchr(p, ';');
    if (eq && (!semi || eq < semi)) {
      size_t klen = (size_t)(eq - p);
      while (klen > 0 && (p[klen - 1u] == ' ' || p[klen - 1u] == '\t'))
        klen--;
      if (klen == 8u &&
          tolower((unsigned char)p[0]) == 'b' && tolower((unsigned char)p[1]) == 'o' &&
          tolower((unsigned char)p[2]) == 'u' && tolower((unsigned char)p[3]) == 'n' &&
          tolower((unsigned char)p[4]) == 'd' && tolower((unsigned char)p[5]) == 'a' &&
          tolower((unsigned char)p[6]) == 'r' && tolower((unsigned char)p[7]) == 'y') {
        const char *v = eq + 1;
        while (*v == ' ' || *v == '\t')
          v++;
        if (*v == '"') {
          v++;
          char *bnd = (char *)malloc(strlen(v) + 1u);
          if (!bnd)
            return -1;
          size_t bo = 0;
          while (*v && *v != '"') {
            if (*v == '\\' && v[1])
              v++;
            bnd[bo++] = *v++;
          }
          bnd[bo] = '\0';
          if (bo == 0) {
            free(bnd);
            return -1;
          }
          *out_bnd = bnd;
          *out_len = bo;
          return 0;
        } else {
          const char *ve = semi ? semi : (v + strlen(v));
          while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t' || ve[-1] == '\r' || ve[-1] == '\n'))
            ve--;
          size_t bo = (size_t)(ve - v);
          if (bo == 0)
            return -1;
          *out_bnd = enlng_strndup_c(v, bo);
          *out_len = bo;
          return 0;
        }
      }
    }
    if (!semi)
      break;
    p = semi + 1;
  }
  return -1;
}

static inline int enlng_extract_disp_param(const char *hdr, const char *key,
                                           char **out_val, size_t *out_len) {
  size_t klen = strlen(key);
  const char *p = hdr;
  while (*p) {
    while (*p == ' ' || *p == '\t' || *p == ';')
      p++;
    if (!*p)
      break;
    size_t i = 0;
    while (i < klen && p[i] &&
           tolower((unsigned char)p[i]) == tolower((unsigned char)key[i])) {
      i++;
    }
    if (i == klen && p[i] == '=' &&
        (p == hdr || p[-1] == ';' || p[-1] == ' ' || p[-1] == '\t')) {
      const char *v = p + klen + 1;
      while (*v == ' ' || *v == '\t')
        v++;
      if (*v == '"') {
        v++;
        char *buf = (char *)malloc(strlen(v) + 1u);
        if (!buf)
          return -1;
        size_t o = 0;
        while (*v && *v != '"') {
          if (*v == '\\' && v[1])
            v++;
          buf[o++] = *v++;
        }
        buf[o] = '\0';
        *out_val = buf;
        *out_len = o;
        return 0;
      } else {
        const char *ve = strchr(v, ';');
        if (!ve)
          ve = v + strlen(v);
        while (ve > v && (ve[-1] == ' ' || ve[-1] == '\t'))
          ve--;
        size_t o = (size_t)(ve - v);
        *out_val = enlng_strndup_c(v, o);
        *out_len = o;
        return 0;
      }
    }
    const char *semi = strchr(p, ';');
    if (!semi)
      break;
    p = semi + 1;
  }
  return -1;
}

static inline EnlngVal enlng_builtin_parse_multipart(EnlngVal ct_val, EnlngVal body_val) {
  const char *ct = enlng_need_text("parse_multipart", ct_val);
  const uint8_t *body = NULL;
  size_t blen = 0;
  enlng_as_byte_slice("parse_multipart", body_val, &body, &blen);

  char *bnd = NULL;
  size_t bnd_len = 0;
  if (enlng_parse_ct_boundary(ct, &bnd, &bnd_len) != 0 || bnd_len > 256u) {
    free(bnd);
    enlng_throw("parse_multipart: missing or invalid multipart boundary.");
  }

  size_t dlen = 2u + bnd_len;
  uint8_t *delim = (uint8_t *)malloc(dlen + 1u);
  if (!delim) {
    free(bnd);
    enlng_out_of_memory(dlen + 1u);
  }
  delim[0] = '-';
  delim[1] = '-';
  memcpy(delim + 2u, bnd, bnd_len);
  delim[dlen] = '\0';
  free(bnd);

  EnlngList *parts = enlng_list_create();
  EnlngVal parts_val = enlng_make_list(parts);
  EnlngVal *slots[1] = { &parts_val };
  EnlngRootFrame rf = { enlng_native_roots, slots, 1 };
  enlng_native_roots = &rf;
  int prev_extra = enlng_gc_nextra;
  bool used_extra = false;
  if (!enlng_cur_thread && enlng_gc_nextra < (int)(sizeof(enlng_gc_extra) / sizeof(enlng_gc_extra[0]))) {
    enlng_gc_extra[enlng_gc_nextra++] = parts_val;
    used_extra = true;
  }

  const uint8_t *first = enlng_memmem_c(body, blen, delim, dlen);
  if (first) {
    size_t pos = (size_t)(first - body) + dlen;
    for (;;) {
      if (pos + 2u <= blen && body[pos] == '-' && body[pos + 1u] == '-')
        break;
      if (pos + 2u <= blen && body[pos] == '\r' && body[pos + 1u] == '\n')
        pos += 2u;
      else if (pos < blen && body[pos] == '\n')
        pos += 1u;
      else
        break;

      const uint8_t *next_d = enlng_memmem_c(body + pos, blen - pos, delim, dlen);
      if (!next_d)
        break;
      size_t part_end = (size_t)(next_d - body);
      size_t data_end = part_end;
      if (data_end >= pos + 2u && body[data_end - 2u] == '\r' && body[data_end - 1u] == '\n')
        data_end -= 2u;
      else if (data_end >= pos + 1u && body[data_end - 1u] == '\n')
        data_end -= 1u;

      size_t sep_len = 0;
      int h_end = enlng_http_find_hdr_end((const char *)(body + pos), data_end - pos, &sep_len);
      if (h_end >= 0) {
        size_t hlen = (size_t)h_end;
        const char *hraw = (const char *)(body + pos);
        size_t dstart = pos + hlen + sep_len;
        size_t dsz = (data_end >= dstart) ? (data_end - dstart) : 0;

        EnlngVal pmap = enlng_make_map(enlng_map_create());
        EnlngVal hmap = enlng_make_map(enlng_map_create());
        enlng_map_set(pmap, "headers", hmap);
        enlng_map_set(pmap, "name", enlng_make_string(""));
        enlng_map_set(pmap, "filename", enlng_make_null());
        enlng_map_set(pmap, "content_type", enlng_make_null());

        size_t hp = 0;
        while (hp < hlen) {
          size_t le = hp;
          while (le < hlen && hraw[le] != '\n')
            le++;
          size_t ce = (le > hp && hraw[le - 1u] == '\r') ? le - 1u : le;
          if (ce > hp) {
            const char *colon = (const char *)memchr(hraw + hp, ':', ce - hp);
            if (colon && colon > hraw + hp) {
              size_t ks = hp, ke = (size_t)(colon - hraw);
              while (ke > ks && (hraw[ke - 1u] == ' ' || hraw[ke - 1u] == '\t')) ke--;
              while (ks < ke && (hraw[ks] == ' ' || hraw[ks] == '\t')) ks++;
              size_t vs = (size_t)(colon - hraw) + 1u, ve = ce;
              while (vs < ve && (hraw[vs] == ' ' || hraw[vs] == '\t')) vs++;
              while (ve > vs && (hraw[ve - 1u] == ' ' || hraw[ve - 1u] == '\t')) ve--;
              if (ke > ks) {
                char *kl = enlng_strndup_c(hraw + ks, ke - ks);
                for (size_t k = 0; k < ke - ks; k++)
                  kl[k] = (char)tolower((unsigned char)kl[k]);
                char *vv = enlng_strndup_c(hraw + vs, ve - vs);
                enlng_map_set_len(hmap, kl, ke - ks, enlng_make_string_len(vv, ve - vs));
                if (strcmp(kl, "content-disposition") == 0) {
                  char *nm = NULL, *fnm = NULL;
                  size_t nml = 0, fnml = 0;
                  if (enlng_extract_disp_param(vv, "name", &nm, &nml) == 0) {
                    enlng_map_set(pmap, "name", enlng_make_string_len(nm, nml));
                    free(nm);
                  }
                  if (enlng_extract_disp_param(vv, "filename", &fnm, &fnml) == 0) {
                    enlng_map_set(pmap, "filename", enlng_make_string_len(fnm, fnml));
                    free(fnm);
                  }
                } else if (strcmp(kl, "content-type") == 0) {
                  enlng_map_set(pmap, "content_type", enlng_make_string_len(vv, ve - vs));
                }
                free(kl);
                free(vv);
              }
            }
          }
          hp = (le < hlen) ? le + 1u : hlen;
        }

        EnlngBytes *pb = enlng_bytes_create(dsz);
        if (dsz > 0)
          memcpy(pb->data, body + dstart, dsz);
        enlng_map_set(pmap, "data", enlng_make_bytes(pb));
        enlng_list_push(parts, pmap);
      }

      pos = part_end + dlen;
    }
  }

  if (used_extra)
    enlng_gc_nextra = prev_extra;
  enlng_native_roots = rf.prev;
  free(delim);
  return parts_val;
}

static inline EnlngVal enlng_builtin_http_sse_format(EnlngVal event_val,
                                                     EnlngVal data_val,
                                                     EnlngVal id_val) {
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");

  if (event_val.type != ENLNG_VAL_NULL) {
    const char *ev = enlng_need_text("http_sse_format", event_val);
    if (strpbrk(ev, "\r\n") != NULL) {
      free(b.s);
      enlng_throw("http_sse_format: event_name cannot contain CR or LF.");
    }
    if (*ev) {
      enlng_buf_add(&b, "event: ");
      enlng_buf_add(&b, ev);
      enlng_buf_add(&b, "\n");
    }
  }

  if (id_val.type != ENLNG_VAL_NULL) {
    EnlngVal idt = enlng_builtin_to_text(id_val);
    const char *ids = idt.as.s ? idt.as.s : "";
    if (strpbrk(ids, "\r\n") != NULL) {
      free(b.s);
      enlng_throw("http_sse_format: id cannot contain CR or LF.");
    }
    if (*ids) {
      enlng_buf_add(&b, "id: ");
      enlng_buf_add(&b, ids);
      enlng_buf_add(&b, "\n");
    }
  }

  const char *ds = "";
  size_t dlen = 0;
  EnlngVal dt = enlng_make_null();
  if (data_val.type == ENLNG_VAL_STRING && data_val.as.s) {
    ds = data_val.as.s;
    dlen = enlng_str_val_len(data_val);
  } else if (data_val.type == ENLNG_VAL_MAP || data_val.type == ENLNG_VAL_LIST) {
    dt = enlng_builtin_to_json(data_val);
    ds = dt.as.s ? dt.as.s : "";
    dlen = strlen(ds);
  } else if (data_val.type != ENLNG_VAL_NULL) {
    dt = enlng_builtin_to_text(data_val);
    ds = dt.as.s ? dt.as.s : "";
    dlen = strlen(ds);
  }
  (void)dt;

  if (dlen == 0) {
    enlng_buf_add(&b, "data: \n");
  } else {
    size_t pos = 0;
    for (;;) {
      size_t le = pos;
      while (le < dlen && ds[le] != '\n' && ds[le] != '\r')
        le++;
      enlng_buf_add(&b, "data: ");
      if (le > pos) {
        char *line = enlng_strndup_c(ds + pos, le - pos);
        enlng_buf_add(&b, line);
        free(line);
      }
      enlng_buf_add(&b, "\n");
      if (le >= dlen)
        break;
      if (ds[le] == '\r' && le + 1u < dlen && ds[le + 1u] == '\n')
        pos = le + 2u;
      else
        pos = le + 1u;
      if (pos == dlen) {
        enlng_buf_add(&b, "data: \n");
        break;
      }
    }
  }
  enlng_buf_add(&b, "\n");
  EnlngVal res = enlng_make_string_len(b.s, b.n);
  free(b.s);
  return res;
}

/* --- 6. Platform Socket Extensions & TCP Transport --------------------- */
#if !defined(__EMSCRIPTEN__)

#define ENLNG_HTTP_MAX_HDR_BYTES (64u * 1024u)
#define ENLNG_HTTP_MAX_BODY_BYTES (16u * 1024u * 1024u)
#define ENLNG_HTTP_RECV_TIMEOUT_MS 15000
#define ENLNG_WS_MAX_FRAME_BYTES (16u * 1024u * 1024u)

#if defined(_WIN32)
typedef int (WINAPI *EnlngWsGetsocknameFn)(SOCKET, struct sockaddr *, int *);
typedef int (WINAPI *EnlngWsShutdownFn)(SOCKET, int);
static EnlngWsGetsocknameFn enlng_ws_getsockname = NULL;
static EnlngWsShutdownFn enlng_ws_shutdown = NULL;
static int enlng_ws_extra_ready = 0;

static inline void enlng_ws_load_extra(void) {
  if (enlng_ws_extra_ready)
    return;
  HMODULE h = GetModuleHandleA("ws2_32.dll");
  if (!h)
    h = LoadLibraryA("ws2_32.dll");
  if (h) {
    union { FARPROC fp; EnlngWsGetsocknameFn fn; } u1;
    u1.fp = GetProcAddress(h, "getsockname");
    enlng_ws_getsockname = u1.fn;
    union { FARPROC fp; EnlngWsShutdownFn fn; } u2;
    u2.fp = GetProcAddress(h, "shutdown");
    enlng_ws_shutdown = u2.fn;
  }
  enlng_ws_extra_ready = 1;
}

static inline void enlng_sk_shutdown_rw(enlng_sock_t s) {
  enlng_ws_load_extra();
  if (enlng_ws_shutdown && s != ENLNG_BAD_SOCK)
    enlng_ws_shutdown(s, 2);
}

static inline int enlng_sk_bound_port(enlng_sock_t s) {
  enlng_ws_load_extra();
  if (!enlng_ws_getsockname)
    return 0;
  EnlngSockAddrStorage ss;
  memset(&ss, 0, sizeof(ss));
  int slen = (int)sizeof(ss);
  if (enlng_ws_getsockname(s, (struct sockaddr *)&ss, &slen) != 0)
    return 0;
  if (ss.ss_family == ENLNG_AF_INET) {
    const struct sockaddr_in *sa4 = (const struct sockaddr_in *)&ss;
    return (int)enlng_sk_ntohs(sa4->sin_port);
  }
  if (ss.ss_family == ENLNG_AF_INET6) {
    const EnlngSockAddrIn6 *sa6 = (const EnlngSockAddrIn6 *)&ss;
    return (int)enlng_sk_ntohs(sa6->sin6_port);
  }
  return 0;
}

static inline void enlng_format_sockaddr(const struct sockaddr *sa, char *buf, size_t bsz) {
  if (!buf || bsz == 0)
    return;
  buf[0] = '\0';
  if (!sa)
    return;
  if (sa->sa_family == ENLNG_AF_INET) {
    const struct sockaddr_in *sa4 = (const struct sockaddr_in *)sa;
    char ip[64] = "";
    if (enlng_ws.inet_ntop_)
      enlng_ws.inet_ntop_(ENLNG_AF_INET, &sa4->sin_addr, ip, sizeof(ip));
    snprintf(buf, bsz, "%s:%d", ip[0] ? ip : "0.0.0.0", (int)enlng_sk_ntohs(sa4->sin_port));
  } else if (sa->sa_family == ENLNG_AF_INET6) {
    const EnlngSockAddrIn6 *sa6 = (const EnlngSockAddrIn6 *)sa;
    char ip[96] = "";
    if (enlng_ws.inet_ntop_)
      enlng_ws.inet_ntop_(ENLNG_AF_INET6, sa6->sin6_addr, ip, sizeof(ip));
    snprintf(buf, bsz, "[%s]:%d", ip[0] ? ip : "::", (int)enlng_sk_ntohs(sa6->sin6_port));
  }
}

/* Returns 1 if readable, 0 on timeout, -1 on error */
static inline int enlng_sk_wait_read_ms(enlng_sock_t s, int ms) {
  if (s == ENLNG_BAD_SOCK)
    return -1;
  if (enlng_ws.poll_) {
    EnlngWSAPollFd pfd;
    pfd.fd = s;
    pfd.events = ENLNG_POLLRDNORM;
    pfd.revents = 0;
    int r = enlng_ws.poll_(&pfd, 1, ms);
    if (r < 0)
      return -1;
    if (r == 0)
      return 0;
    return 1;
  }
  if (enlng_ws.select_) {
    fd_set rd;
    FD_ZERO(&rd);
    rd.fd_array[0] = s;
    rd.fd_count = 1;
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    int r = enlng_ws.select_(0, &rd, NULL, NULL, &tv);
    if (r < 0)
      return -1;
    return r > 0 ? 1 : 0;
  }
  return 1;
}

#else /* POSIX */

static inline void enlng_sk_shutdown_rw(enlng_sock_t s) {
  if (s != ENLNG_BAD_SOCK)
    shutdown(s, SHUT_RDWR);
}

static inline int enlng_sk_bound_port(enlng_sock_t s) {
  struct sockaddr_storage ss;
  memset(&ss, 0, sizeof(ss));
  socklen_t slen = (socklen_t)sizeof(ss);
  if (getsockname(s, (struct sockaddr *)&ss, &slen) != 0)
    return 0;
  if (ss.ss_family == AF_INET) {
    const struct sockaddr_in *sa4 = (const struct sockaddr_in *)&ss;
    return (int)ntohs(sa4->sin_port);
  }
  if (ss.ss_family == AF_INET6) {
    const struct sockaddr_in6 *sa6 = (const struct sockaddr_in6 *)&ss;
    return (int)ntohs(sa6->sin6_port);
  }
  return 0;
}

static inline void enlng_format_sockaddr(const struct sockaddr *sa, char *buf, size_t bsz) {
  if (!buf || bsz == 0)
    return;
  buf[0] = '\0';
  if (!sa)
    return;
  if (sa->sa_family == AF_INET) {
    const struct sockaddr_in *sa4 = (const struct sockaddr_in *)sa;
    char ip[64] = "";
    inet_ntop(AF_INET, &sa4->sin_addr, ip, sizeof(ip));
    snprintf(buf, bsz, "%s:%d", ip[0] ? ip : "0.0.0.0", (int)ntohs(sa4->sin_port));
  } else if (sa->sa_family == AF_INET6) {
    const struct sockaddr_in6 *sa6 = (const struct sockaddr_in6 *)sa;
    char ip[96] = "";
    inet_ntop(AF_INET6, &sa6->sin6_addr, ip, sizeof(ip));
    snprintf(buf, bsz, "[%s]:%d", ip[0] ? ip : "::", (int)ntohs(sa6->sin6_port));
  }
}

static inline int enlng_sk_wait_read_ms(enlng_sock_t s, int ms) {
  if (s == ENLNG_BAD_SOCK)
    return -1;
  struct pollfd pfd;
  pfd.fd = (int)s;
  pfd.events = POLLIN;
  pfd.revents = 0;
  int r;
  do {
    r = poll(&pfd, 1, ms);
  } while (r < 0 && errno == EINTR);
  if (r < 0)
    return -1;
  return r > 0 ? 1 : 0;
}
#endif

typedef struct {
  enlng_sock_t fd;
} EnlngTcpTpCtx;

static int enlng_tcp_tp_recv(void *ctx, uint8_t *buf, size_t len) {
  EnlngTcpTpCtx *c = (EnlngTcpTpCtx *)ctx;
  if (!c || c->fd == ENLNG_BAD_SOCK)
    return -1;
  return (int)enlng_sk_recv(c->fd, (char *)buf, len);
}

static int enlng_tcp_tp_send(void *ctx, const uint8_t *buf, size_t len) {
  EnlngTcpTpCtx *c = (EnlngTcpTpCtx *)ctx;
  if (!c || c->fd == ENLNG_BAD_SOCK)
    return -1;
  return (int)enlng_sk_send(c->fd, (const char *)buf, len);
}

static void enlng_tcp_tp_close(void *ctx) {
  EnlngTcpTpCtx *c = (EnlngTcpTpCtx *)ctx;
  if (c) {
    if (c->fd != ENLNG_BAD_SOCK) {
      enlng_sk_shutdown_rw(c->fd);
      enlng_sk_close(c->fd);
      c->fd = ENLNG_BAD_SOCK;
    }
    free(c);
  }
}

static inline int enlng_make_tcp_transport(enlng_sock_t fd, EnlngHttpTransport *out_tp) {
  EnlngTcpTpCtx *c = (EnlngTcpTpCtx *)malloc(sizeof(EnlngTcpTpCtx));
  if (!c)
    return -1;
  c->fd = fd;
  out_tp->ctx = c;
  out_tp->recv_fn = enlng_tcp_tp_recv;
  out_tp->send_fn = enlng_tcp_tp_send;
  out_tp->close_fn = enlng_tcp_tp_close;
  return 0;
}

/* Buffered transport reader (preserves pipelined / WS bytes after HTTP boundary) */
typedef struct {
  EnlngHttpTransport tp;
  uint8_t *buf;
  size_t len;
  size_t cap;
  bool owns_tp;
  enlng_sock_t raw_fd;
  bool use_tcp_poll;
} EnlngTpBuf;

static inline int enlng_tp_send_all(EnlngHttpTransport *tp, const uint8_t *data, size_t len) {
  size_t off = 0;
  while (off < len) {
    size_t chunk = len - off;
    if (chunk > 65536u)
      chunk = 65536u;
    enlng_wait_begin();
    int n = tp->send_fn(tp->ctx, data + off, chunk);
    enlng_wait_end();
    if (n <= 0)
      return -1;
    off += (size_t)n;
  }
  return 0;
}

static inline int enlng_tpbuf_append(EnlngTpBuf *tb, const uint8_t *src, size_t n) {
  if (n == 0)
    return 0;
  if (tb->len + n > tb->cap) {
    size_t ncap = tb->cap ? tb->cap * 2u : 4096u;
    while (ncap < tb->len + n)
      ncap *= 2u;
    uint8_t *nb = (uint8_t *)realloc(tb->buf, ncap);
    if (!nb)
      return -1;
    tb->buf = nb;
    tb->cap = ncap;
  }
  memcpy(tb->buf + tb->len, src, n);
  tb->len += n;
  return 0;
}

static inline void enlng_tpbuf_consume(EnlngTpBuf *tb, size_t n) {
  if (n >= tb->len) {
    tb->len = 0;
  } else if (n > 0) {
    memmove(tb->buf, tb->buf + n, tb->len - n);
    tb->len -= n;
  }
}

static inline int enlng_tpbuf_recv_more(EnlngTpBuf *tb) {
  uint8_t tmp[8192];
  enlng_wait_begin();
  int n = tb->tp.recv_fn(tb->tp.ctx, tmp, sizeof(tmp));
  enlng_wait_end();
  if (n <= 0)
    return n;
  if (enlng_tpbuf_append(tb, tmp, (size_t)n) != 0)
    return -1;
  return n;
}

static inline int enlng_tpbuf_read_exact(EnlngTpBuf *tb, uint8_t *dst, size_t need) {
  while (tb->len < need) {
    int n = enlng_tpbuf_recv_more(tb);
    if (n <= 0)
      return -1;
  }
  if (need > 0)
    memcpy(dst, tb->buf, need);
  enlng_tpbuf_consume(tb, need);
  return 0;
}

/* --- 7. HTTP/1.1 Server State, Router, Static, Middleware ------------ */
typedef struct {
  char *method; /* uppercase or "*" */
  char *pattern;
  EnlngVal handler;
} EnlngHttpRoute;

typedef struct {
  char *prefix;   /* normalized, no trailing slash unless "/" */
  char *dir;      /* as given */
  char *real_dir; /* canonical realpath/_fullpath */
} EnlngHttpStatic;

typedef struct EnlngHttpWorkerNode EnlngHttpWorkerNode;
typedef struct EnlngHttpServer EnlngHttpServer;

struct EnlngHttpWorkerNode {
#if defined(_WIN32)
  HANDLE th;
#else
  pthread_t th;
  int started;
#endif
  EnlngHttpServer *srv;
  enlng_sock_t client_fd;
  char remote[128];
  int done;
  EnlngHttpWorkerNode *next;
};

struct EnlngHttpServer {
  int id;
  bool active;
  volatile int running;
  volatile int stop_requested;
  int port;
  enlng_sock_t listen_fd;
  EnlngHttpRoute *routes;
  int nroutes;
  int cap_routes;
  EnlngVal *mws;
  int nmw;
  int cap_mws;
  EnlngHttpStatic *statics;
  int nstatics;
  int cap_statics;
  EnlngVal worker_entry_fn;
  int (*accept_tp_fn)(void *tls_ctx, intptr_t client_fd,
                      EnlngHttpTransport *out_tp, char *remote_buf, size_t rsz);
  void (*close_ctx_fn)(void *tls_ctx);
  void *tls_ctx;
#if defined(_WIN32)
  HANDLE accept_th;
#else
  pthread_t accept_th;
  int accept_started;
#endif
  EnlngHttpWorkerNode *workers;
};

#define ENLNG_HTTP_MAX_SERVERS 64
static EnlngHttpServer *enlng_http_servers[ENLNG_HTTP_MAX_SERVERS];
static int enlng_http_active_servers = 0;

/* Tagged connection handle passed inside req["conn"] so ws_upgrade works inside http_route */
#define ENLNG_HTTP_CONN_TAG ((uint64_t)0x454E484300000000ULL)
#define ENLNG_HTTP_MAX_ACTIVE_CONNS 512

typedef struct {
  bool in_use;
  uint64_t handle;
  EnlngTpBuf *tb;
  bool upgraded;
} EnlngHttpActiveConn;

static EnlngHttpActiveConn enlng_http_active_conns[ENLNG_HTTP_MAX_ACTIVE_CONNS];
static uint32_t enlng_http_conn_seq = 1;

typedef struct EnlngHttpChainCtx {
  EnlngHttpServer *srv;
  int mw_idx;
  int match_kind; /* 0 = 404, 1 = route, 2 = static */
  EnlngVal route_handler;
  const char *static_real_dir;
  char *static_subpath;
  EnlngVal req;
  EnlngVal next_fn;
  EnlngVal resp;
  struct EnlngHttpChainCtx *prev_tls;
  struct EnlngHttpChainCtx *next_global;
} EnlngHttpChainCtx;

static EnlngHttpChainCtx *enlng_http_global_chains = NULL;
static ENLNG_TLS EnlngHttpChainCtx *enlng_http_tls_chain = NULL;
static ENLNG_TLS EnlngHttpWorkerNode *enlng_http_tls_job = NULL;

static inline void enlng_gc_mark_http_roots(void) {
  enlng_http_lock();
  for (int i = 0; i < ENLNG_HTTP_MAX_SERVERS; i++) {
    EnlngHttpServer *s = enlng_http_servers[i];
    if (!s || !s->active)
      continue;
    for (int r = 0; r < s->nroutes; r++)
      enlng_gc_mark_val(s->routes[r].handler);
    for (int m = 0; m < s->nmw; m++)
      enlng_gc_mark_val(s->mws[m]);
    enlng_gc_mark_val(s->worker_entry_fn);
  }
  for (EnlngHttpChainCtx *c = enlng_http_global_chains; c; c = c->next_global) {
    enlng_gc_mark_val(c->route_handler);
    enlng_gc_mark_val(c->req);
    enlng_gc_mark_val(c->next_fn);
    enlng_gc_mark_val(c->resp);
  }
  enlng_http_unlock();
}

static inline EnlngHttpServer *enlng_http_get_server(const char *fn, EnlngVal srv_val) {
  int64_t id = enlng_need_whole(fn, srv_val);
  enlng_http_lock();
  EnlngHttpServer *s = NULL;
  if (id >= 1 && id <= ENLNG_HTTP_MAX_SERVERS)
    s = enlng_http_servers[id - 1];
  if (!s || !s->active)
    s = NULL;
  enlng_http_unlock();
  if (!s) {
    char msg[160];
    snprintf(msg, sizeof(msg), "%s: invalid HTTP server handle.", fn);
    enlng_throw(msg);
  }
  return s;
}

static inline EnlngVal enlng_builtin_http_server_new(void) {
  ENLNG_NET_OK();
  enlng_http_lock();
  int slot = -1;
  for (int i = 0; i < ENLNG_HTTP_MAX_SERVERS; i++) {
    if (!enlng_http_servers[i]) {
      slot = i;
      break;
    }
  }
  if (slot < 0) {
    enlng_http_unlock();
    enlng_throw("http_server_new: too many open HTTP servers.");
  }
  EnlngHttpServer *s = (EnlngHttpServer *)calloc(1, sizeof(EnlngHttpServer));
  if (!s) {
    enlng_http_unlock();
    enlng_out_of_memory(sizeof(EnlngHttpServer));
  }
  s->id = slot + 1;
  s->active = true;
  s->listen_fd = ENLNG_BAD_SOCK;
  s->worker_entry_fn = enlng_make_null();
  enlng_http_servers[slot] = s;
  enlng_http_unlock();
  return enlng_make_int((int64_t)s->id);
}

static inline EnlngVal enlng_builtin_http_route(EnlngVal srv_val, EnlngVal method_val,
                                                EnlngVal pattern_val, EnlngVal handler_val) {
  EnlngHttpServer *s = enlng_http_get_server("http_route", srv_val);
  const char *method = enlng_need_text("http_route", method_val);
  const char *pattern = enlng_need_text("http_route", pattern_val);
  if (handler_val.type != ENLNG_VAL_FUNC || !handler_val.as.fn)
    enlng_throw("http_route: handler must be a function.");
  if (!*method)
    enlng_throw("http_route: method cannot be empty.");
  if (pattern[0] != '/')
    enlng_throw("http_route: pattern must start with '/'.");

  char *m_up = enlng_strdup_c(method);
  for (size_t i = 0; m_up[i]; i++)
    m_up[i] = (char)toupper((unsigned char)m_up[i]);
  char *p_dup = enlng_strdup_c(pattern);

  enlng_http_lock();
  if (s->nroutes >= s->cap_routes) {
    int ncap = s->cap_routes ? s->cap_routes * 2 : 16;
    EnlngHttpRoute *nr = (EnlngHttpRoute *)realloc(
        s->routes, sizeof(EnlngHttpRoute) * (size_t)ncap);
    if (!nr) {
      enlng_http_unlock();
      free(m_up);
      free(p_dup);
      enlng_out_of_memory(sizeof(EnlngHttpRoute) * (size_t)ncap);
    }
    s->routes = nr;
    s->cap_routes = ncap;
  }
  s->routes[s->nroutes].method = m_up;
  s->routes[s->nroutes].pattern = p_dup;
  s->routes[s->nroutes].handler = handler_val;
  s->nroutes++;
  enlng_http_unlock();
  return enlng_make_bool(true);
}

static inline EnlngVal enlng_builtin_http_use(EnlngVal srv_val, EnlngVal mw_val) {
  EnlngHttpServer *s = enlng_http_get_server("http_use", srv_val);
  if (mw_val.type != ENLNG_VAL_FUNC || !mw_val.as.fn)
    enlng_throw("http_use: middleware must be a function.");

  enlng_http_lock();
  if (s->nmw >= s->cap_mws) {
    int ncap = s->cap_mws ? s->cap_mws * 2 : 8;
    EnlngVal *nm = (EnlngVal *)realloc(s->mws, sizeof(EnlngVal) * (size_t)ncap);
    if (!nm) {
      enlng_http_unlock();
      enlng_out_of_memory(sizeof(EnlngVal) * (size_t)ncap);
    }
    s->mws = nm;
    s->cap_mws = ncap;
  }
  s->mws[s->nmw++] = mw_val;
  enlng_http_unlock();
  return enlng_make_bool(true);
}

static inline int enlng_resolve_dir_canonical(const char *dir, char *out, size_t out_sz) {
#if defined(_WIN32)
  char full[4096];
  DWORD n = GetFullPathNameA(dir, (DWORD)sizeof(full), full, NULL);
  if (n == 0 || n >= (DWORD)sizeof(full))
    return -1;
  size_t len = (size_t)n;
  while (len > 3u && (full[len - 1u] == '\\' || full[len - 1u] == '/'))
    full[--len] = '\0';
  DWORD attr = GetFileAttributesA(full);
  if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY) ||
      (attr & FILE_ATTRIBUTE_REPARSE_POINT))
    return -1;
  if (len + 1u > out_sz)
    return -1;
  memcpy(out, full, len + 1u);
  return 0;
#else
  char resolved[4096];
  if (!realpath(dir, resolved))
    return -1;
  struct stat st;
  if (stat(resolved, &st) != 0 || !S_ISDIR(st.st_mode))
    return -1;
  size_t len = strlen(resolved);
  if (len + 1u > out_sz)
    return -1;
  memcpy(out, resolved, len + 1u);
  return 0;
#endif
}

static inline EnlngVal enlng_builtin_http_serve_static(EnlngVal srv_val,
                                                       EnlngVal prefix_val,
                                                       EnlngVal dir_val) {
  EnlngHttpServer *s = enlng_http_get_server("http_serve_static", srv_val);
  const char *prefix = enlng_need_text("http_serve_static", prefix_val);
  const char *dir = enlng_need_text("http_serve_static", dir_val);
  if (!*prefix || prefix[0] != '/')
    enlng_throw("http_serve_static: prefix must start with '/'.");
  if (!*dir)
    enlng_throw("http_serve_static: dir cannot be empty.");

  char canon[4096];
  if (enlng_resolve_dir_canonical(dir, canon, sizeof(canon)) != 0) {
    char msg[300];
    snprintf(msg, sizeof(msg), "http_serve_static: invalid directory '%s'.", dir);
    enlng_throw(msg);
  }

  size_t plen = strlen(prefix);
  while (plen > 1u && prefix[plen - 1u] == '/')
    plen--;

  char *p_dup = enlng_strndup_c(prefix, plen);
  char *d_dup = enlng_strdup_c(dir);
  char *r_dup = enlng_strdup_c(canon);

  enlng_http_lock();
  if (s->nstatics >= s->cap_statics) {
    int ncap = s->cap_statics ? s->cap_statics * 2 : 4;
    EnlngHttpStatic *ns = (EnlngHttpStatic *)realloc(
        s->statics, sizeof(EnlngHttpStatic) * (size_t)ncap);
    if (!ns) {
      enlng_http_unlock();
      free(p_dup);
      free(d_dup);
      free(r_dup);
      enlng_out_of_memory(sizeof(EnlngHttpStatic) * (size_t)ncap);
    }
    s->statics = ns;
    s->cap_statics = ncap;
  }
  s->statics[s->nstatics].prefix = p_dup;
  s->statics[s->nstatics].dir = d_dup;
  s->statics[s->nstatics].real_dir = r_dup;
  s->nstatics++;
  enlng_http_unlock();
  return enlng_make_bool(true);
}

static inline const char *enlng_http_guess_mime(const char *path) {
  const char *dot = strrchr(path, '.');
  if (!dot)
    return "application/octet-stream";
  if (enlng_ci_eq(dot, ".html") || enlng_ci_eq(dot, ".htm"))
    return "text/html; charset=utf-8";
  if (enlng_ci_eq(dot, ".js") || enlng_ci_eq(dot, ".mjs"))
    return "application/javascript; charset=utf-8";
  if (enlng_ci_eq(dot, ".css"))
    return "text/css; charset=utf-8";
  if (enlng_ci_eq(dot, ".json"))
    return "application/json; charset=utf-8";
  if (enlng_ci_eq(dot, ".png"))
    return "image/png";
  if (enlng_ci_eq(dot, ".svg"))
    return "image/svg+xml";
  if (enlng_ci_eq(dot, ".txt"))
    return "text/plain; charset=utf-8";
  if (enlng_ci_eq(dot, ".wasm"))
    return "application/wasm";
  return "application/octet-stream";
}

static inline bool enlng_http_has_bad_traversal_raw(const char *s, size_t len) {
  for (size_t i = 0; i < len; i++) {
    unsigned char c = (unsigned char)s[i];
    if (c == '\0' || c == '\\')
      return true;
    if (c == '%' && i + 2u < len) {
      int hi = enlng_hex_nibble((unsigned char)s[i + 1u]);
      int lo = enlng_hex_nibble((unsigned char)s[i + 2u]);
      if (hi >= 0 && lo >= 0) {
        unsigned char dec = (unsigned char)((hi << 4) | lo);
        if (dec == 0 || dec == '\\')
          return true;
      }
    }
  }
  return false;
}

static inline EnlngVal enlng_http_make_status_resp(int status, const char *body) {
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "status", enlng_make_int((int64_t)status));
  enlng_map_set(m, "body", enlng_make_string(body ? body : ""));
  return m;
}

static inline EnlngVal enlng_http_serve_static_exec(const char *real_dir,
                                                    const char *raw_sub,
                                                    const char *method) {
  size_t raw_len = strlen(raw_sub);
  if (enlng_http_has_bad_traversal_raw(raw_sub, raw_len))
    return enlng_http_make_status_resp(403, "Forbidden");

  char *decoded = NULL;
  size_t dlen = 0;
  if (enlng_url_decode(raw_sub, raw_len, false, true, &decoded, &dlen) != 0) {
    free(decoded);
    return enlng_http_make_status_resp(403, "Forbidden");
  }
  for (size_t i = 0; i < dlen; i++) {
    if (decoded[i] == '\\' || decoded[i] == '\0' || (unsigned char)decoded[i] < 0x20u) {
      free(decoded);
      return enlng_http_make_status_resp(403, "Forbidden");
    }
  }

  /* Reject any ".." path segment */
  EnlngBuf rel = {NULL, 0, 0};
  enlng_buf_add(&rel, "");
  size_t p = 0;
  while (p < dlen) {
    while (p < dlen && decoded[p] == '/')
      p++;
    if (p >= dlen)
      break;
    size_t e = p;
    while (e < dlen && decoded[e] != '/')
      e++;
    size_t sl = e - p;
    if (sl == 2u && decoded[p] == '.' && decoded[p + 1u] == '.') {
      free(decoded);
      free(rel.s);
      return enlng_http_make_status_resp(403, "Forbidden");
    }
    if (sl == 1u && decoded[p] == '.') {
      p = e;
      continue;
    }
    if (rel.n > 0)
      enlng_buf_add(&rel, "/");
    char *seg = enlng_strndup_c(decoded + p, sl);
    enlng_buf_add(&rel, seg);
    free(seg);
    p = e;
  }
  free(decoded);

  if (rel.n == 0) {
    free(rel.s);
    rel.s = enlng_strdup_c("index.html");
    rel.n = strlen(rel.s);
  }

  char joined[4096];
  int jn = snprintf(joined, sizeof(joined), "%s/%s", real_dir, rel.s);
  free(rel.s);
  if (jn < 0 || (size_t)jn >= sizeof(joined))
    return enlng_http_make_status_resp(404, "Not Found");

#if defined(_WIN32)
  for (char *q = joined; *q; q++) {
    if (*q == '/')
      *q = '\\';
  }
  char target[4096];
  DWORD tn = GetFullPathNameA(joined, (DWORD)sizeof(target), target, NULL);
  if (tn == 0 || tn >= (DWORD)sizeof(target))
    return enlng_http_make_status_resp(403, "Forbidden");

  size_t rlen = strlen(real_dir);
  size_t tlen = (size_t)tn;
  bool prefix_ok = (tlen >= rlen);
  if (prefix_ok) {
    for (size_t i = 0; i < rlen; i++) {
      if (tolower((unsigned char)target[i]) != tolower((unsigned char)real_dir[i])) {
        prefix_ok = false;
        break;
      }
    }
  }
  if (!prefix_ok || (tlen > rlen && target[rlen] != '\\')) {
    return enlng_http_make_status_resp(403, "Forbidden");
  }

  /* Verify no directory/file reparse point along relative path */
  char walk[4096];
  snprintf(walk, sizeof(walk), "%s", target);
  for (size_t i = rlen + 1u; i <= tlen; i++) {
    if (walk[i] == '\\' || walk[i] == '\0') {
      char saved = walk[i];
      walk[i] = '\0';
      DWORD wa = GetFileAttributesA(walk);
      walk[i] = saved;
      if (wa == INVALID_FILE_ATTRIBUTES)
        return enlng_http_make_status_resp(404, "Not Found");
      if (wa & FILE_ATTRIBUTE_REPARSE_POINT)
        return enlng_http_make_status_resp(403, "Forbidden");
    }
  }

  DWORD attr = GetFileAttributesA(target);
  if (attr == INVALID_FILE_ATTRIBUTES)
    return enlng_http_make_status_resp(404, "Not Found");
  if (attr & FILE_ATTRIBUTE_DIRECTORY) {
    size_t nl = strlen(target);
    if (nl + 12u >= sizeof(target))
      return enlng_http_make_status_resp(404, "Not Found");
    snprintf(target + nl, sizeof(target) - nl, "\\index.html");
    attr = GetFileAttributesA(target);
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY) ||
        (attr & FILE_ATTRIBUTE_REPARSE_POINT))
      return enlng_http_make_status_resp(404, "Not Found");
  }
#else
  char target[4096];
  if (!realpath(joined, target))
    return enlng_http_make_status_resp(404, "Not Found");
  size_t rlen = strlen(real_dir);
  size_t tlen = strlen(target);
  if (tlen < rlen || strncmp(target, real_dir, rlen) != 0 ||
      (tlen > rlen && target[rlen] != '/')) {
    return enlng_http_make_status_resp(403, "Forbidden");
  }
  struct stat st;
  if (stat(target, &st) != 0)
    return enlng_http_make_status_resp(404, "Not Found");
  if (S_ISDIR(st.st_mode)) {
    size_t nl = strlen(target);
    if (nl + 12u >= sizeof(target))
      return enlng_http_make_status_resp(404, "Not Found");
    snprintf(target + nl, sizeof(target) - nl, "/index.html");
    char idx_real[4096];
    if (!realpath(target, idx_real))
      return enlng_http_make_status_resp(404, "Not Found");
    tlen = strlen(idx_real);
    if (tlen < rlen || strncmp(idx_real, real_dir, rlen) != 0 ||
        (tlen > rlen && idx_real[rlen] != '/'))
      return enlng_http_make_status_resp(403, "Forbidden");
    snprintf(target, sizeof(target), "%s", idx_real);
    if (stat(target, &st) != 0 || !S_ISREG(st.st_mode))
      return enlng_http_make_status_resp(404, "Not Found");
  } else if (!S_ISREG(st.st_mode)) {
    return enlng_http_make_status_resp(403, "Forbidden");
  }
#endif

  FILE *f = fopen(target, "rb");
  if (!f)
    return enlng_http_make_status_resp(404, "Not Found");
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return enlng_http_make_status_resp(500, "Internal Server Error");
  }
  long fsz = ftell(f);
  if (fsz < 0 || (uint64_t)fsz > ENLNG_HTTP_MAX_BODY_BYTES || fseek(f, 0, SEEK_SET) != 0) {
    fclose(f);
    return enlng_http_make_status_resp(fsz < 0 ? 500 : 413,
                                       fsz < 0 ? "Internal Server Error" : "Content Too Large");
  }
  size_t sz = (size_t)fsz;
  EnlngBytes *fb = enlng_bytes_create(sz);
  size_t got = 0;
  while (got < sz) {
    size_t nr = fread(fb->data + got, 1, sz - got, f);
    if (nr == 0)
      break;
    got += nr;
  }
  fclose(f);
  fb->len = got;

  const char *mime = enlng_http_guess_mime(target);
  EnlngVal hm = enlng_make_map(enlng_map_create());
  enlng_map_set(hm, "Content-Type", enlng_make_string(mime));
  if (enlng_ci_eq(method, "HEAD")) {
    char clbuf[32];
    snprintf(clbuf, sizeof(clbuf), "%lu", (unsigned long)got);
    enlng_map_set(hm, "Content-Length", enlng_make_string(clbuf));
    EnlngVal resp = enlng_make_map(enlng_map_create());
    enlng_map_set(resp, "status", enlng_make_int(200));
    enlng_map_set(resp, "headers", hm);
    enlng_map_set(resp, "body", enlng_make_string(""));
    return resp;
  }
  EnlngVal resp = enlng_make_map(enlng_map_create());
  enlng_map_set(resp, "status", enlng_make_int(200));
  enlng_map_set(resp, "headers", hm);
  enlng_map_set(resp, "body", enlng_make_bytes(fb));
  return resp;
}

/* Route matching: returns true on match and fills params_map */
static inline bool enlng_http_match_pattern(const char *pattern, const char *path,
                                            EnlngVal params_map) {
  if (strcmp(pattern, "/*") == 0) {
    const char *rest = (path[0] == '/') ? (path + 1) : path;
    enlng_map_set(params_map, "*", enlng_make_string(rest));
    return true;
  }
  const char *pp = pattern;
  const char *qp = path;
  if (*pp == '/') pp++;
  if (*qp == '/') qp++;
  for (;;) {
    const char *pe = strchr(pp, '/');
    size_t pl = pe ? (size_t)(pe - pp) : strlen(pp);
    if (pl == 1u && pp[0] == '*' && !pe) {
      enlng_map_set(params_map, "*", enlng_make_string(qp));
      return true;
    }
    if (*pp == '\0' && *qp == '\0')
      return true;
    if (*pp == '\0' || *qp == '\0')
      return false;

    const char *qe = strchr(qp, '/');
    size_t ql = qe ? (size_t)(qe - qp) : strlen(qp);
    if (pp[0] == ':' && pl > 1u) {
      char *pname = enlng_strndup_c(pp + 1, pl - 1u);
      char *pval = NULL;
      size_t pvl = 0;
      if (enlng_url_decode(qp, ql, false, true, &pval, &pvl) != 0) {
        free(pname);
        free(pval);
        return false;
      }
      enlng_map_set_len(params_map, pname, pl - 1u, enlng_make_string_len(pval, pvl));
      free(pname);
      free(pval);
    } else {
      if (pl != ql || memcmp(pp, qp, pl) != 0)
        return false;
    }

    if (!pe && !qe)
      return true;
    if (!pe) {
      /* Check if next pattern segment is trailing star (already handled above if pe was present) */
      return false;
    }
    if (!qe) {
      /* e.g. pattern "/static/<star>" vs path "/static" */
      if (strcmp(pe, "/*") == 0) {
        enlng_map_set(params_map, "*", enlng_make_string(""));
        return true;
      }
      return false;
    }
    pp = pe + 1;
    qp = qe + 1;
  }
}

static inline EnlngVal enlng_builtin__http_next(EnlngVal req) {
  EnlngHttpChainCtx *ctx = enlng_http_tls_chain;
  if (!ctx)
    enlng_throw("_http_next: called outside an active HTTP request.");
  ctx->req = req;
  if (ctx->mw_idx < ctx->srv->nmw) {
    EnlngVal mw = ctx->srv->mws[ctx->mw_idx++];
    EnlngVal args[2];
    args[0] = req;
    args[1] = ctx->next_fn;
    return enlng_call_hook(mw, 2, args);
  }
  if (ctx->match_kind == 1)
    return enlng_call_hook(ctx->route_handler, 1, &req);
  if (ctx->match_kind == 2) {
    EnlngVal mv = enlng_map_get(req, "method");
    const char *method = (mv.type == ENLNG_VAL_STRING && mv.as.s) ? mv.as.s : "GET";
    return enlng_http_serve_static_exec(ctx->static_real_dir, ctx->static_subpath, method);
  }
  return enlng_http_make_status_resp(404, "Not Found");
}

static inline const char *enlng_http_reason(int status) {
  switch (status) {
  case 101: return "Switching Protocols";
  case 200: return "OK";
  case 201: return "Created";
  case 204: return "No Content";
  case 301: return "Moved Permanently";
  case 302: return "Found";
  case 304: return "Not Modified";
  case 400: return "Bad Request";
  case 401: return "Unauthorized";
  case 403: return "Forbidden";
  case 404: return "Not Found";
  case 405: return "Method Not Allowed";
  case 413: return "Content Too Large";
  case 431: return "Request Header Fields Too Large";
  case 500: return "Internal Server Error";
  default: return "OK";
  }
}

static inline int enlng_http_send_simple_error(EnlngHttpTransport *tp, int status,
                                               const char *msg) {
  char hdr[512];
  size_t mlen = msg ? strlen(msg) : 0;
  int n = snprintf(hdr, sizeof(hdr),
                   "HTTP/1.1 %d %s\r\nContent-Type: text/plain; charset=utf-8\r\n"
                   "Content-Length: %lu\r\nConnection: close\r\n\r\n",
                   status, enlng_http_reason(status), (unsigned long)mlen);
  if (n <= 0)
    return -1;
  if (enlng_tp_send_all(tp, (const uint8_t *)hdr, (size_t)n) != 0)
    return -1;
  if (mlen > 0 && enlng_tp_send_all(tp, (const uint8_t *)msg, mlen) != 0)
    return -1;
  return 0;
}

static inline int enlng_http_send_response(EnlngHttpTransport *tp, EnlngVal resp,
                                           bool keep_alive, bool is_head) {
  int status = 200;
  EnlngVal headers_val = enlng_make_null();
  EnlngVal body_val = resp;
  EnlngVal stream_val = enlng_make_null();
  bool has_stream = false;

  if (resp.type == ENLNG_VAL_MAP && resp.as.m) {
    bool is_resp_map = enlng_map_has(resp, "body") || enlng_map_has(resp, "stream") ||
                       (enlng_map_has(resp, "status") &&
                        enlng_map_get(resp, "status").type == ENLNG_VAL_INT);
    if (is_resp_map) {
      if (enlng_map_has(resp, "status")) {
        EnlngVal sv = enlng_map_get(resp, "status");
        if (sv.type == ENLNG_VAL_INT)
          status = (int)sv.as.i;
      }
      if (enlng_map_has(resp, "headers"))
        headers_val = enlng_map_get(resp, "headers");
      if (enlng_map_has(resp, "stream")) {
        stream_val = enlng_map_get(resp, "stream");
        if (stream_val.type == ENLNG_VAL_LIST && stream_val.as.l)
          has_stream = true;
      }
      body_val = enlng_map_has(resp, "body") ? enlng_map_get(resp, "body")
                                             : enlng_make_string("");
    }
  }

  EnlngBuf hdr_buf = {NULL, 0, 0};
  enlng_buf_add(&hdr_buf, "");
  bool has_ct = false, has_conn = false, has_cl = false, has_te = false;

  if (headers_val.type == ENLNG_VAL_MAP && headers_val.as.m) {
    EnlngMap *hm = headers_val.as.m;
    for (int i = 0; i < hm->capacity; i++) {
      EnlngMapEntry *e = &hm->entries[i];
      if (e->state != ENLNG_MAP_OCCUPIED)
        continue;
      const char *hk = enlng_entry_key(e);
      if (!hk || !*hk || strpbrk(hk, "\r\n:") != NULL)
        continue;
      EnlngVal hv = enlng_builtin_to_text(e->val);
      const char *hvs = hv.as.s ? hv.as.s : "";
      if (strpbrk(hvs, "\r\n") != NULL)
        continue;
      if (enlng_ci_eq(hk, "content-type")) has_ct = true;
      else if (enlng_ci_eq(hk, "connection")) has_conn = true;
      else if (enlng_ci_eq(hk, "content-length")) has_cl = true;
      else if (enlng_ci_eq(hk, "transfer-encoding")) has_te = true;
      enlng_buf_add(&hdr_buf, hk);
      enlng_buf_add(&hdr_buf, ": ");
      enlng_buf_add(&hdr_buf, hvs);
      enlng_buf_add(&hdr_buf, "\r\n");
    }
  }

  if (has_stream) {
    EnlngBuf out = {NULL, 0, 0};
    char status_line[128];
    snprintf(status_line, sizeof(status_line), "HTTP/1.1 %d %s\r\n",
             status, enlng_http_reason(status));
    enlng_buf_add(&out, status_line);
    enlng_buf_add(&out, hdr_buf.s);
    free(hdr_buf.s);
    if (!has_ct)
      enlng_buf_add(&out, "Content-Type: text/event-stream; charset=utf-8\r\n");
    if (!has_te)
      enlng_buf_add(&out, "Transfer-Encoding: chunked\r\n");
    if (!has_conn)
      enlng_buf_add(&out, keep_alive ? "Connection: keep-alive\r\n" : "Connection: close\r\n");
    enlng_buf_add(&out, "\r\n");
    int rc = enlng_tp_send_all(tp, (const uint8_t *)out.s, out.n);
    free(out.s);
    if (rc != 0)
      return -1;
    if (!is_head) {
      EnlngList *sl = stream_val.as.l;
      for (int i = 0; i < sl->count; i++) {
        EnlngVal item = sl->items[i];
        const uint8_t *cp = NULL;
        size_t cl = 0;
        EnlngVal tmp_t = enlng_make_null();
        if (item.type == ENLNG_VAL_BYTES && item.as.bytes) {
          cp = item.as.bytes->data;
          cl = item.as.bytes->len;
        } else if (item.type == ENLNG_VAL_STRING && item.as.s) {
          cp = (const uint8_t *)item.as.s;
          cl = enlng_str_val_len(item);
        } else {
          tmp_t = enlng_builtin_to_text(item);
          cp = (const uint8_t *)(tmp_t.as.s ? tmp_t.as.s : "");
          cl = strlen((const char *)cp);
        }
        (void)tmp_t;
        if (cl == 0)
          continue;
        char csz[32];
        int cn = snprintf(csz, sizeof(csz), "%lx\r\n", (unsigned long)cl);
        if (enlng_tp_send_all(tp, (const uint8_t *)csz, (size_t)cn) != 0 ||
            enlng_tp_send_all(tp, cp, cl) != 0 ||
            enlng_tp_send_all(tp, (const uint8_t *)"\r\n", 2u) != 0)
          return -1;
      }
      if (enlng_tp_send_all(tp, (const uint8_t *)"0\r\n\r\n", 5u) != 0)
        return -1;
    }
    return 0;
  }

  const uint8_t *bptr = NULL;
  size_t blen = 0;
  const char *default_ct = "text/plain; charset=utf-8";
  EnlngVal tmp_body = enlng_make_null();
  if (body_val.type == ENLNG_VAL_BYTES && body_val.as.bytes) {
    bptr = body_val.as.bytes->data;
    blen = body_val.as.bytes->len;
    default_ct = "application/octet-stream";
  } else if (body_val.type == ENLNG_VAL_STRING && body_val.as.s) {
    bptr = (const uint8_t *)body_val.as.s;
    blen = enlng_str_val_len(body_val);
  } else if (body_val.type == ENLNG_VAL_LIST || body_val.type == ENLNG_VAL_MAP) {
    tmp_body = enlng_builtin_to_json(body_val);
    bptr = (const uint8_t *)(tmp_body.as.s ? tmp_body.as.s : "null");
    blen = strlen((const char *)bptr);
    default_ct = "application/json; charset=utf-8";
  } else if (body_val.type == ENLNG_VAL_NULL) {
    bptr = (const uint8_t *)"";
    blen = 0;
  } else {
    tmp_body = enlng_builtin_to_text(body_val);
    bptr = (const uint8_t *)(tmp_body.as.s ? tmp_body.as.s : "");
    blen = strlen((const char *)bptr);
  }
  (void)tmp_body;

  EnlngBuf out = {NULL, 0, 0};
  char status_line[128];
  snprintf(status_line, sizeof(status_line), "HTTP/1.1 %d %s\r\n",
           status, enlng_http_reason(status));
  enlng_buf_add(&out, status_line);
  enlng_buf_add(&out, hdr_buf.s);
  free(hdr_buf.s);
  if (!has_ct) {
    enlng_buf_add(&out, "Content-Type: ");
    enlng_buf_add(&out, default_ct);
    enlng_buf_add(&out, "\r\n");
  }
  if (!has_cl && status != 204) {
    char clbuf[64];
    snprintf(clbuf, sizeof(clbuf), "Content-Length: %lu\r\n", (unsigned long)blen);
    enlng_buf_add(&out, clbuf);
  }
  if (!has_conn)
    enlng_buf_add(&out, keep_alive ? "Connection: keep-alive\r\n" : "Connection: close\r\n");
  enlng_buf_add(&out, "\r\n");

  int rc = enlng_tp_send_all(tp, (const uint8_t *)out.s, out.n);
  free(out.s);
  if (rc != 0)
    return -1;
  if (!is_head && status != 204 && blen > 0 && bptr) {
    if (enlng_tp_send_all(tp, bptr, blen) != 0)
      return -1;
  }
  return 0;
}

static inline uint64_t enlng_http_register_active_conn(EnlngTpBuf *tb) {
  enlng_http_lock();
  uint64_t h = 0;
  for (int i = 0; i < ENLNG_HTTP_MAX_ACTIVE_CONNS; i++) {
    if (!enlng_http_active_conns[i].in_use) {
      uint32_t seq = enlng_http_conn_seq++;
      if (enlng_http_conn_seq == 0)
        enlng_http_conn_seq = 1;
      h = ENLNG_HTTP_CONN_TAG | ((uint64_t)seq << 12) | (uint64_t)i;
      enlng_http_active_conns[i].in_use = true;
      enlng_http_active_conns[i].handle = h;
      enlng_http_active_conns[i].tb = tb;
      enlng_http_active_conns[i].upgraded = false;
      break;
    }
  }
  enlng_http_unlock();
  return h;
}

static inline bool enlng_http_unregister_active_conn(uint64_t h) {
  if (h == 0)
    return false;
  bool was_upgraded = false;
  enlng_http_lock();
  int idx = (int)(h & 0xFFFu);
  if (idx >= 0 && idx < ENLNG_HTTP_MAX_ACTIVE_CONNS &&
      enlng_http_active_conns[idx].in_use &&
      enlng_http_active_conns[idx].handle == h) {
    was_upgraded = enlng_http_active_conns[idx].upgraded;
    enlng_http_active_conns[idx].in_use = false;
    enlng_http_active_conns[idx].handle = 0;
    enlng_http_active_conns[idx].tb = NULL;
    enlng_http_active_conns[idx].upgraded = false;
  }
  enlng_http_unlock();
  return was_upgraded;
}

static inline void enlng_http_parse_query_into(const char *qstr, size_t qlen,
                                               EnlngVal qmap) {
  size_t pos = 0;
  while (pos < qlen) {
    const char *amp = (const char *)memchr(qstr + pos, '&', qlen - pos);
    size_t end = amp ? (size_t)(amp - qstr) : qlen;
    if (end > pos) {
      const char *eq = (const char *)memchr(qstr + pos, '=', end - pos);
      size_t kl = eq ? (size_t)(eq - (qstr + pos)) : (end - pos);
      char *kd = NULL, *vd = NULL;
      size_t kdl = 0, vdl = 0;
      if (enlng_url_decode(qstr + pos, kl, true, true, &kd, &kdl) == 0 && kdl > 0) {
        if (eq) {
          size_t vs = (size_t)(eq - qstr) + 1u;
          if (enlng_url_decode(qstr + vs, end - vs, true, true, &vd, &vdl) == 0) {
            enlng_map_set_len(qmap, kd, kdl, enlng_make_string_len(vd, vdl));
          }
        } else {
          enlng_map_set_len(qmap, kd, kdl, enlng_make_string(""));
        }
      }
      free(kd);
      free(vd);
    }
    pos = end + 1u;
  }
}

static inline int enlng_http_run_chain_guarded(EnlngHttpChainCtx *chain) {
  volatile int caught = 0;
  int saved_eg = enlng_try_stack.eg_depth;
  EnlngRootFrame *saved_roots_eg = enlng_native_roots;
  int saved_trace = enlng_trace_depth();
  if (saved_eg < ENLNG_MAX_TRY) {
    enlng_try_stack.eg_depth = saved_eg + 1;
    if (setjmp(enlng_try_stack.eg_jb[saved_eg]) == 0) {
      chain->resp = enlng_builtin__http_next(chain->req);
    } else {
      caught = 1;
    }
    enlng_try_stack.eg_depth = saved_eg;
    enlng_native_roots = saved_roots_eg;
    enlng_trace_restore(saved_trace);
  } else {
    chain->resp = enlng_builtin__http_next(chain->req);
  }
  return caught;
}

static inline EnlngVal enlng_builtin__http_conn_worker(void) {
  EnlngHttpWorkerNode *job = enlng_http_tls_job;
  if (!job || !job->srv)
    return enlng_make_null();

  EnlngHttpServer *srv = job->srv;
  EnlngHttpTransport tp;
  memset(&tp, 0, sizeof(tp));
  char remote_buf[128];
  snprintf(remote_buf, sizeof(remote_buf), "%s", job->remote);

  enlng_sock_set_timeout_ms(job->client_fd, ENLNG_HTTP_RECV_TIMEOUT_MS);

  if (srv->accept_tp_fn) {
    enlng_wait_begin();
    int rc = srv->accept_tp_fn(srv->tls_ctx, (intptr_t)job->client_fd, &tp,
                               remote_buf, sizeof(remote_buf));
    enlng_wait_end();
    if (rc != 0 || !tp.recv_fn || !tp.send_fn || !tp.close_fn) {
      if (rc == 0 && tp.close_fn) {
        enlng_wait_begin();
        tp.close_fn(tp.ctx);
        enlng_wait_end();
      } else if (job->client_fd != ENLNG_BAD_SOCK) {
        enlng_sk_shutdown_rw(job->client_fd);
        enlng_sk_close(job->client_fd);
      }
      return enlng_make_null();
    }
  } else {
    if (enlng_make_tcp_transport(job->client_fd, &tp) != 0) {
      enlng_sk_shutdown_rw(job->client_fd);
      enlng_sk_close(job->client_fd);
      return enlng_make_null();
    }
  }

  EnlngTpBuf tb;
  memset(&tb, 0, sizeof(tb));
  tb.tp = tp;
  tb.owns_tp = true;
  tb.raw_fd = job->client_fd;
  tb.use_tcp_poll = (srv->accept_tp_fn == NULL);

  while (!srv->stop_requested) {
    /* For idle Keep-Alive plain TCP connections, poll in 100ms slices so http_server_stop wakes immediately */
    if (tb.len == 0 && tb.use_tcp_poll) {
      int waited = 0;
      bool timed_out = false;
      bool ready = false;
      while (!srv->stop_requested) {
        enlng_wait_begin();
        int pr = enlng_sk_wait_read_ms(tb.raw_fd, 100);
        enlng_wait_end();
        if (pr > 0) {
          ready = true;
          break;
        }
        if (pr < 0) {
          timed_out = true;
          break;
        }
        waited += 100;
        if (waited >= ENLNG_HTTP_RECV_TIMEOUT_MS) {
          timed_out = true;
          break;
        }
      }
      if (srv->stop_requested || timed_out || !ready)
        break;
    }

    int hdr_pos = -1;
    size_t sep_len = 0;
    bool hdr_too_large = false;
    bool eof_before_hdr = false;
    for (;;) {
      if (tb.len > 0) {
        size_t scan_len = tb.len > ENLNG_HTTP_MAX_HDR_BYTES ? ENLNG_HTTP_MAX_HDR_BYTES : tb.len;
        hdr_pos = enlng_http_find_hdr_end((const char *)tb.buf, scan_len, &sep_len);
        if (hdr_pos >= 0)
          break;
        if (tb.len >= ENLNG_HTTP_MAX_HDR_BYTES) {
          hdr_too_large = true;
          break;
        }
      }
      int n = enlng_tpbuf_recv_more(&tb);
      if (n <= 0) {
        eof_before_hdr = true;
        break;
      }
    }
    if (hdr_too_large) {
      enlng_http_send_simple_error(&tb.tp, 431, "Request Header Fields Too Large");
      break;
    }
    if (eof_before_hdr || hdr_pos < 0)
      break;

    /* Parse request line & headers */
    const char *hraw = (const char *)tb.buf;
    size_t hlen = (size_t)hdr_pos;
    size_t line_end = 0;
    while (line_end < hlen && hraw[line_end] != '\n')
      line_end++;
    size_t rl_end = (line_end > 0 && hraw[line_end - 1u] == '\r') ? line_end - 1u : line_end;
    const char *sp1 = (const char *)memchr(hraw, ' ', rl_end);
    if (!sp1 || sp1 == hraw) {
      enlng_http_send_simple_error(&tb.tp, 400, "Bad Request");
      break;
    }
    size_t mlen = (size_t)(sp1 - hraw);
    const char *tstart = sp1 + 1;
    while (tstart < hraw + rl_end && *tstart == ' ')
      tstart++;
    const char *sp2 = (const char *)memchr(tstart, ' ', (size_t)(hraw + rl_end - tstart));
    if (!sp2 || sp2 == tstart) {
      enlng_http_send_simple_error(&tb.tp, 400, "Bad Request");
      break;
    }
    size_t tlen = (size_t)(sp2 - tstart);
    const char *vstart = sp2 + 1;
    while (vstart < hraw + rl_end && *vstart == ' ')
      vstart++;
    size_t vlen = (size_t)(hraw + rl_end - vstart);

    bool is_http10 = (vlen >= 8u && memcmp(vstart, "HTTP/1.0", 8u) == 0);
    bool keep_alive = !is_http10;
    bool has_cl = false;
    bool is_chunked = false;
    bool bad_cl = false;
    size_t cl_val = 0;

    char *method_str = enlng_strndup_c(hraw, mlen);
    for (size_t i = 0; i < mlen; i++)
      method_str[i] = (char)toupper((unsigned char)method_str[i]);
    char *raw_target = enlng_strndup_c(tstart, tlen);

    EnlngVal hmap = enlng_make_map(enlng_map_create());
    EnlngVal req = enlng_make_map(enlng_map_create());
    EnlngVal qmap = enlng_make_map(enlng_map_create());
    EnlngVal pmap = enlng_make_map(enlng_map_create());

    /* Anchor req while reading body / running handlers */
    EnlngHttpChainCtx chain;
    memset(&chain, 0, sizeof(chain));
    chain.srv = srv;
    chain.req = req;
    chain.next_fn = enlng_make_closure("_http_next", "next", true, 0, NULL);
    chain.resp = enlng_make_null();
    chain.route_handler = enlng_make_null();

    EnlngVal *rf_slots[4] = { &chain.req, &chain.next_fn, &chain.resp, &chain.route_handler };
    EnlngRootFrame rf = { enlng_native_roots, rf_slots, 4 };
    enlng_native_roots = &rf;
    enlng_http_lock();
    chain.next_global = enlng_http_global_chains;
    enlng_http_global_chains = &chain;
    enlng_http_unlock();

    size_t hp = (line_end < hlen) ? line_end + 1u : hlen;
    while (hp < hlen) {
      size_t le = hp;
      while (le < hlen && hraw[le] != '\n')
        le++;
      size_t ce = (le > hp && hraw[le - 1u] == '\r') ? le - 1u : le;
      if (ce > hp) {
        const char *colon = (const char *)memchr(hraw + hp, ':', ce - hp);
        if (colon && colon > hraw + hp) {
          size_t ks = hp, ke = (size_t)(colon - hraw);
          while (ke > ks && (hraw[ke - 1u] == ' ' || hraw[ke - 1u] == '\t')) ke--;
          while (ks < ke && (hraw[ks] == ' ' || hraw[ks] == '\t')) ks++;
          size_t vs = (size_t)(colon - hraw) + 1u, ve = ce;
          while (vs < ve && (hraw[vs] == ' ' || hraw[vs] == '\t')) vs++;
          while (ve > vs && (hraw[ve - 1u] == ' ' || hraw[ve - 1u] == '\t')) ve--;
          if (ke > ks) {
            char *kl = enlng_strndup_c(hraw + ks, ke - ks);
            for (size_t i = 0; i < ke - ks; i++)
              kl[i] = (char)tolower((unsigned char)kl[i]);
            char *vv = enlng_strndup_c(hraw + vs, ve - vs);
            enlng_map_set_len(hmap, kl, ke - ks, enlng_make_string_len(vv, ve - vs));
            if (strcmp(kl, "connection") == 0) {
              if (enlng_ci_contains(vv, "close"))
                keep_alive = false;
              else if (is_http10 && enlng_ci_contains(vv, "keep-alive"))
                keep_alive = true;
            } else if (strcmp(kl, "transfer-encoding") == 0) {
              if (enlng_ci_contains(vv, "chunked"))
                is_chunked = true;
            } else if (strcmp(kl, "content-length") == 0) {
              if (vv[0] == '\0') {
                bad_cl = true;
              } else {
                for (size_t i = 0; vv[i]; i++) {
                  if (!isdigit((unsigned char)vv[i])) {
                    bad_cl = true;
                    break;
                  }
                }
                if (!bad_cl) {
                  unsigned long long clv = strtoull(vv, NULL, 10);
                  if (clv > (unsigned long long)ENLNG_HTTP_MAX_BODY_BYTES) {
                    cl_val = (size_t)ENLNG_HTTP_MAX_BODY_BYTES + 1u;
                  } else {
                    cl_val = (size_t)clv;
                  }
                  has_cl = true;
                }
              }
            }
            free(kl);
            free(vv);
          }
        }
      }
      hp = (le < hlen) ? le + 1u : hlen;
    }

    enlng_tpbuf_consume(&tb, hlen + sep_len);

    bool abort_conn = false;
    if (bad_cl) {
      enlng_http_send_simple_error(&tb.tp, 400, "Bad Request");
      abort_conn = true;
    } else if (has_cl && cl_val > ENLNG_HTTP_MAX_BODY_BYTES) {
      enlng_http_send_simple_error(&tb.tp, 413, "Content Too Large");
      abort_conn = true;
    }

    uint8_t *body_buf = NULL;
    size_t body_len = 0;
    if (!abort_conn && is_chunked) {
      /* Incremental chunked body decoder on tb.buf */
      size_t body_cap = 0;
      for (;;) {
        const uint8_t *crlf = enlng_memmem_c(tb.buf, tb.len, (const uint8_t *)"\r\n", 2u);
        while (!crlf) {
          if (tb.len > 4096u) {
            abort_conn = true;
            enlng_http_send_simple_error(&tb.tp, 400, "Bad Request");
            break;
          }
          if (enlng_tpbuf_recv_more(&tb) <= 0) {
            abort_conn = true;
            break;
          }
          crlf = enlng_memmem_c(tb.buf, tb.len, (const uint8_t *)"\r\n", 2u);
        }
        if (abort_conn)
          break;
        size_t line_sz = (size_t)(crlf - tb.buf);
        size_t chunk_sz = 0;
        int got_d = 0;
        for (size_t i = 0; i < line_sz; i++) {
          char ch = (char)tb.buf[i];
          if (ch == ';' || ch == ' ' || ch == '\t')
            break;
          int d = enlng_hex_nibble((unsigned char)ch);
          if (d < 0) {
            abort_conn = true;
            enlng_http_send_simple_error(&tb.tp, 400, "Bad Request");
            break;
          }
          got_d = 1;
          if (chunk_sz > (ENLNG_HTTP_MAX_BODY_BYTES >> 4)) {
            abort_conn = true;
            enlng_http_send_simple_error(&tb.tp, 413, "Content Too Large");
            break;
          }
          chunk_sz = (chunk_sz << 4) | (size_t)d;
        }
        if (abort_conn)
          break;
        if (!got_d) {
          abort_conn = true;
          enlng_http_send_simple_error(&tb.tp, 400, "Bad Request");
          break;
        }
        enlng_tpbuf_consume(&tb, line_sz + 2u);
        if (chunk_sz == 0) {
          /* Consume trailers until empty line \r\n */
          for (;;) {
            if (tb.len >= 2u && tb.buf[0] == '\r' && tb.buf[1] == '\n') {
              enlng_tpbuf_consume(&tb, 2u);
              break;
            }
            const uint8_t *tl = enlng_memmem_c(tb.buf, tb.len, (const uint8_t *)"\r\n", 2u);
            while (!tl) {
              if (tb.len > 4096u || enlng_tpbuf_recv_more(&tb) <= 0) {
                abort_conn = true;
                break;
              }
              tl = enlng_memmem_c(tb.buf, tb.len, (const uint8_t *)"\r\n", 2u);
            }
            if (abort_conn)
              break;
            enlng_tpbuf_consume(&tb, (size_t)(tl - tb.buf) + 2u);
          }
          break;
        }
        if (chunk_sz > ENLNG_HTTP_MAX_BODY_BYTES - body_len) {
          abort_conn = true;
          enlng_http_send_simple_error(&tb.tp, 413, "Content Too Large");
          break;
        }
        while (tb.len < chunk_sz + 2u) {
          if (enlng_tpbuf_recv_more(&tb) <= 0) {
            abort_conn = true;
            break;
          }
        }
        if (abort_conn)
          break;
        if (tb.buf[chunk_sz] != '\r' || tb.buf[chunk_sz + 1u] != '\n') {
          abort_conn = true;
          enlng_http_send_simple_error(&tb.tp, 400, "Bad Request");
          break;
        }
        if (body_len + chunk_sz > body_cap) {
          size_t ncap = body_cap ? body_cap * 2u : 4096u;
          while (ncap < body_len + chunk_sz)
            ncap *= 2u;
          uint8_t *nb = (uint8_t *)realloc(body_buf, ncap);
          if (!nb) {
            abort_conn = true;
            break;
          }
          body_buf = nb;
          body_cap = ncap;
        }
        memcpy(body_buf + body_len, tb.buf, chunk_sz);
        body_len += chunk_sz;
        enlng_tpbuf_consume(&tb, chunk_sz + 2u);
      }
    } else if (!abort_conn && has_cl && cl_val > 0) {
      body_buf = (uint8_t *)malloc(cl_val);
      if (!body_buf) {
        abort_conn = true;
      } else {
        if (enlng_tpbuf_read_exact(&tb, body_buf, cl_val) != 0)
          abort_conn = true;
        else
          body_len = cl_val;
      }
    }

    uint64_t active_conn_handle = 0;
    bool was_upgraded = false;

    if (!abort_conn) {
      const char *qmark = strchr(raw_target, '?');
      size_t path_raw_len = qmark ? (size_t)(qmark - raw_target) : strlen(raw_target);
      char *path_str = enlng_strndup_c(raw_target, path_raw_len);
      if (qmark)
        enlng_http_parse_query_into(qmark + 1, strlen(qmark + 1), qmap);

      active_conn_handle = enlng_http_register_active_conn(&tb);

      enlng_map_set(req, "method", enlng_make_string(method_str));
      enlng_map_set(req, "path", enlng_make_string(path_str));
      enlng_map_set(req, "raw_path", enlng_make_string(raw_target));
      enlng_map_set(req, "query", qmap);
      enlng_map_set(req, "params", pmap);
      enlng_map_set(req, "headers", hmap);
      enlng_map_set(req, "body", enlng_make_string_len(body_buf ? (const char *)body_buf : "", body_len));
      EnlngBytes *bb = enlng_bytes_create(body_len);
      if (body_len > 0 && body_buf)
        memcpy(bb->data, body_buf, body_len);
      enlng_map_set(req, "body_bytes", enlng_make_bytes(bb));
      enlng_map_set(req, "remote", enlng_make_string(remote_buf));
      if (active_conn_handle != 0)
        enlng_map_set(req, "conn", enlng_make_int((int64_t)active_conn_handle));

      /* Match route or static mount */
      enlng_http_lock();
      for (int i = 0; i < srv->nroutes; i++) {
        EnlngHttpRoute *rt = &srv->routes[i];
        if (strcmp(rt->method, "*") == 0 || strcmp(rt->method, method_str) == 0) {
          if (enlng_http_match_pattern(rt->pattern, path_str, pmap)) {
            chain.match_kind = 1;
            chain.route_handler = rt->handler;
            break;
          }
        }
      }
      if (chain.match_kind == 0 &&
          (strcmp(method_str, "GET") == 0 || strcmp(method_str, "HEAD") == 0)) {
        for (int i = 0; i < srv->nstatics; i++) {
          EnlngHttpStatic *st = &srv->statics[i];
          size_t pl = strlen(st->prefix);
          if (pl == 1u && st->prefix[0] == '/') {
            chain.match_kind = 2;
            chain.static_real_dir = st->real_dir;
            chain.static_subpath = enlng_strdup_c(path_str);
            break;
          }
          if (strncmp(path_str, st->prefix, pl) == 0 &&
              (path_str[pl] == '\0' || path_str[pl] == '/')) {
            chain.match_kind = 2;
            chain.static_real_dir = st->real_dir;
            chain.static_subpath = enlng_strdup_c(path_str + pl);
            break;
          }
        }
      }
      enlng_http_unlock();

      chain.prev_tls = enlng_http_tls_chain;
      enlng_http_tls_chain = &chain;

      int caught = enlng_http_run_chain_guarded(&chain);

      enlng_http_tls_chain = chain.prev_tls;
      was_upgraded = enlng_http_unregister_active_conn(active_conn_handle);

      if (!was_upgraded) {
        if (caught) {
          if (enlng_http_send_simple_error(&tb.tp, 500, "Internal Server Error") != 0)
            abort_conn = true;
        } else {
          bool is_head = strcmp(method_str, "HEAD") == 0;
          if (enlng_http_send_response(&tb.tp, chain.resp, keep_alive, is_head) != 0)
            abort_conn = true;
        }
      }

      free(chain.static_subpath);
      free(path_str);
    }

    /* Unlink chain from global root list and pop RootFrame */
    enlng_http_lock();
    EnlngHttpChainCtx **pp = &enlng_http_global_chains;
    while (*pp) {
      if (*pp == &chain) {
        *pp = chain.next_global;
        break;
      }
      pp = &(*pp)->next_global;
    }
    enlng_http_unlock();
    enlng_native_roots = rf.prev;

    free(body_buf);
    free(method_str);
    free(raw_target);

    if (was_upgraded) {
      tb.owns_tp = false; /* Transport ownership transferred to WS handle */
      break;
    }
    if (abort_conn || !keep_alive)
      break;
  }

  if (tb.owns_tp && tb.tp.close_fn) {
    enlng_wait_begin();
    tb.tp.close_fn(tb.tp.ctx);
    enlng_wait_end();
  }
  free(tb.buf);
  return enlng_make_null();
}

#if defined(_WIN32)
static DWORD WINAPI enlng_http_worker_thread(LPVOID arg) {
#else
static void *enlng_http_worker_thread(void *arg) {
#endif
  EnlngHttpWorkerNode *job = (EnlngHttpWorkerNode *)arg;
  enlng_http_tls_job = job;
  if (enlng_thread_call_hook) {
#if !defined(ENLNG_WAVE2_CONCURRENCY_INC) && !defined(ENLNG_NATIVE_THREAD_HOOKS_DEFINED)
    enlng_native_thread_enter();
#endif
    char err[512];
    int failed = 0;
    enlng_thread_call_hook(job->srv->worker_entry_fn, err, sizeof(err), &failed);
#if !defined(ENLNG_WAVE2_CONCURRENCY_INC) && !defined(ENLNG_NATIVE_THREAD_HOOKS_DEFINED)
    enlng_native_thread_leave();
#endif
  } else {
    enlng_native_thread_enter();
    (void)enlng_builtin__http_conn_worker();
    enlng_native_thread_leave();
  }
  enlng_http_tls_job = NULL;
  enlng_http_lock();
  job->done = 1;
  enlng_http_unlock();
#if defined(_WIN32)
  return 0;
#else
  return NULL;
#endif
}

static inline void enlng_http_reap_done_workers(EnlngHttpServer *srv) {
  EnlngHttpWorkerNode *to_join = NULL;
  enlng_http_lock();
  EnlngHttpWorkerNode **pp = &srv->workers;
  while (*pp) {
    EnlngHttpWorkerNode *cur = *pp;
    if (cur->done) {
      *pp = cur->next;
      cur->next = to_join;
      to_join = cur;
    } else {
      pp = &cur->next;
    }
  }
  enlng_http_unlock();

  while (to_join) {
    EnlngHttpWorkerNode *cur = to_join;
    to_join = cur->next;
#if defined(_WIN32)
    if (cur->th) {
      enlng_wait_begin();
      WaitForSingleObject(cur->th, INFINITE);
      enlng_wait_end();
      CloseHandle(cur->th);
    }
#else
    if (cur->started) {
      enlng_wait_begin();
      pthread_join(cur->th, NULL);
      enlng_wait_end();
    }
#endif
    free(cur);
  }
}

#if defined(_WIN32)
static DWORD WINAPI enlng_http_accept_thread(LPVOID arg) {
#else
static void *enlng_http_accept_thread(void *arg) {
#endif
  EnlngHttpServer *srv = (EnlngHttpServer *)arg;
  enlng_native_thread_enter();
  while (!srv->stop_requested) {
#if defined(_WIN32)
    EnlngSockAddrStorage sa;
    memset(&sa, 0, sizeof(sa));
    int salen = (int)sizeof(sa);
    enlng_wait_begin();
    enlng_sock_t c = enlng_ws.accept_(srv->listen_fd, (struct sockaddr *)&sa, &salen);
    enlng_wait_end();
#else
    struct sockaddr_storage sa;
    memset(&sa, 0, sizeof(sa));
    socklen_t salen = (socklen_t)sizeof(sa);
    enlng_wait_begin();
    enlng_sock_t c = accept(srv->listen_fd, (struct sockaddr *)&sa, &salen);
    enlng_wait_end();
#endif
    if (c == ENLNG_BAD_SOCK) {
      if (srv->stop_requested)
        break;
#if !defined(_WIN32)
      if (errno == EINTR)
        continue;
#endif
      break;
    }
    if (srv->stop_requested) {
      enlng_sk_shutdown_rw(c);
      enlng_sk_close(c);
      break;
    }
    enlng_http_reap_done_workers(srv);

    EnlngHttpWorkerNode *job = (EnlngHttpWorkerNode *)calloc(1, sizeof(EnlngHttpWorkerNode));
    if (!job) {
      enlng_sk_shutdown_rw(c);
      enlng_sk_close(c);
      continue;
    }
    job->srv = srv;
    job->client_fd = c;
    enlng_format_sockaddr((const struct sockaddr *)&sa, job->remote, sizeof(job->remote));

    enlng_http_lock();
    job->next = srv->workers;
    srv->workers = job;
    enlng_http_unlock();

#if defined(_WIN32)
    job->th = CreateThread(NULL, ENLNG_THREAD_STACK, enlng_http_worker_thread, job,
                           STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
    if (!job->th) {
      enlng_http_lock();
      EnlngHttpWorkerNode **pp = &srv->workers;
      while (*pp) {
        if (*pp == job) { *pp = job->next; break; }
        pp = &(*pp)->next;
      }
      enlng_http_unlock();
      enlng_sk_shutdown_rw(c);
      enlng_sk_close(c);
      free(job);
    }
#else
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, ENLNG_THREAD_STACK);
    int rc = pthread_create(&job->th, &attr, enlng_http_worker_thread, job);
    pthread_attr_destroy(&attr);
    if (rc == 0) {
      job->started = 1;
    } else {
      enlng_http_lock();
      EnlngHttpWorkerNode **pp = &srv->workers;
      while (*pp) {
        if (*pp == job) { *pp = job->next; break; }
        pp = &(*pp)->next;
      }
      enlng_http_unlock();
      enlng_sk_shutdown_rw(c);
      enlng_sk_close(c);
      free(job);
    }
#endif
  }
  enlng_native_thread_leave();
#if defined(_WIN32)
  return 0;
#else
  return NULL;
#endif
}

static inline EnlngVal enlng_http_server_start_custom(
    EnlngVal srv_val, int port,
    int (*accept_tp_fn)(void *tls_ctx, intptr_t client_fd,
                        EnlngHttpTransport *out_tp, char *remote_buf, size_t rsz),
    void (*close_ctx_fn)(void *tls_ctx), void *tls_ctx) {
  if (port < 0 || port > 65535) {
    if (close_ctx_fn && tls_ctx)
      close_ctx_fn(tls_ctx);
    enlng_throw("http_server_start: port must be between 0 and 65535.");
  }
  EnlngHttpServer *s = NULL;
  int64_t sid = enlng_need_whole("http_server_start", srv_val);
  enlng_http_lock();
  if (sid >= 1 && sid <= ENLNG_HTTP_MAX_SERVERS && enlng_http_servers[sid - 1] &&
      enlng_http_servers[sid - 1]->active) {
    s = enlng_http_servers[sid - 1];
  }
  enlng_http_unlock();
  if (!s) {
    if (close_ctx_fn && tls_ctx)
      close_ctx_fn(tls_ctx);
    enlng_throw("http_server_start: invalid HTTP server handle.");
  }
  if (s->running) {
    if (close_ctx_fn && tls_ctx)
      close_ctx_fn(tls_ctx);
    enlng_throw("http_server_start: server is already running.");
  }
  if (!enlng_call_hook) {
    if (close_ctx_fn && tls_ctx)
      close_ctx_fn(tls_ctx);
    enlng_throw("http_server_start: runtime callback hook is unavailable.");
  }

  ENLNG_NET_OK();
  enlng_sock_t lfd = enlng_sk_socket(AF_INET, SOCK_STREAM, 0);
  if (lfd == ENLNG_BAD_SOCK) {
    if (close_ctx_fn && tls_ctx)
      close_ctx_fn(tls_ctx);
    enlng_throw("http_server_start: could not open listening socket.");
  }
  enlng_sk_reuse(lfd);
  struct sockaddr_in addr;
  memset(&addr, 0, sizeof(addr));
  addr.sin_family = AF_INET;
  addr.sin_port = enlng_sk_htons(port);
  addr.sin_addr.s_addr = INADDR_ANY;
  if (enlng_sk_bind(lfd, (struct sockaddr *)&addr, sizeof(addr)) != 0 ||
      enlng_sk_listen(lfd, 128) != 0) {
    enlng_sk_close(lfd);
    if (close_ctx_fn && tls_ctx)
      close_ctx_fn(tls_ctx);
    char msg[200];
    snprintf(msg, sizeof(msg), "http_server_start: could not listen on port %d.", port);
    enlng_throw(msg);
  }

  int actual_port = port;
  if (actual_port == 0)
    actual_port = enlng_sk_bound_port(lfd);
  if (actual_port <= 0) {
    enlng_sk_close(lfd);
    if (close_ctx_fn && tls_ctx)
      close_ctx_fn(tls_ctx);
    enlng_throw("http_server_start: could not determine bound port.");
  }

  EnlngVal wentry = enlng_make_closure("_http_conn_worker", "_http_conn_worker", true, 0, NULL);

  enlng_http_lock();
  s->listen_fd = lfd;
  s->port = actual_port;
  s->stop_requested = 0;
  s->running = 1;
  s->worker_entry_fn = wentry;
  s->accept_tp_fn = accept_tp_fn;
  s->close_ctx_fn = close_ctx_fn;
  s->tls_ctx = tls_ctx;
  if (enlng_http_active_servers == 0)
    enlng_http_standalone_enter_mt();
  enlng_http_active_servers++;
  enlng_http_unlock();
  enlng_conc_enable_mt();

  bool spawn_ok = false;
#if defined(_WIN32)
  s->accept_th = CreateThread(NULL, ENLNG_THREAD_STACK, enlng_http_accept_thread, s,
                              STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
  spawn_ok = (s->accept_th != NULL);
#else
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, ENLNG_THREAD_STACK);
  s->accept_started = (pthread_create(&s->accept_th, &attr, enlng_http_accept_thread, s) == 0);
  pthread_attr_destroy(&attr);
  spawn_ok = s->accept_started != 0;
#endif
  if (!spawn_ok) {
    enlng_http_lock();
    s->running = 0;
    s->listen_fd = ENLNG_BAD_SOCK;
    s->accept_tp_fn = NULL;
    s->close_ctx_fn = NULL;
    s->tls_ctx = NULL;
    enlng_http_active_servers--;
    if (enlng_http_active_servers == 0)
      enlng_http_standalone_leave_mt();
    enlng_http_unlock();
    enlng_sk_close(lfd);
    if (close_ctx_fn && tls_ctx)
      close_ctx_fn(tls_ctx);
    enlng_throw("http_server_start: failed to spawn accept thread.");
  }

  return enlng_make_int((int64_t)actual_port);
}

static inline EnlngVal enlng_builtin_http_server_start(EnlngVal srv_val, EnlngVal port_val) {
  int64_t p = enlng_need_whole("http_server_start", port_val);
  return enlng_http_server_start_custom(srv_val, (int)p, NULL, NULL, NULL);
}

static inline EnlngVal enlng_builtin_http_server_port(EnlngVal srv_val) {
  EnlngHttpServer *s = enlng_http_get_server("http_server_port", srv_val);
  enlng_http_lock();
  int p = s->port;
  enlng_http_unlock();
  return enlng_make_int((int64_t)p);
}

static inline EnlngVal enlng_builtin_http_server_stop(EnlngVal srv_val) {
  EnlngHttpServer *s = enlng_http_get_server("http_server_stop", srv_val);
  enlng_http_lock();
  if (!s->running) {
    enlng_http_unlock();
    return enlng_make_bool(false);
  }
  s->stop_requested = 1;
  enlng_sock_t lfd = s->listen_fd;
  s->listen_fd = ENLNG_BAD_SOCK;
  enlng_http_unlock();

  if (lfd != ENLNG_BAD_SOCK) {
    enlng_sk_shutdown_rw(lfd);
    enlng_sk_close(lfd);
  }

#if defined(_WIN32)
  if (s->accept_th) {
    enlng_wait_begin();
    WaitForSingleObject(s->accept_th, INFINITE);
    enlng_wait_end();
    CloseHandle(s->accept_th);
    s->accept_th = NULL;
  }
#else
  if (s->accept_started) {
    enlng_wait_begin();
    pthread_join(s->accept_th, NULL);
    enlng_wait_end();
    s->accept_started = 0;
  }
#endif

  /* Wake any non-plain-TCP workers (e.g. TLS) blocked in recv via shutdown */
  enlng_http_lock();
  for (EnlngHttpWorkerNode *w = s->workers; w; w = w->next) {
    if (!w->done && w->client_fd != ENLNG_BAD_SOCK)
      enlng_sk_shutdown_rw(w->client_fd);
  }
  enlng_http_unlock();

  for (;;) {
    enlng_http_lock();
    EnlngHttpWorkerNode *w = s->workers;
    if (w)
      s->workers = w->next;
    enlng_http_unlock();
    if (!w)
      break;
#if defined(_WIN32)
    if (w->th) {
      enlng_wait_begin();
      WaitForSingleObject(w->th, INFINITE);
      enlng_wait_end();
      CloseHandle(w->th);
    }
#else
    if (w->started) {
      enlng_wait_begin();
      pthread_join(w->th, NULL);
      enlng_wait_end();
    }
#endif
    free(w);
  }

  void (*close_fn)(void *) = s->close_ctx_fn;
  void *tctx = s->tls_ctx;

  enlng_http_lock();
  s->running = 0;
  s->stop_requested = 0;
  s->accept_tp_fn = NULL;
  s->close_ctx_fn = NULL;
  s->tls_ctx = NULL;
  s->worker_entry_fn = enlng_make_null();
  if (enlng_http_active_servers > 0) {
    enlng_http_active_servers--;
    if (enlng_http_active_servers == 0)
      enlng_http_standalone_leave_mt();
  }
  enlng_http_unlock();

  if (close_fn && tctx)
    close_fn(tctx);

  return enlng_make_bool(true);
}

/* --- 8. Full RFC 6455 WebSockets (Server + Client) --------------------- */
#define ENLNG_WS_MAGIC_GUID "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"
#define ENLNG_WS_MAX_CONNS 256

typedef struct {
  bool active;
  bool is_client;
  bool close_sent;
  bool close_recv;
  EnlngTpBuf tb;
} EnlngWsConn;

static EnlngWsConn enlng_ws_conns[ENLNG_WS_MAX_CONNS];

static inline EnlngVal enlng_ws_compute_accept(const char *key, size_t klen) {
  size_t mlen = strlen(ENLNG_WS_MAGIC_GUID);
  uint8_t *buf = (uint8_t *)malloc(klen + mlen);
  if (!buf)
    enlng_out_of_memory(klen + mlen);
  memcpy(buf, key, klen);
  memcpy(buf + klen, ENLNG_WS_MAGIC_GUID, mlen);
  uint8_t sha[20];
  enlng_sha1_raw(buf, klen + mlen, sha);
  free(buf);
  EnlngBytes *b = enlng_bytes_create(20u);
  memcpy(b->data, sha, 20u);
  return enlng_builtin_bytes_to_base64(enlng_make_bytes(b));
}

static inline int enlng_ws_alloc_slot(bool is_client, EnlngHttpTransport *tp,
                                      const uint8_t *pre_buf, size_t pre_len) {
  enlng_http_lock();
  int slot = -1;
  for (int i = 0; i < ENLNG_WS_MAX_CONNS; i++) {
    if (!enlng_ws_conns[i].active) {
      enlng_ws_conns[i].active = true;
      enlng_ws_conns[i].is_client = is_client;
      enlng_ws_conns[i].close_sent = false;
      enlng_ws_conns[i].close_recv = false;
      memset(&enlng_ws_conns[i].tb, 0, sizeof(EnlngTpBuf));
      enlng_ws_conns[i].tb.tp = *tp;
      enlng_ws_conns[i].tb.owns_tp = true;
      enlng_ws_conns[i].tb.raw_fd = ENLNG_BAD_SOCK;
      slot = i;
      break;
    }
  }
  enlng_http_unlock();
  if (slot < 0)
    return -1;
  if (pre_len > 0 && pre_buf) {
    if (enlng_tpbuf_append(&enlng_ws_conns[slot].tb, pre_buf, pre_len) != 0) {
      enlng_http_lock();
      enlng_ws_conns[slot].active = false;
      enlng_http_unlock();
      return -1;
    }
  }
  return slot + 1;
}

static inline EnlngWsConn *enlng_ws_get(const char *fn, EnlngVal ws_val) {
  int64_t id = enlng_need_whole(fn, ws_val);
  enlng_http_lock();
  EnlngWsConn *c = NULL;
  if (id >= 1 && id <= ENLNG_WS_MAX_CONNS && enlng_ws_conns[id - 1].active)
    c = &enlng_ws_conns[id - 1];
  enlng_http_unlock();
  if (!c) {
    char msg[160];
    snprintf(msg, sizeof(msg), "%s: invalid WebSocket handle.", fn);
    enlng_throw(msg);
  }
  return c;
}

static inline int enlng_ws_send_frame(EnlngWsConn *c, uint8_t opcode,
                                      const uint8_t *payload, size_t plen) {
  if (plen > ENLNG_WS_MAX_FRAME_BYTES)
    return -2;
  uint8_t hdr[14];
  size_t hlen = 0;
  hdr[0] = (uint8_t)(0x80u | (opcode & 0x0Fu));
  uint8_t mask_bit = c->is_client ? 0x80u : 0x00u;
  if (plen < 126u) {
    hdr[1] = (uint8_t)(mask_bit | (uint8_t)plen);
    hlen = 2u;
  } else if (plen <= 0xFFFFu) {
    hdr[1] = (uint8_t)(mask_bit | 126u);
    hdr[2] = (uint8_t)((plen >> 8) & 0xFFu);
    hdr[3] = (uint8_t)(plen & 0xFFu);
    hlen = 4u;
  } else {
    hdr[1] = (uint8_t)(mask_bit | 127u);
    uint64_t u = (uint64_t)plen;
    for (int i = 0; i < 8; i++)
      hdr[2 + i] = (uint8_t)((u >> (56 - i * 8)) & 0xFFu);
    hlen = 10u;
  }

  uint8_t mkey[4] = {0, 0, 0, 0};
  if (c->is_client) {
    EnlngVal rb = enlng_builtin_random_bytes(enlng_make_int(4));
    memcpy(mkey, rb.as.bytes->data, 4u);
    memcpy(hdr + hlen, mkey, 4u);
    hlen += 4u;
  }

  uint8_t *frame = (uint8_t *)malloc(hlen + plen);
  if (!frame)
    return -1;
  memcpy(frame, hdr, hlen);
  if (plen > 0 && payload) {
    if (c->is_client) {
      for (size_t i = 0; i < plen; i++)
        frame[hlen + i] = (uint8_t)(payload[i] ^ mkey[i & 3u]);
    } else {
      memcpy(frame + hlen, payload, plen);
    }
  }
  int rc = enlng_tp_send_all(&c->tb.tp, frame, hlen + plen);
  free(frame);
  return rc;
}

static inline char *enlng_ws_find_header_ci(EnlngVal hdrs_val, const char *target_name) {
  if (hdrs_val.type == ENLNG_VAL_MAP && hdrs_val.as.m) {
    EnlngMap *hm = hdrs_val.as.m;
    for (int i = 0; i < hm->capacity; i++) {
      EnlngMapEntry *e = &hm->entries[i];
      if (e->state != ENLNG_MAP_OCCUPIED)
        continue;
      const char *k = enlng_entry_key(e);
      if (k && enlng_ci_eq(k, target_name)) {
        EnlngVal tv = enlng_builtin_to_text(e->val);
        return enlng_strdup_c(tv.as.s ? tv.as.s : "");
      }
    }
    return NULL;
  }
  if (hdrs_val.type == ENLNG_VAL_STRING && hdrs_val.as.s) {
    const char *raw = hdrs_val.as.s;
    size_t len = enlng_str_val_len(hdrs_val);
    size_t pos = 0;
    while (pos < len) {
      size_t le = pos;
      while (le < len && raw[le] != '\n')
        le++;
      size_t ce = (le > pos && raw[le - 1u] == '\r') ? le - 1u : le;
      const char *colon = (const char *)memchr(raw + pos, ':', ce - pos);
      if (colon && colon > raw + pos) {
        size_t ks = pos, ke = (size_t)(colon - raw);
        while (ke > ks && (raw[ke - 1u] == ' ' || raw[ke - 1u] == '\t')) ke--;
        while (ks < ke && (raw[ks] == ' ' || raw[ks] == '\t')) ks++;
        char *kn = enlng_strndup_c(raw + ks, ke - ks);
        bool match = enlng_ci_eq(kn, target_name);
        free(kn);
        if (match) {
          size_t vs = (size_t)(colon - raw) + 1u, ve = ce;
          while (vs < ve && (raw[vs] == ' ' || raw[vs] == '\t')) vs++;
          while (ve > vs && (raw[ve - 1u] == ' ' || raw[ve - 1u] == '\t')) ve--;
          return enlng_strndup_c(raw + vs, ve - vs);
        }
      }
      pos = (le < len) ? le + 1u : len;
    }
  }
  return NULL;
}

static inline EnlngVal enlng_builtin_ws_upgrade(EnlngVal conn_val, EnlngVal req_hdrs_val) {
  ENLNG_NET_OK();
  if (conn_val.type == ENLNG_VAL_MAP && conn_val.as.m) {
    if (enlng_map_has(conn_val, "conn"))
      conn_val = enlng_map_get(conn_val, "conn");
  }
  if (conn_val.type != ENLNG_VAL_INT)
    enlng_throw("ws_upgrade: conn must be a connection handle.");

  char *ws_key = enlng_ws_find_header_ci(req_hdrs_val, "sec-websocket-key");
  if (!ws_key || !*ws_key) {
    free(ws_key);
    enlng_throw("ws_upgrade: missing Sec-WebSocket-Key header.");
  }
  size_t klen = strlen(ws_key);
  while (klen > 0 && (ws_key[klen - 1u] == ' ' || ws_key[klen - 1u] == '\t'))
    ws_key[--klen] = '\0';
  if (klen == 0) {
    free(ws_key);
    enlng_throw("ws_upgrade: empty Sec-WebSocket-Key header.");
  }
  EnlngVal accept_val = enlng_ws_compute_accept(ws_key, klen);
  free(ws_key);

  EnlngHttpTransport tp;
  memset(&tp, 0, sizeof(tp));
  uint8_t *pre_buf = NULL;
  size_t pre_len = 0;

  uint64_t ch = (uint64_t)conn_val.as.i;
  int found_active_idx = -1;
  enlng_http_lock();
  if ((ch & 0xFFFFFFFF00000000ULL) == ENLNG_HTTP_CONN_TAG) {
    int idx = (int)(ch & 0xFFFu);
    if (idx >= 0 && idx < ENLNG_HTTP_MAX_ACTIVE_CONNS &&
        enlng_http_active_conns[idx].in_use &&
        enlng_http_active_conns[idx].handle == ch) {
      if (enlng_http_active_conns[idx].upgraded) {
        enlng_http_unlock();
        enlng_throw("ws_upgrade: connection is already upgraded.");
      }
      found_active_idx = idx;
      enlng_http_active_conns[idx].upgraded = true;
      tp = enlng_http_active_conns[idx].tb->tp;
      pre_buf = enlng_http_active_conns[idx].tb->buf;
      pre_len = enlng_http_active_conns[idx].tb->len;
      enlng_http_active_conns[idx].tb->buf = NULL;
      enlng_http_active_conns[idx].tb->len = 0;
      enlng_http_active_conns[idx].tb->cap = 0;
    }
  }
  enlng_http_unlock();

  if (found_active_idx < 0) {
    enlng_sock_t raw = (enlng_sock_t)conn_val.as.i;
    if (raw == ENLNG_BAD_SOCK)
      enlng_throw("ws_upgrade: invalid connection socket.");
    if (enlng_make_tcp_transport(raw, &tp) != 0)
      enlng_out_of_memory(sizeof(EnlngTcpTpCtx));
  }

  char resp[512];
  int rn = snprintf(resp, sizeof(resp),
                    "HTTP/1.1 101 Switching Protocols\r\n"
                    "Upgrade: websocket\r\n"
                    "Connection: Upgrade\r\n"
                    "Sec-WebSocket-Accept: %s\r\n\r\n",
                    accept_val.as.s);
  if (enlng_tp_send_all(&tp, (const uint8_t *)resp, (size_t)rn) != 0) {
    free(pre_buf);
    if (tp.close_fn) {
      enlng_wait_begin();
      tp.close_fn(tp.ctx);
      enlng_wait_end();
    }
    enlng_throw("ws_upgrade: failed to send 101 Switching Protocols response.");
  }

  int ws_id = enlng_ws_alloc_slot(false, &tp, pre_buf, pre_len);
  free(pre_buf);
  if (ws_id < 0) {
    if (tp.close_fn) {
      enlng_wait_begin();
      tp.close_fn(tp.ctx);
      enlng_wait_end();
    }
    enlng_throw("ws_upgrade: too many open WebSocket connections.");
  }
  return enlng_make_int((int64_t)ws_id);
}

static inline int enlng_ws_parse_url(const char *url, char *host, size_t host_sz,
                                     bool *is_ipv6, int *port, char *path, size_t path_sz) {
  if (strncmp(url, "ws://", 5) != 0)
    return -1;
  EnlngBuf http_u = {NULL, 0, 0};
  enlng_buf_add(&http_u, "http://");
  enlng_buf_add(&http_u, url + 5);
  bool dummy_https = false;
  int rc = enlng_http_parse_url(http_u.s, &dummy_https, host, host_sz, is_ipv6, port,
                                path, path_sz);
  free(http_u.s);
  return rc;
}

static inline EnlngVal enlng_builtin_ws_connect(EnlngVal url_val, EnlngVal headers_val) {
  const char *url = enlng_need_text("ws_connect", url_val);
  if (headers_val.type != ENLNG_VAL_NULL &&
      (headers_val.type != ENLNG_VAL_MAP || !headers_val.as.m)) {
    enlng_throw("ws_connect: headers must be a map or null.");
  }
  char host[512], path[4096];
  bool is_ipv6 = false;
  int port = 80;
  if (enlng_ws_parse_url(url, host, sizeof(host), &is_ipv6, &port, path, sizeof(path)) != 0)
    enlng_throw("ws_connect: invalid ws:// URL.");

  ENLNG_NET_OK();
  int dns_failed = 0;
  enlng_sock_t s = enlng_connect_tcp_host_port(host, port, &dns_failed);
  if (s == ENLNG_BAD_SOCK) {
    char msg[300];
    snprintf(msg, sizeof(msg), "ws_connect: could not connect to '%s' port %d.", host, port);
    enlng_throw(msg);
  }
  enlng_sock_set_timeout_ms(s, ENLNG_HTTP_RECV_TIMEOUT_MS);

  EnlngVal nonce = enlng_builtin_random_bytes(enlng_make_int(16));
  EnlngVal key_val = enlng_builtin_bytes_to_base64(nonce);
  EnlngVal expected_accept = enlng_ws_compute_accept(key_val.as.s, strlen(key_val.as.s));

  EnlngBuf req = {NULL, 0, 0};
  enlng_buf_add(&req, "GET ");
  enlng_buf_add(&req, path);
  enlng_buf_add(&req, " HTTP/1.1\r\n");
  char hline[600];
  if (is_ipv6 && port != 80)
    snprintf(hline, sizeof(hline), "Host: [%s]:%d\r\n", host, port);
  else if (is_ipv6)
    snprintf(hline, sizeof(hline), "Host: [%s]\r\n", host);
  else if (port != 80)
    snprintf(hline, sizeof(hline), "Host: %s:%d\r\n", host, port);
  else
    snprintf(hline, sizeof(hline), "Host: %s\r\n", host);
  enlng_buf_add(&req, hline);
  enlng_buf_add(&req, "Upgrade: websocket\r\nConnection: Upgrade\r\n");
  enlng_buf_add(&req, "Sec-WebSocket-Key: ");
  enlng_buf_add(&req, key_val.as.s);
  enlng_buf_add(&req, "\r\nSec-WebSocket-Version: 13\r\n");

  if (headers_val.type == ENLNG_VAL_MAP && headers_val.as.m) {
    EnlngMap *hm = headers_val.as.m;
    for (int i = 0; i < hm->capacity; i++) {
      EnlngMapEntry *e = &hm->entries[i];
      if (e->state != ENLNG_MAP_OCCUPIED)
        continue;
      const char *hk = enlng_entry_key(e);
      if (!hk || !*hk || strpbrk(hk, "\r\n:") != NULL) {
        free(req.s);
        enlng_sk_close(s);
        enlng_throw("ws_connect: invalid header name.");
      }
      if (enlng_ci_eq(hk, "host") || enlng_ci_eq(hk, "upgrade") ||
          enlng_ci_eq(hk, "connection") || enlng_ci_eq(hk, "sec-websocket-key") ||
          enlng_ci_eq(hk, "sec-websocket-version")) {
        continue;
      }
      EnlngVal hv = enlng_builtin_to_text(e->val);
      const char *hvs = hv.as.s ? hv.as.s : "";
      if (strpbrk(hvs, "\r\n") != NULL) {
        free(req.s);
        enlng_sk_close(s);
        enlng_throw("ws_connect: invalid newline in header value.");
      }
      enlng_buf_add(&req, hk);
      enlng_buf_add(&req, ": ");
      enlng_buf_add(&req, hvs);
      enlng_buf_add(&req, "\r\n");
    }
  }
  enlng_buf_add(&req, "\r\n");

  EnlngHttpTransport tp;
  if (enlng_make_tcp_transport(s, &tp) != 0) {
    free(req.s);
    enlng_sk_close(s);
    enlng_out_of_memory(sizeof(EnlngTcpTpCtx));
  }

  int send_rc = enlng_tp_send_all(&tp, (const uint8_t *)req.s, req.n);
  free(req.s);
  if (send_rc != 0) {
    enlng_wait_begin();
    tp.close_fn(tp.ctx);
    enlng_wait_end();
    enlng_throw("ws_connect: failed to send upgrade handshake.");
  }

  EnlngTpBuf tb;
  memset(&tb, 0, sizeof(tb));
  tb.tp = tp;

  int hdr_pos = -1;
  size_t sep_len = 0;
  for (;;) {
    if (tb.len > 0) {
      size_t scan = tb.len > ENLNG_HTTP_MAX_HDR_BYTES ? ENLNG_HTTP_MAX_HDR_BYTES : tb.len;
      hdr_pos = enlng_http_find_hdr_end((const char *)tb.buf, scan, &sep_len);
      if (hdr_pos >= 0 || tb.len >= ENLNG_HTTP_MAX_HDR_BYTES)
        break;
    }
    if (enlng_tpbuf_recv_more(&tb) <= 0)
      break;
  }

  if (hdr_pos < 0) {
    free(tb.buf);
    enlng_wait_begin();
    tp.close_fn(tp.ctx);
    enlng_wait_end();
    enlng_throw("ws_connect: invalid or truncated HTTP upgrade response.");
  }

  EnlngHttpRespHead hd;
  if (enlng_http_parse_head((const char *)tb.buf, (size_t)hdr_pos, &hd) != 0) {
    free(tb.buf);
    enlng_wait_begin();
    tp.close_fn(tp.ctx);
    enlng_wait_end();
    enlng_throw("ws_connect: malformed HTTP upgrade response.");
  }

  bool ok_status = (hd.status == 101);
  bool ok_upg = false, ok_conn = false, ok_acc = false;
  for (int i = 0; i < hd.nhdrs; i++) {
    if (strcmp(hd.hdrs[i].k, "upgrade") == 0 && enlng_ci_contains(hd.hdrs[i].v, "websocket"))
      ok_upg = true;
    else if (strcmp(hd.hdrs[i].k, "connection") == 0 && enlng_ci_contains(hd.hdrs[i].v, "upgrade"))
      ok_conn = true;
    else if (strcmp(hd.hdrs[i].k, "sec-websocket-accept") == 0 &&
             strcmp(hd.hdrs[i].v, expected_accept.as.s) == 0)
      ok_acc = true;
  }
  enlng_http_free_head(&hd);

  if (!ok_status || !ok_upg || !ok_conn || !ok_acc) {
    free(tb.buf);
    enlng_wait_begin();
    tp.close_fn(tp.ctx);
    enlng_wait_end();
    enlng_throw("ws_connect: server failed RFC 6455 101 Switching Protocols / Sec-WebSocket-Accept verification.");
  }

  enlng_tpbuf_consume(&tb, (size_t)hdr_pos + sep_len);
  int ws_id = enlng_ws_alloc_slot(true, &tp, tb.buf, tb.len);
  free(tb.buf);
  if (ws_id < 0) {
    enlng_wait_begin();
    tp.close_fn(tp.ctx);
    enlng_wait_end();
    enlng_throw("ws_connect: too many open WebSocket connections.");
  }
  return enlng_make_int((int64_t)ws_id);
}

static inline EnlngVal enlng_builtin_ws_send_text(EnlngVal ws_val, EnlngVal text_val) {
  EnlngWsConn *c = enlng_ws_get("ws_send_text", ws_val);
  const char *s = enlng_need_text("ws_send_text", text_val);
  size_t len = enlng_str_val_len(text_val);
  if (enlng_ws_send_frame(c, 0x1u, (const uint8_t *)s, len) != 0)
    enlng_throw("ws_send_text: failed to send WebSocket text frame.");
  return enlng_make_bool(true);
}

static inline EnlngVal enlng_builtin_ws_send_bytes(EnlngVal ws_val, EnlngVal bytes_val) {
  EnlngWsConn *c = enlng_ws_get("ws_send_bytes", ws_val);
  const uint8_t *p = NULL;
  size_t len = 0;
  enlng_as_byte_slice("ws_send_bytes", bytes_val, &p, &len);
  if (enlng_ws_send_frame(c, 0x2u, p, len) != 0)
    enlng_throw("ws_send_bytes: failed to send WebSocket binary frame.");
  return enlng_make_bool(true);
}

static inline EnlngVal enlng_builtin_ws_ping(EnlngVal ws_val, EnlngVal payload_val) {
  EnlngWsConn *c = enlng_ws_get("ws_ping", ws_val);
  const uint8_t *p = NULL;
  size_t len = 0;
  if (payload_val.type != ENLNG_VAL_NULL)
    enlng_as_byte_slice("ws_ping", payload_val, &p, &len);
  if (len > 125u)
    enlng_throw("ws_ping: control frame payload must be at most 125 bytes.");
  if (enlng_ws_send_frame(c, 0x9u, p, len) != 0)
    enlng_throw("ws_ping: failed to send WebSocket Ping frame.");
  return enlng_make_bool(true);
}

static inline EnlngVal enlng_builtin_ws_close(EnlngVal ws_val, EnlngVal code_val,
                                              EnlngVal reason_val) {
  EnlngWsConn *c = enlng_ws_get("ws_close", ws_val);
  int64_t code = 1000;
  if (code_val.type != ENLNG_VAL_NULL)
    code = enlng_need_whole("ws_close", code_val);
  if (code < 0 || code > 65535)
    enlng_throw("ws_close: invalid close status code.");
  const char *reason = "";
  size_t rlen = 0;
  if (reason_val.type != ENLNG_VAL_NULL) {
    reason = enlng_need_text("ws_close", reason_val);
    rlen = enlng_str_val_len(reason_val);
  }
  if (rlen > 123u)
    rlen = 123u;

  if (!c->close_sent) {
    uint8_t payload[125];
    payload[0] = (uint8_t)((code >> 8) & 0xFFu);
    payload[1] = (uint8_t)(code & 0xFFu);
    if (rlen > 0)
      memcpy(payload + 2u, reason, rlen);
    (void)enlng_ws_send_frame(c, 0x8u, payload, 2u + rlen);
    c->close_sent = true;
  }

  if (c->tb.owns_tp && c->tb.tp.close_fn) {
    enlng_wait_begin();
    c->tb.tp.close_fn(c->tb.tp.ctx);
    enlng_wait_end();
  }
  free(c->tb.buf);
  enlng_http_lock();
  memset(c, 0, sizeof(*c));
  enlng_http_unlock();
  return enlng_make_bool(true);
}

static inline EnlngVal enlng_builtin_ws_recv(EnlngVal ws_val) {
  EnlngWsConn *c = enlng_ws_get("ws_recv", ws_val);

  uint8_t *msg_buf = NULL;
  size_t msg_len = 0, msg_cap = 0;
  uint8_t msg_opcode = 0;
  bool in_frag = false;

  for (;;) {
    uint8_t hdr[2];
    if (enlng_tpbuf_read_exact(&c->tb, hdr, 2u) != 0) {
      free(msg_buf);
      EnlngVal res = enlng_make_map(enlng_map_create());
      enlng_map_set(res, "type", enlng_make_string("close"));
      enlng_map_set(res, "data", enlng_make_string(""));
      enlng_map_set(res, "code", enlng_make_int(c->close_recv ? 1000 : 1006));
      return res;
    }

    bool fin = (hdr[0] & 0x80u) != 0;
    uint8_t rsv = (uint8_t)(hdr[0] & 0x70u);
    uint8_t opcode = (uint8_t)(hdr[0] & 0x0Fu);
    bool masked = (hdr[1] & 0x80u) != 0;
    uint64_t plen = (uint64_t)(hdr[1] & 0x7Fu);

    if (rsv != 0) {
      free(msg_buf);
      enlng_throw("ws_recv: non-zero RSV bits received.");
    }
    if (!c->is_client && !masked) {
      free(msg_buf);
      enlng_throw("ws_recv: client frame must be masked (RFC 6455).");
    }
    if (c->is_client && masked) {
      free(msg_buf);
      enlng_throw("ws_recv: server frame must not be masked (RFC 6455).");
    }

    if (plen == 126u) {
      uint8_t ext[2];
      if (enlng_tpbuf_read_exact(&c->tb, ext, 2u) != 0) {
        free(msg_buf);
        enlng_throw("ws_recv: truncated 16-bit frame length.");
      }
      plen = ((uint64_t)ext[0] << 8) | (uint64_t)ext[1];
    } else if (plen == 127u) {
      uint8_t ext[8];
      if (enlng_tpbuf_read_exact(&c->tb, ext, 8u) != 0) {
        free(msg_buf);
        enlng_throw("ws_recv: truncated 64-bit frame length.");
      }
      if (ext[0] & 0x80u) {
        free(msg_buf);
        enlng_throw("ws_recv: invalid 64-bit frame length MSB.");
      }
      plen = 0;
      for (int i = 0; i < 8; i++)
        plen = (plen << 8) | (uint64_t)ext[i];
    }

    bool is_ctrl = (opcode >= 0x8u);
    if (is_ctrl && (!fin || plen > 125u)) {
      free(msg_buf);
      enlng_throw("ws_recv: invalid control frame (fragmented or > 125 bytes).");
    }
    if (plen > (uint64_t)ENLNG_WS_MAX_FRAME_BYTES) {
      free(msg_buf);
      enlng_throw("ws_recv: frame exceeds 16 MiB limit.");
    }

    uint8_t mkey[4] = {0, 0, 0, 0};
    if (masked && enlng_tpbuf_read_exact(&c->tb, mkey, 4u) != 0) {
      free(msg_buf);
      enlng_throw("ws_recv: truncated mask key.");
    }

    size_t flen = (size_t)plen;
    uint8_t *fbuf = flen ? (uint8_t *)malloc(flen) : NULL;
    if (flen && !fbuf) {
      free(msg_buf);
      enlng_out_of_memory(flen);
    }
    if (flen && enlng_tpbuf_read_exact(&c->tb, fbuf, flen) != 0) {
      free(fbuf);
      free(msg_buf);
      enlng_throw("ws_recv: truncated frame payload.");
    }
    if (masked) {
      for (size_t i = 0; i < flen; i++)
        fbuf[i] ^= mkey[i & 3u];
    }

    if (opcode == 0x9u) {
      /* Ping: auto-reply Pong with identical payload and continue reading */
      (void)enlng_ws_send_frame(c, 0xAu, fbuf, flen);
      free(fbuf);
      continue;
    }
    if (opcode == 0xAu) {
      /* Pong */
      free(msg_buf);
      EnlngBytes *pb = enlng_bytes_create(flen);
      if (flen > 0)
        memcpy(pb->data, fbuf, flen);
      free(fbuf);
      EnlngVal res = enlng_make_map(enlng_map_create());
      enlng_map_set(res, "type", enlng_make_string("pong"));
      enlng_map_set(res, "data", enlng_make_bytes(pb));
      enlng_map_set(res, "code", enlng_make_int(0));
      return res;
    }
    if (opcode == 0x8u) {
      /* Close */
      free(msg_buf);
      int64_t code = 1005;
      EnlngVal rtxt = enlng_make_string("");
      if (flen >= 2u) {
        code = ((int64_t)fbuf[0] << 8) | (int64_t)fbuf[1];
        if (flen > 2u)
          rtxt = enlng_make_string_len((const char *)(fbuf + 2u), flen - 2u);
      }
      c->close_recv = true;
      if (!c->close_sent) {
        uint8_t ack[2];
        ack[0] = (uint8_t)((code >> 8) & 0xFFu);
        ack[1] = (uint8_t)(code & 0xFFu);
        (void)enlng_ws_send_frame(c, 0x8u, flen >= 2u ? ack : NULL, flen >= 2u ? 2u : 0u);
        c->close_sent = true;
      }
      free(fbuf);
      EnlngVal res = enlng_make_map(enlng_map_create());
      enlng_map_set(res, "type", enlng_make_string("close"));
      enlng_map_set(res, "data", rtxt);
      enlng_map_set(res, "code", enlng_make_int(code));
      return res;
    }

    if (opcode == 0x1u || opcode == 0x2u) {
      if (in_frag) {
        free(fbuf);
        free(msg_buf);
        enlng_throw("ws_recv: unexpected new data frame during fragmented message.");
      }
      msg_opcode = opcode;
      in_frag = !fin;
    } else if (opcode == 0x0u) {
      if (!in_frag) {
        free(fbuf);
        free(msg_buf);
        enlng_throw("ws_recv: unexpected continuation frame.");
      }
      in_frag = !fin;
    } else {
      free(fbuf);
      free(msg_buf);
      enlng_throw("ws_recv: unsupported WebSocket opcode.");
    }

    if (flen > ENLNG_WS_MAX_FRAME_BYTES - msg_len) {
      free(fbuf);
      free(msg_buf);
      enlng_throw("ws_recv: assembled message exceeds 16 MiB limit.");
    }
    if (flen > 0) {
      if (msg_len + flen > msg_cap) {
        size_t ncap = msg_cap ? msg_cap * 2u : 4096u;
        while (ncap < msg_len + flen)
          ncap *= 2u;
        uint8_t *nb = (uint8_t *)realloc(msg_buf, ncap);
        if (!nb) {
          free(fbuf);
          free(msg_buf);
          enlng_out_of_memory(ncap);
        }
        msg_buf = nb;
        msg_cap = ncap;
      }
      memcpy(msg_buf + msg_len, fbuf, flen);
      msg_len += flen;
    }
    free(fbuf);

    if (fin) {
      EnlngVal res = enlng_make_map(enlng_map_create());
      if (msg_opcode == 0x1u) {
        enlng_map_set(res, "type", enlng_make_string("text"));
        enlng_map_set(res, "data",
                      enlng_make_string_len(msg_buf ? (const char *)msg_buf : "", msg_len));
      } else {
        EnlngBytes *bb = enlng_bytes_create(msg_len);
        if (msg_len > 0 && msg_buf)
          memcpy(bb->data, msg_buf, msg_len);
        enlng_map_set(res, "type", enlng_make_string("bytes"));
        enlng_map_set(res, "data", enlng_make_bytes(bb));
      }
      enlng_map_set(res, "code", enlng_make_int(0));
      free(msg_buf);
      return res;
    }
  }
}

#else /* __EMSCRIPTEN__ */

static inline void enlng_gc_mark_http_roots(void) {}
static inline EnlngVal enlng_http_server_start_custom(
    EnlngVal srv_val, int port,
    int (*accept_tp_fn)(void *, intptr_t, EnlngHttpTransport *, char *, size_t),
    void (*close_ctx_fn)(void *), void *tls_ctx) {
  (void)srv_val; (void)port; (void)accept_tp_fn; (void)close_ctx_fn; (void)tls_ctx;
  enlng_net_unavailable();
  return enlng_make_null();
}
static inline EnlngVal enlng_builtin_http_server_new(void) { enlng_net_unavailable(); return enlng_make_null(); }
static inline EnlngVal enlng_builtin_http_route(EnlngVal a, EnlngVal b, EnlngVal c, EnlngVal d) {
  (void)a; (void)b; (void)c; (void)d; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_http_use(EnlngVal a, EnlngVal b) {
  (void)a; (void)b; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_http_serve_static(EnlngVal a, EnlngVal b, EnlngVal c) {
  (void)a; (void)b; (void)c; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_http_server_start(EnlngVal a, EnlngVal b) {
  (void)a; (void)b; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_http_server_stop(EnlngVal a) {
  (void)a; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_http_server_port(EnlngVal a) {
  (void)a; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin__http_next(EnlngVal a) {
  (void)a; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin__http_conn_worker(void) {
  enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ws_upgrade(EnlngVal a, EnlngVal b) {
  (void)a; (void)b; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ws_connect(EnlngVal a, EnlngVal b) {
  (void)a; (void)b; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ws_send_text(EnlngVal a, EnlngVal b) {
  (void)a; (void)b; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ws_send_bytes(EnlngVal a, EnlngVal b) {
  (void)a; (void)b; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ws_ping(EnlngVal a, EnlngVal b) {
  (void)a; (void)b; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ws_close(EnlngVal a, EnlngVal b, EnlngVal c) {
  (void)a; (void)b; (void)c; enlng_net_unavailable(); return enlng_make_null();
}
static inline EnlngVal enlng_builtin_ws_recv(EnlngVal a) {
  (void)a; enlng_net_unavailable(); return enlng_make_null();
}
#endif /* __EMSCRIPTEN__ */

#endif /* ENLNG_WAVE2_HTTP_WS_INC */

#ifndef ENLNG_HTTP_CUSTOM_START_DECLARED
#define ENLNG_HTTP_CUSTOM_START_DECLARED 1
#endif

#ifndef ENLNG_WAVE2_TLS_INC
#define ENLNG_WAVE2_TLS_INC

/* =====================================================================
 *   ENLANG WAVE 2 MILESTONE 4: REAL TLS 1.3 / 1.2 + HTTPS
 *   Pure ANSI C99 runtime module:
 *     - Dynamic OpenSSL 3 / 1.1.1 loader (Win64/Win32/Linux/macOS)
 *     - Native Windows Schannel (secur32.dll) client fallback (_WIN32)
 *     - Clean __EMSCRIPTEN__ stubs
 *     - Thread-safe handle table + enlng_wait_begin/end STW GC parking
 *     - EnlngHttpTransport integration for http_server_start_tls
 * ===================================================================== */

#ifndef ENLNG_HTTP_TRANSPORT_DEFINED
#define ENLNG_HTTP_TRANSPORT_DEFINED
typedef struct EnlngHttpTransport {
  void *ctx;
  int (*recv_fn)(void *ctx, uint8_t *buf, size_t len);
  int (*send_fn)(void *ctx, const uint8_t *buf, size_t len);
  void (*close_fn)(void *ctx);
} EnlngHttpTransport;
#endif

#if !defined(ENLNG_HTTP_CUSTOM_START_DECLARED)
static inline EnlngVal enlng_http_server_start_custom(
    EnlngVal srv_val, int port,
    int (*accept_tp_fn)(void *tls_ctx, intptr_t client_fd,
                        EnlngHttpTransport *out_tp, char *remote_buf,
                        size_t rsz),
    void (*close_ctx_fn)(void *tls_ctx), void *tls_ctx);
#endif

#define ENLNG_TLS_MAX_RECV_CAP (16u * 1024u * 1024u)

typedef enum {
  ENLNG_TLS_BACKEND_NONE = 0,
  ENLNG_TLS_BACKEND_OPENSSL = 1,
  ENLNG_TLS_BACKEND_SCHANNEL = 2
} EnlngTlsBackend;

typedef enum {
  ENLNG_TLS_KIND_CONN = 1,
  ENLNG_TLS_KIND_SERVER = 2
} EnlngTlsKind;

#if !defined(__EMSCRIPTEN__)

/* ---------------------------------------------------------------------
 * 1. Dynamic OpenSSL ABI (1.1.1 & 3.x) + Platform Loaders
 * --------------------------------------------------------------------- */
#define ENLNG_OSSL_FILETYPE_PEM             1
#define ENLNG_OSSL_VERIFY_NONE              0
#define ENLNG_OSSL_VERIFY_PEER              1
#define ENLNG_OSSL_TLS1_2_VERSION           0x0303L
#define ENLNG_OSSL_CTRL_MODE                33
#define ENLNG_OSSL_MODE_AUTO_RETRY          0x00000004L
#define ENLNG_OSSL_CTRL_SET_TLSEXT_HOSTNAME 55
#define ENLNG_OSSL_TLSEXT_NAMETYPE_HOSTNAME 0L
#define ENLNG_OSSL_CTRL_SET_MIN_PROTO       123

#define ENLNG_OSSL_ERR_NONE        0
#define ENLNG_OSSL_ERR_SSL         1
#define ENLNG_OSSL_ERR_WANT_READ   2
#define ENLNG_OSSL_ERR_WANT_WRITE  3
#define ENLNG_OSSL_ERR_SYSCALL     5
#define ENLNG_OSSL_ERR_ZERO_RETURN 6

static struct {
  int loaded;
  void *crypto_mod;
  void *ssl_mod;
  int (*OPENSSL_init_ssl)(uint64_t opts, const void *settings);
  const void *(*TLS_client_method)(void);
  const void *(*TLS_server_method)(void);
  void *(*SSL_CTX_new)(const void *meth);
  void (*SSL_CTX_free)(void *ctx);
  int (*SSL_CTX_set_default_verify_paths)(void *ctx);
  int (*SSL_CTX_load_verify_locations)(void *ctx, const char *ca_file,
                                       const char *ca_path);
  int (*SSL_CTX_use_certificate_file)(void *ctx, const char *file, int type);
  int (*SSL_CTX_use_certificate_chain_file)(void *ctx, const char *file);
  int (*SSL_CTX_use_PrivateKey_file)(void *ctx, const char *file, int type);
  int (*SSL_CTX_check_private_key)(const void *ctx);
  void (*SSL_CTX_set_verify)(void *ctx, int mode, void *cb);
  long (*SSL_CTX_ctrl)(void *ctx, int cmd, long larg, void *parg);
  void *(*SSL_new)(void *ctx);
  void (*SSL_free)(void *ssl);
  int (*SSL_set_fd)(void *ssl, int fd);
  long (*SSL_ctrl)(void *ssl, int cmd, long larg, void *parg);
  void (*SSL_set_verify)(void *ssl, int mode, void *cb);
  int (*SSL_set1_host)(void *ssl, const char *hostname);
  void *(*SSL_get0_param)(void *ssl);
  int (*X509_VERIFY_PARAM_set1_ip_asc)(void *param, const char *ipasc);
  int (*SSL_connect)(void *ssl);
  int (*SSL_accept)(void *ssl);
  int (*SSL_read)(void *ssl, void *buf, int num);
  int (*SSL_write)(void *ssl, const void *buf, int num);
  int (*SSL_shutdown)(void *ssl);
  int (*SSL_get_error)(const void *ssl, int ret);
  const char *(*SSL_get_version)(const void *ssl);
  const void *(*SSL_get_current_cipher)(const void *ssl);
  const char *(*SSL_CIPHER_get_name)(const void *cipher);
  long (*SSL_get_verify_result)(const void *ssl);
  void *(*SSL_get1_peer_certificate)(const void *ssl);
  void *(*SSL_get_peer_certificate)(const void *ssl);
  void (*X509_free)(void *x);
  unsigned long (*ERR_get_error)(void);
  void (*ERR_error_string_n)(unsigned long e, char *buf, size_t len);
} enlng_ossl;

#if defined(_WIN32)
static struct {
  int ready;
  int(WINAPI *getsockname_)(SOCKET, struct sockaddr *, int *);
  int(WINAPI *shutdown_)(SOCKET, int);
} enlng_tls_ws_ext;

static inline void enlng_tls_load_ws_ext(void) {
  if (enlng_tls_ws_ext.ready)
    return;
  HMODULE h = GetModuleHandleA("ws2_32.dll");
  if (!h)
    h = LoadLibraryA("ws2_32.dll");
  if (h) {
    FARPROC fp1 = GetProcAddress(h, "getsockname");
    FARPROC fp2 = GetProcAddress(h, "shutdown");
    if (fp1)
      memcpy(&enlng_tls_ws_ext.getsockname_, &fp1,
             sizeof(enlng_tls_ws_ext.getsockname_));
    if (fp2)
      memcpy(&enlng_tls_ws_ext.shutdown_, &fp2,
             sizeof(enlng_tls_ws_ext.shutdown_));
  }
  enlng_tls_ws_ext.ready = 1;
}

static inline HMODULE enlng_tls_win_load_dll(const char *path) {
  if (!path)
    return NULL;
  if (strchr(path, '\\') != NULL || strchr(path, '/') != NULL)
    return LoadLibraryExA(path, NULL, LOAD_WITH_ALTERED_SEARCH_PATH);
  return LoadLibraryA(path);
}

#define ENLNG_OSSL_SYM_WIN(mod, fn)                                           \
  do {                                                                        \
    FARPROC fp_ = GetProcAddress((HMODULE)(mod), #fn);                        \
    if (fp_)                                                                  \
      memcpy(&enlng_ossl.fn, &fp_, sizeof(enlng_ossl.fn));                    \
  } while (0)

#elif !defined(ENLNG_NO_DLOPEN)

#define ENLNG_OSSL_SYM_POSIX(mod, fn)                                         \
  do {                                                                        \
    void *sp_ = dlsym((mod), #fn);                                            \
    if (sp_)                                                                  \
      memcpy(&enlng_ossl.fn, &sp_, sizeof(enlng_ossl.fn));                    \
  } while (0)

#endif

static inline int enlng_tls_try_load_openssl(void) {
  if (enlng_ossl.loaded)
    return 1;
#if defined(_WIN32)
  typedef struct {
    const char *crypto;
    const char *ssl;
  } OsslPair;
  static const OsslPair pairs[] = {
#if defined(_WIN64)
    {"libcrypto-3-x64.dll", "libssl-3-x64.dll"},
    {"C:\\Program Files\\Git\\mingw64\\bin\\libcrypto-3-x64.dll",
     "C:\\Program Files\\Git\\mingw64\\bin\\libssl-3-x64.dll"},
    {"C:\\Program Files\\OpenSSL-Win64\\bin\\libcrypto-3-x64.dll",
     "C:\\Program Files\\OpenSSL-Win64\\bin\\libssl-3-x64.dll"},
    {"libcrypto-1_1-x64.dll", "libssl-1_1-x64.dll"},
    {"C:\\Program Files\\OpenSSL-Win64\\bin\\libcrypto-1_1-x64.dll",
     "C:\\Program Files\\OpenSSL-Win64\\bin\\libssl-1_1-x64.dll"}
#else
    {"libcrypto-3.dll", "libssl-3.dll"},
    {"libcrypto-1_1.dll", "libssl-1_1.dll"},
    {"C:\\Program Files (x86)\\OpenSSL-Win32\\bin\\libcrypto-3.dll",
     "C:\\Program Files (x86)\\OpenSSL-Win32\\bin\\libssl-3.dll"},
    {"C:\\Program Files (x86)\\OpenSSL-Win32\\bin\\libcrypto-1_1.dll",
     "C:\\Program Files (x86)\\OpenSSL-Win32\\bin\\libssl-1_1.dll"},
    {"C:\\Program Files\\OpenSSL-Win32\\bin\\libcrypto-3.dll",
     "C:\\Program Files\\OpenSSL-Win32\\bin\\libssl-3.dll"},
    {"C:\\Program Files\\OpenSSL-Win32\\bin\\libcrypto-1_1.dll",
     "C:\\Program Files\\OpenSSL-Win32\\bin\\libssl-1_1.dll"}
#endif
  };
  HMODULE cmod = NULL, smod = NULL;
  for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
    cmod = enlng_tls_win_load_dll(pairs[i].crypto);
    if (!cmod)
      continue;
    smod = enlng_tls_win_load_dll(pairs[i].ssl);
    if (smod)
      break;
    FreeLibrary(cmod);
    cmod = NULL;
  }
  if (!cmod || !smod) {
    if (smod) FreeLibrary(smod);
    if (cmod) FreeLibrary(cmod);
    return 0;
  }
  ENLNG_OSSL_SYM_WIN(smod, OPENSSL_init_ssl);
  ENLNG_OSSL_SYM_WIN(smod, TLS_client_method);
  ENLNG_OSSL_SYM_WIN(smod, TLS_server_method);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CTX_new);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CTX_free);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CTX_set_default_verify_paths);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CTX_load_verify_locations);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CTX_use_certificate_file);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CTX_use_certificate_chain_file);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CTX_use_PrivateKey_file);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CTX_check_private_key);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CTX_set_verify);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CTX_ctrl);
  ENLNG_OSSL_SYM_WIN(smod, SSL_new);
  ENLNG_OSSL_SYM_WIN(smod, SSL_free);
  ENLNG_OSSL_SYM_WIN(smod, SSL_set_fd);
  ENLNG_OSSL_SYM_WIN(smod, SSL_ctrl);
  ENLNG_OSSL_SYM_WIN(smod, SSL_set_verify);
  ENLNG_OSSL_SYM_WIN(smod, SSL_set1_host);
  ENLNG_OSSL_SYM_WIN(smod, SSL_get0_param);
  ENLNG_OSSL_SYM_WIN(cmod, X509_VERIFY_PARAM_set1_ip_asc);
  ENLNG_OSSL_SYM_WIN(smod, SSL_connect);
  ENLNG_OSSL_SYM_WIN(smod, SSL_accept);
  ENLNG_OSSL_SYM_WIN(smod, SSL_read);
  ENLNG_OSSL_SYM_WIN(smod, SSL_write);
  ENLNG_OSSL_SYM_WIN(smod, SSL_shutdown);
  ENLNG_OSSL_SYM_WIN(smod, SSL_get_error);
  ENLNG_OSSL_SYM_WIN(smod, SSL_get_version);
  ENLNG_OSSL_SYM_WIN(smod, SSL_get_current_cipher);
  ENLNG_OSSL_SYM_WIN(smod, SSL_CIPHER_get_name);
  ENLNG_OSSL_SYM_WIN(smod, SSL_get_verify_result);
  ENLNG_OSSL_SYM_WIN(smod, SSL_get1_peer_certificate);
  ENLNG_OSSL_SYM_WIN(smod, SSL_get_peer_certificate);
  ENLNG_OSSL_SYM_WIN(cmod, X509_free);
  ENLNG_OSSL_SYM_WIN(cmod, ERR_get_error);
  ENLNG_OSSL_SYM_WIN(cmod, ERR_error_string_n);
  if (!enlng_ossl.TLS_client_method || !enlng_ossl.TLS_server_method ||
      !enlng_ossl.SSL_CTX_new || !enlng_ossl.SSL_CTX_free ||
      !enlng_ossl.SSL_new || !enlng_ossl.SSL_free ||
      !enlng_ossl.SSL_set_fd || !enlng_ossl.SSL_connect ||
      !enlng_ossl.SSL_accept || !enlng_ossl.SSL_read ||
      !enlng_ossl.SSL_write || !enlng_ossl.SSL_shutdown ||
      !enlng_ossl.SSL_get_error) {
    memset(&enlng_ossl, 0, sizeof(enlng_ossl));
    FreeLibrary(smod);
    FreeLibrary(cmod);
    return 0;
  }
  enlng_ossl.crypto_mod = (void *)cmod;
  enlng_ossl.ssl_mod = (void *)smod;
#elif !defined(ENLNG_NO_DLOPEN)
  typedef struct {
    const char *crypto;
    const char *ssl;
  } OsslPair;
  static const OsslPair pairs[] = {
#if defined(__APPLE__)
    {"/opt/homebrew/opt/openssl@3/lib/libcrypto.3.dylib",
     "/opt/homebrew/opt/openssl@3/lib/libssl.3.dylib"},
    {"/usr/local/opt/openssl@3/lib/libcrypto.3.dylib",
     "/usr/local/opt/openssl@3/lib/libssl.3.dylib"},
    {"/opt/homebrew/opt/openssl@1.1/lib/libcrypto.1.1.dylib",
     "/opt/homebrew/opt/openssl@1.1/lib/libssl.1.1.dylib"},
    {"/usr/local/opt/openssl@1.1/lib/libcrypto.1.1.dylib",
     "/usr/local/opt/openssl@1.1/lib/libssl.1.1.dylib"},
    {"libcrypto.3.dylib", "libssl.3.dylib"},
    {"libcrypto.1.1.dylib", "libssl.1.1.dylib"},
    {"libcrypto.dylib", "libssl.dylib"}
#else
    {"libcrypto.so.3", "libssl.so.3"},
    {"libcrypto.so.1.1", "libssl.so.1.1"},
    {"libcrypto.so", "libssl.so"}
#endif
  };
  void *cmod = NULL, *smod = NULL;
  for (size_t i = 0; i < sizeof(pairs) / sizeof(pairs[0]); i++) {
    cmod = dlopen(pairs[i].crypto, RTLD_LAZY | RTLD_GLOBAL);
    if (!cmod)
      continue;
    smod = dlopen(pairs[i].ssl, RTLD_LAZY | RTLD_LOCAL);
    if (smod)
      break;
    dlclose(cmod);
    cmod = NULL;
  }
  if (!cmod || !smod) {
    if (smod) dlclose(smod);
    if (cmod) dlclose(cmod);
    return 0;
  }
  ENLNG_OSSL_SYM_POSIX(smod, OPENSSL_init_ssl);
  ENLNG_OSSL_SYM_POSIX(smod, TLS_client_method);
  ENLNG_OSSL_SYM_POSIX(smod, TLS_server_method);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CTX_new);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CTX_free);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CTX_set_default_verify_paths);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CTX_load_verify_locations);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CTX_use_certificate_file);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CTX_use_certificate_chain_file);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CTX_use_PrivateKey_file);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CTX_check_private_key);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CTX_set_verify);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CTX_ctrl);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_new);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_free);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_set_fd);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_ctrl);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_set_verify);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_set1_host);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_get0_param);
  ENLNG_OSSL_SYM_POSIX(cmod, X509_VERIFY_PARAM_set1_ip_asc);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_connect);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_accept);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_read);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_write);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_shutdown);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_get_error);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_get_version);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_get_current_cipher);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_CIPHER_get_name);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_get_verify_result);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_get1_peer_certificate);
  ENLNG_OSSL_SYM_POSIX(smod, SSL_get_peer_certificate);
  ENLNG_OSSL_SYM_POSIX(cmod, X509_free);
  ENLNG_OSSL_SYM_POSIX(cmod, ERR_get_error);
  ENLNG_OSSL_SYM_POSIX(cmod, ERR_error_string_n);
  if (!enlng_ossl.TLS_client_method || !enlng_ossl.TLS_server_method ||
      !enlng_ossl.SSL_CTX_new || !enlng_ossl.SSL_CTX_free ||
      !enlng_ossl.SSL_new || !enlng_ossl.SSL_free ||
      !enlng_ossl.SSL_set_fd || !enlng_ossl.SSL_connect ||
      !enlng_ossl.SSL_accept || !enlng_ossl.SSL_read ||
      !enlng_ossl.SSL_write || !enlng_ossl.SSL_shutdown ||
      !enlng_ossl.SSL_get_error) {
    memset(&enlng_ossl, 0, sizeof(enlng_ossl));
    dlclose(smod);
    dlclose(cmod);
    return 0;
  }
  enlng_ossl.crypto_mod = cmod;
  enlng_ossl.ssl_mod = smod;
#else
  return 0;
#endif
  if (enlng_ossl.OPENSSL_init_ssl)
    enlng_ossl.OPENSSL_init_ssl(0, NULL);
  enlng_ossl.loaded = 1;
  return 1;
}

static inline void enlng_tls_ossl_err_msg(char *out, size_t cap,
                                          const char *fallback) {
  if (enlng_ossl.ERR_get_error && enlng_ossl.ERR_error_string_n) {
    unsigned long e = enlng_ossl.ERR_get_error();
    while (enlng_ossl.ERR_get_error() != 0) {
    }
    if (e != 0) {
      enlng_ossl.ERR_error_string_n(e, out, cap);
      out[cap - 1u] = '\0';
      return;
    }
  }
  snprintf(out, cap, "%s", fallback ? fallback : "OpenSSL error");
}

/* ---------------------------------------------------------------------
 * 2. Standalone Windows Schannel (secur32.dll) ABI & Loader (_WIN32)
 * --------------------------------------------------------------------- */
#if defined(_WIN32)
#define ENLNG_SECBUFFER_VERSION        0u
#define ENLNG_SECBUFFER_EMPTY          0u
#define ENLNG_SECBUFFER_DATA           1u
#define ENLNG_SECBUFFER_TOKEN          2u
#define ENLNG_SECBUFFER_EXTRA          5u
#define ENLNG_SECBUFFER_STREAM_TRAILER 6u
#define ENLNG_SECBUFFER_STREAM_HEADER  7u

#define ENLNG_SECPKG_ATTR_STREAM_SIZES    4u
#define ENLNG_SECPKG_ATTR_CONNECTION_INFO 90u

#define ENLNG_SECPKG_CRED_OUTBOUND 0x00000002u
#define ENLNG_SECURITY_NATIVE_DREP 0x00000010u

#define ENLNG_ISC_REQ_REPLAY_DETECT          0x00000004u
#define ENLNG_ISC_REQ_SEQUENCE_DETECT        0x00000008u
#define ENLNG_ISC_REQ_CONFIDENTIALITY        0x00000010u
#define ENLNG_ISC_REQ_ALLOCATE_MEMORY        0x00000100u
#define ENLNG_ISC_REQ_STREAM                 0x00008000u
#define ENLNG_ISC_REQ_MANUAL_CRED_VALIDATION 0x00080000u

#define ENLNG_SCHANNEL_CRED_VERSION            4u
#define ENLNG_SCH_CRED_MANUAL_CRED_VALIDATION  0x00000008u
#define ENLNG_SCH_CRED_NO_DEFAULT_CREDS        0x00000010u
#define ENLNG_SCH_CRED_AUTO_CRED_VALIDATION    0x00000020u
#define ENLNG_SCH_CRED_REVOCATION_CHECK_CHAIN  0x00000200u
#define ENLNG_SCH_CRED_IGNORE_NO_REVOCATION    0x00000800u
#define ENLNG_SCH_CRED_IGNORE_REVOCATION_OFF   0x00001000u
#define ENLNG_SCH_CRED_USE_STRONG_CRYPTO       0x00400000u

#define ENLNG_SP_PROT_TLS1_2_CLIENT 0x00000800u
#define ENLNG_SP_PROT_TLS1_3_CLIENT 0x00002000u
#define ENLNG_SCHANNEL_SHUTDOWN     1u

#define ENLNG_SEC_E_OK                 ((LONG)0x00000000L)
#define ENLNG_SEC_I_CONTINUE_NEEDED    ((LONG)0x00090312L)
#define ENLNG_SEC_I_CONTEXT_EXPIRED    ((LONG)0x00090317L)
#define ENLNG_SEC_I_RENEGOTIATE        ((LONG)0x00090321L)
#define ENLNG_SEC_E_INCOMPLETE_MESSAGE ((LONG)0x80090318L)

typedef LONG ENLNG_SECURITY_STATUS;

typedef struct {
  ULONG_PTR dwLower;
  ULONG_PTR dwUpper;
} EnlngSecHandle;

typedef struct {
  ULONG cbBuffer;
  ULONG BufferType;
  void *pvBuffer;
} EnlngSecBuffer;

typedef struct {
  ULONG ulVersion;
  ULONG cBuffers;
  EnlngSecBuffer *pBuffers;
} EnlngSecBufferDesc;

typedef struct {
  DWORD LowPart;
  LONG HighPart;
} EnlngSecTimeStamp;

typedef struct {
  DWORD dwVersion;
  DWORD cCreds;
  void *paCred;
  void *hRootStore;
  DWORD cMappers;
  void *aphMappers;
  DWORD cSupportedAlgs;
  void *palgSupportedAlgs;
  DWORD grbitEnabledProtocols;
  DWORD dwMinimumCipherStrength;
  DWORD dwMaximumCipherStrength;
  DWORD dwSessionLifespan;
  DWORD dwFlags;
  DWORD dwCredFormat;
} EnlngSchannelCred;

typedef struct {
  ULONG cbHeader;
  ULONG cbTrailer;
  ULONG cbMaximumMessage;
  ULONG cBuffers;
  ULONG cbBlockSize;
} EnlngSecPkgContext_StreamSizes;

typedef struct {
  DWORD dwProtocol;
  UINT aiCipher;
  DWORD dwCipherStrength;
  UINT aiHash;
  DWORD dwHashStrength;
  UINT aiExch;
  DWORD dwExchStrength;
} EnlngSecPkgContext_ConnectionInfo;

typedef ENLNG_SECURITY_STATUS(WINAPI *EnlngAcquireCredFnA)(
    char *, char *, ULONG, void *, void *, void *, void *, EnlngSecHandle *,
    EnlngSecTimeStamp *);
typedef ENLNG_SECURITY_STATUS(WINAPI *EnlngFreeCredFn)(EnlngSecHandle *);
typedef ENLNG_SECURITY_STATUS(WINAPI *EnlngInitSecCtxFnA)(
    EnlngSecHandle *, EnlngSecHandle *, char *, ULONG, ULONG, ULONG,
    EnlngSecBufferDesc *, ULONG, EnlngSecHandle *, EnlngSecBufferDesc *,
    ULONG *, EnlngSecTimeStamp *);
typedef ENLNG_SECURITY_STATUS(WINAPI *EnlngDeleteSecCtxFn)(EnlngSecHandle *);
typedef ENLNG_SECURITY_STATUS(WINAPI *EnlngApplyCtrlTokenFn)(
    EnlngSecHandle *, EnlngSecBufferDesc *);
typedef ENLNG_SECURITY_STATUS(WINAPI *EnlngQueryCtxAttrFnA)(
    EnlngSecHandle *, ULONG, void *);
typedef ENLNG_SECURITY_STATUS(WINAPI *EnlngFreeCtxBufFn)(void *);
typedef ENLNG_SECURITY_STATUS(WINAPI *EnlngEncryptMsgFn)(
    EnlngSecHandle *, ULONG, EnlngSecBufferDesc *, ULONG);
typedef ENLNG_SECURITY_STATUS(WINAPI *EnlngDecryptMsgFn)(
    EnlngSecHandle *, EnlngSecBufferDesc *, ULONG, ULONG *);

typedef struct {
  unsigned long dwVersion;
  void *EnumerateSecurityPackagesA;
  void *QueryCredentialsAttributesA;
  EnlngAcquireCredFnA AcquireCredentialsHandleA;
  EnlngFreeCredFn FreeCredentialsHandle;
  void *Reserved2;
  EnlngInitSecCtxFnA InitializeSecurityContextA;
  void *AcceptSecurityContext;
  void *CompleteAuthToken;
  EnlngDeleteSecCtxFn DeleteSecurityContext;
  EnlngApplyCtrlTokenFn ApplyControlToken;
  EnlngQueryCtxAttrFnA QueryContextAttributesA;
  void *ImpersonateSecurityContext;
  void *RevertSecurityContext;
  void *MakeSignature;
  void *VerifySignature;
  EnlngFreeCtxBufFn FreeContextBuffer;
  void *QuerySecurityPackageInfoA;
  void *Reserved3;
  void *Reserved4;
  void *Unknown1;
  void *Unknown2;
  void *Unknown3;
  void *Unknown4;
  void *Unknown5;
  EnlngEncryptMsgFn EncryptMessage;
  EnlngDecryptMsgFn DecryptMessage;
} EnlngSecurityFunctionTableA;

typedef EnlngSecurityFunctionTableA *(WINAPI *EnlngInitSecIfFnA)(void);

static struct {
  int loaded;
  HMODULE mod;
  EnlngSecurityFunctionTableA *tbl;
} enlng_schannel;

static inline int enlng_tls_try_load_schannel(void) {
  if (enlng_schannel.loaded)
    return enlng_schannel.tbl != NULL;
  enlng_schannel.loaded = 1;
  HMODULE h = LoadLibraryA("secur32.dll");
  if (!h)
    return 0;
  FARPROC fp = GetProcAddress(h, "InitSecurityInterfaceA");
  if (!fp) {
    FreeLibrary(h);
    return 0;
  }
  EnlngInitSecIfFnA init_fn = NULL;
  memcpy(&init_fn, &fp, sizeof(init_fn));
  EnlngSecurityFunctionTableA *tbl = init_fn ? init_fn() : NULL;
  if (!tbl || !tbl->AcquireCredentialsHandleA || !tbl->FreeCredentialsHandle ||
      !tbl->InitializeSecurityContextA || !tbl->DeleteSecurityContext ||
      !tbl->QueryContextAttributesA || !tbl->FreeContextBuffer ||
      !tbl->EncryptMessage || !tbl->DecryptMessage) {
    FreeLibrary(h);
    return 0;
  }
  enlng_schannel.mod = h;
  enlng_schannel.tbl = tbl;
  return 1;
}
#endif

/* ---------------------------------------------------------------------
 * 3. Thread-Safe TLS State & Reference-Counted Handle Table
 * --------------------------------------------------------------------- */
typedef struct {
  int64_t id;
  int kind;
  int backend;
  int refcount;
  bool closed;
  enlng_sock_t sock;
  int bound_port;
  void *ssl_ctx;
  void *ssl;
#if defined(_WIN32)
  EnlngSecHandle sc_cred;
  EnlngSecHandle sc_ctx;
  bool sc_has_cred;
  bool sc_has_ctx;
  EnlngSecPkgContext_StreamSizes sc_sizes;
  char *sc_target;
  ULONG sc_ctx_req;
  uint8_t *sc_recv_buf;
  size_t sc_recv_len;
  size_t sc_recv_cap;
  uint8_t *sc_plain_buf;
  size_t sc_plain_off;
  size_t sc_plain_len;
  size_t sc_plain_cap;
  bool sc_eof;
#endif
} EnlngTlsObj;

static int enlng_tls_backend_active = ENLNG_TLS_BACKEND_NONE;
static EnlngTlsObj **enlng_tls_slots = NULL;
static int enlng_tls_slot_cap = 0;
static int64_t enlng_tls_next_id = 1;

#if defined(_WIN32)
static volatile LONG enlng_tls_init_state = 0;
static CRITICAL_SECTION enlng_tls_cs;
static inline void enlng_tls_lock_enter(void) { EnterCriticalSection(&enlng_tls_cs); }
static inline void enlng_tls_lock_leave(void) { LeaveCriticalSection(&enlng_tls_cs); }
#else
static pthread_mutex_t enlng_tls_mtx = PTHREAD_MUTEX_INITIALIZER;
static int enlng_tls_inited = 0;
static inline void enlng_tls_lock_enter(void) { pthread_mutex_lock(&enlng_tls_mtx); }
static inline void enlng_tls_lock_leave(void) { pthread_mutex_unlock(&enlng_tls_mtx); }
#endif

static inline void enlng_tls_init_once(void) {
#if defined(_WIN32)
  LONG st = InterlockedCompareExchange(&enlng_tls_init_state, 1, 0);
  if (st == 0) {
    InitializeCriticalSection(&enlng_tls_cs);
    enlng_tls_load_ws_ext();
    if (enlng_tls_try_load_openssl()) {
      enlng_tls_backend_active = ENLNG_TLS_BACKEND_OPENSSL;
    } else if (enlng_tls_try_load_schannel()) {
      enlng_tls_backend_active = ENLNG_TLS_BACKEND_SCHANNEL;
    } else {
      enlng_tls_backend_active = ENLNG_TLS_BACKEND_NONE;
    }
    InterlockedExchange(&enlng_tls_init_state, 2);
  } else {
    while (InterlockedCompareExchange(&enlng_tls_init_state, 2, 2) != 2) {
      Sleep(0);
    }
  }
#else
  enlng_tls_lock_enter();
  if (!enlng_tls_inited) {
    if (enlng_tls_try_load_openssl())
      enlng_tls_backend_active = ENLNG_TLS_BACKEND_OPENSSL;
    else
      enlng_tls_backend_active = ENLNG_TLS_BACKEND_NONE;
    enlng_tls_inited = 1;
  }
  enlng_tls_lock_leave();
#endif
}

static inline void enlng_tls_sock_shutdown_close(enlng_sock_t s) {
  if (s == ENLNG_BAD_SOCK)
    return;
#if defined(_WIN32)
  if (enlng_tls_ws_ext.shutdown_)
    enlng_tls_ws_ext.shutdown_(s, 2);
  enlng_sk_close(s);
#else
  shutdown((int)s, SHUT_RDWR);
  enlng_sk_close(s);
#endif
}

static inline int enlng_tls_query_sock_port(enlng_sock_t s) {
  struct sockaddr_in sa;
  memset(&sa, 0, sizeof(sa));
#if defined(_WIN32)
  int slen = (int)sizeof(sa);
  if (!enlng_tls_ws_ext.getsockname_ ||
      enlng_tls_ws_ext.getsockname_(s, (struct sockaddr *)&sa, &slen) != 0) {
    return 0;
  }
  return (int)enlng_sk_ntohs(sa.sin_port);
#else
  socklen_t slen = (socklen_t)sizeof(sa);
  if (getsockname((int)s, (struct sockaddr *)&sa, &slen) != 0)
    return 0;
  return (int)enlng_sk_ntohs(sa.sin_port);
#endif
}

static inline void enlng_tls_obj_free(EnlngTlsObj *obj) {
  if (!obj)
    return;
  if (obj->ssl) {
    enlng_ossl.SSL_free(obj->ssl);
    obj->ssl = NULL;
  }
  if (obj->ssl_ctx) {
    enlng_ossl.SSL_CTX_free(obj->ssl_ctx);
    obj->ssl_ctx = NULL;
  }
#if defined(_WIN32)
  if (obj->sc_has_ctx && enlng_schannel.tbl) {
    enlng_schannel.tbl->DeleteSecurityContext(&obj->sc_ctx);
    obj->sc_has_ctx = false;
  }
  if (obj->sc_has_cred && enlng_schannel.tbl) {
    enlng_schannel.tbl->FreeCredentialsHandle(&obj->sc_cred);
    obj->sc_has_cred = false;
  }
  free(obj->sc_target);
  free(obj->sc_recv_buf);
  free(obj->sc_plain_buf);
#endif
  if (obj->sock != ENLNG_BAD_SOCK) {
    enlng_sk_close(obj->sock);
    obj->sock = ENLNG_BAD_SOCK;
  }
  free(obj);
}

static inline void enlng_tls_obj_release(EnlngTlsObj *obj) {
  if (!obj)
    return;
  int destroy = 0;
  enlng_tls_lock_enter();
  obj->refcount--;
  if (obj->refcount <= 0)
    destroy = 1;
  enlng_tls_lock_leave();
  if (destroy)
    enlng_tls_obj_free(obj);
}

static inline int64_t enlng_tls_register_obj(EnlngTlsObj *obj) {
  enlng_tls_lock_enter();
  int free_idx = -1;
  for (int i = 0; i < enlng_tls_slot_cap; i++) {
    if (!enlng_tls_slots[i]) {
      free_idx = i;
      break;
    }
  }
  if (free_idx < 0) {
    int ncap = enlng_tls_slot_cap > 0 ? enlng_tls_slot_cap * 2 : 64;
    EnlngTlsObj **ns = (EnlngTlsObj **)realloc(
        enlng_tls_slots, sizeof(EnlngTlsObj *) * (size_t)ncap);
    if (!ns) {
      enlng_tls_lock_leave();
      return -1;
    }
    for (int i = enlng_tls_slot_cap; i < ncap; i++)
      ns[i] = NULL;
    free_idx = enlng_tls_slot_cap;
    enlng_tls_slots = ns;
    enlng_tls_slot_cap = ncap;
  }
  obj->id = enlng_tls_next_id++;
  obj->refcount = 1;
  enlng_tls_slots[free_idx] = obj;
  enlng_tls_lock_leave();
  return obj->id;
}

static inline EnlngTlsObj *enlng_tls_acquire_obj(int64_t id, int expected_kind) {
  EnlngTlsObj *found = NULL;
  enlng_tls_lock_enter();
  for (int i = 0; i < enlng_tls_slot_cap; i++) {
    EnlngTlsObj *o = enlng_tls_slots[i];
    if (o && o->id == id && !o->closed) {
      if (expected_kind == 0 || o->kind == expected_kind) {
        o->refcount++;
        found = o;
      }
      break;
    }
  }
  enlng_tls_lock_leave();
  return found;
}

static inline EnlngTlsObj *enlng_tls_detach_obj(int64_t id) {
  EnlngTlsObj *found = NULL;
  enlng_tls_lock_enter();
  for (int i = 0; i < enlng_tls_slot_cap; i++) {
    EnlngTlsObj *o = enlng_tls_slots[i];
    if (o && o->id == id) {
      enlng_tls_slots[i] = NULL;
      o->closed = true;
      found = o;
      break;
    }
  }
  enlng_tls_lock_leave();
  return found;
}

/* ---------------------------------------------------------------------
 * 4. Shared Helpers (Validation, Sock I/O, OpenSSL Server CTX)
 * --------------------------------------------------------------------- */
static inline int enlng_tls_is_ip_literal(const char *s) {
  if (!s || !s[0])
    return 0;
  if (strchr(s, ':') != NULL)
    return 1;
  int dots = 0;
  int digits = 0;
  for (const char *p = s; *p; p++) {
    if (*p >= '0' && *p <= '9') {
      digits++;
    } else if (*p == '.') {
      dots++;
      digits = 0;
    } else {
      return 0;
    }
  }
  return dots == 3 && digits > 0;
}

static inline int enlng_tls_raw_send_all(enlng_sock_t s, const uint8_t *buf,
                                         size_t len) {
  size_t off = 0;
  while (off < len) {
    size_t chunk = len - off;
    if (chunk > 65536u)
      chunk = 65536u;
    enlng_wait_begin();
    int n = (int)enlng_sk_send(s, (const char *)(buf + off), chunk);
    enlng_wait_end();
    if (n <= 0)
      return -1;
    off += (size_t)n;
  }
  return 0;
}

static inline int enlng_tls_raw_recv_chunk(enlng_sock_t s, uint8_t *buf,
                                           size_t cap) {
  enlng_wait_begin();
  int n = (int)enlng_sk_recv(s, (char *)buf, cap);
  enlng_wait_end();
  return n;
}

static inline int enlng_tls_buf_ensure(uint8_t **buf, size_t *cap,
                                       size_t need) {
  if (need <= *cap)
    return 0;
  size_t ncap = *cap ? *cap : 8192u;
  while (ncap < need) {
    if (ncap > (size_t)ENLNG_TLS_MAX_RECV_CAP)
      return -1;
    ncap *= 2u;
  }
  uint8_t *nb = (uint8_t *)realloc(*buf, ncap);
  if (!nb)
    return -1;
  *buf = nb;
  *cap = ncap;
  return 0;
}

static inline void *enlng_tls_make_server_ssl_ctx(const char *cert_pem,
                                                  const char *key_pem,
                                                  char *err_buf,
                                                  size_t err_cap) {
  FILE *fc = fopen(cert_pem, "rb");
  if (!fc) {
    snprintf(err_buf, err_cap, "Cannot read TLS certificate file '%s'.",
             cert_pem);
    return NULL;
  }
  fclose(fc);
  FILE *fk = fopen(key_pem, "rb");
  if (!fk) {
    snprintf(err_buf, err_cap, "Cannot read TLS private key file '%s'.",
             key_pem);
    return NULL;
  }
  fclose(fk);

  const void *meth = enlng_ossl.TLS_server_method();
  if (!meth) {
    snprintf(err_buf, err_cap, "TLS_server_method unavailable.");
    return NULL;
  }
  void *ctx = enlng_ossl.SSL_CTX_new(meth);
  if (!ctx) {
    enlng_tls_ossl_err_msg(err_buf, err_cap, "SSL_CTX_new failed.");
    return NULL;
  }
  if (enlng_ossl.SSL_CTX_ctrl) {
    enlng_ossl.SSL_CTX_ctrl(ctx, ENLNG_OSSL_CTRL_SET_MIN_PROTO,
                            ENLNG_OSSL_TLS1_2_VERSION, NULL);
    enlng_ossl.SSL_CTX_ctrl(ctx, ENLNG_OSSL_CTRL_MODE,
                            ENLNG_OSSL_MODE_AUTO_RETRY, NULL);
  }
  int cert_ok = 0;
  if (enlng_ossl.SSL_CTX_use_certificate_chain_file) {
    cert_ok = enlng_ossl.SSL_CTX_use_certificate_chain_file(ctx, cert_pem);
  } else if (enlng_ossl.SSL_CTX_use_certificate_file) {
    cert_ok = enlng_ossl.SSL_CTX_use_certificate_file(
        ctx, cert_pem, ENLNG_OSSL_FILETYPE_PEM);
  }
  if (cert_ok != 1) {
    enlng_tls_ossl_err_msg(err_buf, err_cap,
                           "Invalid or corrupt TLS certificate PEM.");
    enlng_ossl.SSL_CTX_free(ctx);
    return NULL;
  }
  if (!enlng_ossl.SSL_CTX_use_PrivateKey_file ||
      enlng_ossl.SSL_CTX_use_PrivateKey_file(ctx, key_pem,
                                             ENLNG_OSSL_FILETYPE_PEM) != 1) {
    enlng_tls_ossl_err_msg(err_buf, err_cap,
                           "Invalid or corrupt TLS private key PEM.");
    enlng_ossl.SSL_CTX_free(ctx);
    return NULL;
  }
  if (!enlng_ossl.SSL_CTX_check_private_key ||
      enlng_ossl.SSL_CTX_check_private_key(ctx) != 1) {
    enlng_tls_ossl_err_msg(err_buf, err_cap,
                           "TLS certificate and private key do not match.");
    enlng_ossl.SSL_CTX_free(ctx);
    return NULL;
  }
  return ctx;
}

/* ---------------------------------------------------------------------
 * 5. Windows Schannel Client Implementation
 * --------------------------------------------------------------------- */
#if defined(_WIN32)
static inline int enlng_tls_schannel_handshake(EnlngTlsObj *obj,
                                               const char *target_name,
                                               bool verify, char *err_buf,
                                               size_t err_cap) {
  EnlngSecurityFunctionTableA *tbl = enlng_schannel.tbl;
  EnlngSchannelCred cred;
  memset(&cred, 0, sizeof(cred));
  cred.dwVersion = ENLNG_SCHANNEL_CRED_VERSION;
  cred.dwFlags = ENLNG_SCH_CRED_NO_DEFAULT_CREDS | ENLNG_SCH_CRED_USE_STRONG_CRYPTO;
  if (verify) {
    cred.dwFlags |= ENLNG_SCH_CRED_AUTO_CRED_VALIDATION |
                    ENLNG_SCH_CRED_REVOCATION_CHECK_CHAIN |
                    ENLNG_SCH_CRED_IGNORE_NO_REVOCATION |
                    ENLNG_SCH_CRED_IGNORE_REVOCATION_OFF;
  } else {
    cred.dwFlags |= ENLNG_SCH_CRED_MANUAL_CRED_VALIDATION;
  }

  static const DWORD proto_tries[3] = {
    ENLNG_SP_PROT_TLS1_2_CLIENT | ENLNG_SP_PROT_TLS1_3_CLIENT,
    ENLNG_SP_PROT_TLS1_2_CLIENT,
    0u
  };
  ENLNG_SECURITY_STATUS st = -1;
  EnlngSecTimeStamp ts;
  for (int i = 0; i < 3; i++) {
    cred.grbitEnabledProtocols = proto_tries[i];
    st = tbl->AcquireCredentialsHandleA(
        NULL, "Microsoft Unified Security Protocol Provider",
        ENLNG_SECPKG_CRED_OUTBOUND, NULL, &cred, NULL, NULL, &obj->sc_cred,
        &ts);
    if (st == ENLNG_SEC_E_OK)
      break;
  }
  if (st != ENLNG_SEC_E_OK) {
    snprintf(err_buf, err_cap,
             "Schannel AcquireCredentialsHandleA failed (0x%08lx).",
             (unsigned long)st);
    return -1;
  }
  obj->sc_has_cred = true;

  obj->sc_ctx_req = ENLNG_ISC_REQ_REPLAY_DETECT |
                    ENLNG_ISC_REQ_SEQUENCE_DETECT |
                    ENLNG_ISC_REQ_CONFIDENTIALITY |
                    ENLNG_ISC_REQ_ALLOCATE_MEMORY |
                    ENLNG_ISC_REQ_STREAM;
  if (!verify)
    obj->sc_ctx_req |= ENLNG_ISC_REQ_MANUAL_CRED_VALIDATION;

  if (target_name && target_name[0]) {
    size_t tl = strlen(target_name);
    obj->sc_target = (char *)malloc(tl + 1u);
    if (!obj->sc_target) {
      snprintf(err_buf, err_cap, "Out of memory.");
      return -1;
    }
    memcpy(obj->sc_target, target_name, tl + 1u);
  }

  EnlngSecBuffer out_buf;
  out_buf.cbBuffer = 0;
  out_buf.BufferType = ENLNG_SECBUFFER_TOKEN;
  out_buf.pvBuffer = NULL;
  EnlngSecBufferDesc out_desc;
  out_desc.ulVersion = ENLNG_SECBUFFER_VERSION;
  out_desc.cBuffers = 1;
  out_desc.pBuffers = &out_buf;

  ULONG out_attrs = 0;
  enlng_wait_begin();
  st = tbl->InitializeSecurityContextA(
      &obj->sc_cred, NULL, obj->sc_target, obj->sc_ctx_req, 0,
      ENLNG_SECURITY_NATIVE_DREP, NULL, 0, &obj->sc_ctx, &out_desc, &out_attrs,
      &ts);
  enlng_wait_end();

  if (st != ENLNG_SEC_I_CONTINUE_NEEDED && st != ENLNG_SEC_E_OK) {
    if (out_buf.pvBuffer)
      tbl->FreeContextBuffer(out_buf.pvBuffer);
    snprintf(err_buf, err_cap,
             "Schannel initial handshake failed (0x%08lx).", (unsigned long)st);
    return -1;
  }
  obj->sc_has_ctx = true;

  if (out_buf.cbBuffer > 0 && out_buf.pvBuffer) {
    int s_rc = enlng_tls_raw_send_all(obj->sock, (const uint8_t *)out_buf.pvBuffer,
                                      (size_t)out_buf.cbBuffer);
    tbl->FreeContextBuffer(out_buf.pvBuffer);
    if (s_rc != 0) {
      snprintf(err_buf, err_cap, "Failed sending TLS ClientHello.");
      return -1;
    }
  }

  while (st == ENLNG_SEC_I_CONTINUE_NEEDED ||
         st == ENLNG_SEC_E_INCOMPLETE_MESSAGE) {
    if (obj->sc_recv_len == 0 || st == ENLNG_SEC_E_INCOMPLETE_MESSAGE) {
      if (enlng_tls_buf_ensure(&obj->sc_recv_buf, &obj->sc_recv_cap,
                               obj->sc_recv_len + 16384u) != 0) {
        snprintf(err_buf, err_cap, "TLS handshake buffer limit exceeded.");
        return -1;
      }
      int n = enlng_tls_raw_recv_chunk(
          obj->sock, obj->sc_recv_buf + obj->sc_recv_len,
          obj->sc_recv_cap - obj->sc_recv_len);
      if (n <= 0) {
        snprintf(err_buf, err_cap,
                 "TLS handshake failed: peer closed or timed out.");
        return -1;
      }
      obj->sc_recv_len += (size_t)n;
    }

    EnlngSecBuffer in_bufs[2];
    in_bufs[0].cbBuffer = (ULONG)obj->sc_recv_len;
    in_bufs[0].BufferType = ENLNG_SECBUFFER_TOKEN;
    in_bufs[0].pvBuffer = obj->sc_recv_buf;
    in_bufs[1].cbBuffer = 0;
    in_bufs[1].BufferType = ENLNG_SECBUFFER_EMPTY;
    in_bufs[1].pvBuffer = NULL;

    EnlngSecBufferDesc in_desc;
    in_desc.ulVersion = ENLNG_SECBUFFER_VERSION;
    in_desc.cBuffers = 2;
    in_desc.pBuffers = in_bufs;

    out_buf.cbBuffer = 0;
    out_buf.BufferType = ENLNG_SECBUFFER_TOKEN;
    out_buf.pvBuffer = NULL;

    enlng_wait_begin();
    st = tbl->InitializeSecurityContextA(
        &obj->sc_cred, &obj->sc_ctx, obj->sc_target, obj->sc_ctx_req, 0,
        ENLNG_SECURITY_NATIVE_DREP, &in_desc, 0, NULL, &out_desc, &out_attrs,
        &ts);
    enlng_wait_end();

    if (out_buf.cbBuffer > 0 && out_buf.pvBuffer) {
      int s_rc = enlng_tls_raw_send_all(
          obj->sock, (const uint8_t *)out_buf.pvBuffer,
          (size_t)out_buf.cbBuffer);
      tbl->FreeContextBuffer(out_buf.pvBuffer);
      out_buf.pvBuffer = NULL;
      if (s_rc != 0) {
        snprintf(err_buf, err_cap, "Failed sending TLS handshake message.");
        return -1;
      }
    }

    if (st == ENLNG_SEC_E_INCOMPLETE_MESSAGE)
      continue;

    if (in_bufs[1].BufferType == ENLNG_SECBUFFER_EXTRA &&
        in_bufs[1].cbBuffer > 0 &&
        (size_t)in_bufs[1].cbBuffer <= obj->sc_recv_len) {
      size_t extra = (size_t)in_bufs[1].cbBuffer;
      memmove(obj->sc_recv_buf, obj->sc_recv_buf + (obj->sc_recv_len - extra),
              extra);
      obj->sc_recv_len = extra;
    } else {
      obj->sc_recv_len = 0;
    }

    if (st == ENLNG_SEC_E_OK)
      break;
    if (st != ENLNG_SEC_I_CONTINUE_NEEDED) {
      snprintf(err_buf, err_cap,
               "TLS handshake/certificate verification failed (0x%08lx).",
               (unsigned long)st);
      return -1;
    }
  }

  st = tbl->QueryContextAttributesA(&obj->sc_ctx,
                                    ENLNG_SECPKG_ATTR_STREAM_SIZES,
                                    &obj->sc_sizes);
  if (st != ENLNG_SEC_E_OK) {
    snprintf(err_buf, err_cap,
             "Schannel QueryContextAttributesA(STREAM_SIZES) failed (0x%08lx).",
             (unsigned long)st);
    return -1;
  }
  return 0;
}

static inline int enlng_tls_schannel_send(EnlngTlsObj *obj,
                                          const uint8_t *data, size_t len,
                                          char *err_buf, size_t err_cap) {
  EnlngSecurityFunctionTableA *tbl = enlng_schannel.tbl;
  size_t max_msg = obj->sc_sizes.cbMaximumMessage > 0
                       ? (size_t)obj->sc_sizes.cbMaximumMessage
                       : 16384u;
  size_t hdr_sz = (size_t)obj->sc_sizes.cbHeader;
  size_t trl_sz = (size_t)obj->sc_sizes.cbTrailer;
  size_t off = 0;
  while (off < len) {
    size_t chunk = len - off;
    if (chunk > max_msg)
      chunk = max_msg;
    size_t total = hdr_sz + chunk + trl_sz;
    uint8_t *pkt = (uint8_t *)malloc(total);
    if (!pkt) {
      snprintf(err_buf, err_cap, "Out of memory.");
      return -1;
    }
    memcpy(pkt + hdr_sz, data + off, chunk);

    EnlngSecBuffer bufs[4];
    bufs[0].cbBuffer = (ULONG)hdr_sz;
    bufs[0].BufferType = ENLNG_SECBUFFER_STREAM_HEADER;
    bufs[0].pvBuffer = pkt;
    bufs[1].cbBuffer = (ULONG)chunk;
    bufs[1].BufferType = ENLNG_SECBUFFER_DATA;
    bufs[1].pvBuffer = pkt + hdr_sz;
    bufs[2].cbBuffer = (ULONG)trl_sz;
    bufs[2].BufferType = ENLNG_SECBUFFER_STREAM_TRAILER;
    bufs[2].pvBuffer = pkt + hdr_sz + chunk;
    bufs[3].cbBuffer = 0;
    bufs[3].BufferType = ENLNG_SECBUFFER_EMPTY;
    bufs[3].pvBuffer = NULL;

    EnlngSecBufferDesc desc;
    desc.ulVersion = ENLNG_SECBUFFER_VERSION;
    desc.cBuffers = 4;
    desc.pBuffers = bufs;

    ENLNG_SECURITY_STATUS st = tbl->EncryptMessage(&obj->sc_ctx, 0, &desc, 0);
    if (st != ENLNG_SEC_E_OK) {
      free(pkt);
      snprintf(err_buf, err_cap, "Schannel EncryptMessage failed (0x%08lx).",
               (unsigned long)st);
      return -1;
    }
    size_t wire_len = (size_t)bufs[0].cbBuffer + (size_t)bufs[1].cbBuffer +
                      (size_t)bufs[2].cbBuffer;
    int s_rc = enlng_tls_raw_send_all(obj->sock, pkt, wire_len);
    free(pkt);
    if (s_rc != 0) {
      snprintf(err_buf, err_cap, "tls_send: failed writing encrypted data.");
      return -1;
    }
    off += chunk;
  }
  return 0;
}

static inline int enlng_tls_schannel_recv(EnlngTlsObj *obj, uint8_t *out,
                                          size_t max_bytes, size_t *out_len,
                                          char *err_buf, size_t err_cap) {
  EnlngSecurityFunctionTableA *tbl = enlng_schannel.tbl;
  *out_len = 0;

  if (obj->sc_plain_off < obj->sc_plain_len) {
    size_t avail = obj->sc_plain_len - obj->sc_plain_off;
    size_t take = avail < max_bytes ? avail : max_bytes;
    memcpy(out, obj->sc_plain_buf + obj->sc_plain_off, take);
    obj->sc_plain_off += take;
    if (obj->sc_plain_off == obj->sc_plain_len) {
      obj->sc_plain_off = 0;
      obj->sc_plain_len = 0;
    }
    *out_len = take;
    return 0;
  }

  if (obj->sc_eof)
    return 0;

  for (;;) {
    if (obj->sc_recv_len > 0) {
      EnlngSecBuffer bufs[4];
      bufs[0].cbBuffer = (ULONG)obj->sc_recv_len;
      bufs[0].BufferType = ENLNG_SECBUFFER_DATA;
      bufs[0].pvBuffer = obj->sc_recv_buf;
      for (int i = 1; i < 4; i++) {
        bufs[i].cbBuffer = 0;
        bufs[i].BufferType = ENLNG_SECBUFFER_EMPTY;
        bufs[i].pvBuffer = NULL;
      }
      EnlngSecBufferDesc desc;
      desc.ulVersion = ENLNG_SECBUFFER_VERSION;
      desc.cBuffers = 4;
      desc.pBuffers = bufs;

      ENLNG_SECURITY_STATUS st = tbl->DecryptMessage(&obj->sc_ctx, &desc, 0, NULL);
      if (st == ENLNG_SEC_E_OK || st == ENLNG_SEC_I_RENEGOTIATE) {
        const uint8_t *pdata = NULL;
        size_t plen = 0;
        const uint8_t *extra_p = NULL;
        size_t extra_len = 0;
        for (int i = 0; i < 4; i++) {
          if (bufs[i].BufferType == ENLNG_SECBUFFER_DATA && bufs[i].cbBuffer > 0) {
            pdata = (const uint8_t *)bufs[i].pvBuffer;
            plen = (size_t)bufs[i].cbBuffer;
          } else if (bufs[i].BufferType == ENLNG_SECBUFFER_EXTRA &&
                     bufs[i].cbBuffer > 0) {
            extra_p = (const uint8_t *)bufs[i].pvBuffer;
            extra_len = (size_t)bufs[i].cbBuffer;
          }
        }
        if (pdata && plen > 0) {
          if (enlng_tls_buf_ensure(&obj->sc_plain_buf, &obj->sc_plain_cap,
                                   obj->sc_plain_len + plen) != 0) {
            snprintf(err_buf, err_cap, "TLS plaintext buffer limit exceeded.");
            return -1;
          }
          memcpy(obj->sc_plain_buf + obj->sc_plain_len, pdata, plen);
          obj->sc_plain_len += plen;
        }
        if (extra_p && extra_len > 0 && extra_len <= obj->sc_recv_len) {
          memmove(obj->sc_recv_buf, extra_p, extra_len);
          obj->sc_recv_len = extra_len;
        } else {
          obj->sc_recv_len = 0;
        }
        if (st == ENLNG_SEC_I_RENEGOTIATE) {
          EnlngSecBuffer in_r[2];
          in_r[0].cbBuffer = (ULONG)obj->sc_recv_len;
          in_r[0].BufferType = ENLNG_SECBUFFER_TOKEN;
          in_r[0].pvBuffer = obj->sc_recv_buf;
          in_r[1].cbBuffer = 0;
          in_r[1].BufferType = ENLNG_SECBUFFER_EMPTY;
          in_r[1].pvBuffer = NULL;
          EnlngSecBufferDesc ind_r = {ENLNG_SECBUFFER_VERSION, 2, in_r};
          EnlngSecBuffer out_r = {0, ENLNG_SECBUFFER_TOKEN, NULL};
          EnlngSecBufferDesc outd_r = {ENLNG_SECBUFFER_VERSION, 1, &out_r};
          ULONG attrs_r = 0;
          EnlngSecTimeStamp ts_r;
          ENLNG_SECURITY_STATUS rst = tbl->InitializeSecurityContextA(
              &obj->sc_cred, &obj->sc_ctx, obj->sc_target, obj->sc_ctx_req, 0,
              ENLNG_SECURITY_NATIVE_DREP, &ind_r, 0, NULL, &outd_r, &attrs_r,
              &ts_r);
          if (out_r.cbBuffer > 0 && out_r.pvBuffer) {
            (void)enlng_tls_raw_send_all(
                obj->sock, (const uint8_t *)out_r.pvBuffer,
                (size_t)out_r.cbBuffer);
            tbl->FreeContextBuffer(out_r.pvBuffer);
          }
          if (in_r[1].BufferType == ENLNG_SECBUFFER_EXTRA &&
              in_r[1].cbBuffer > 0 &&
              (size_t)in_r[1].cbBuffer <= obj->sc_recv_len) {
            size_t ex = (size_t)in_r[1].cbBuffer;
            memmove(obj->sc_recv_buf,
                    obj->sc_recv_buf + (obj->sc_recv_len - ex), ex);
            obj->sc_recv_len = ex;
          } else if (rst != ENLNG_SEC_E_INCOMPLETE_MESSAGE) {
            obj->sc_recv_len = 0;
          }
        }
        if (obj->sc_plain_off < obj->sc_plain_len) {
          size_t avail = obj->sc_plain_len - obj->sc_plain_off;
          size_t take = avail < max_bytes ? avail : max_bytes;
          memcpy(out, obj->sc_plain_buf + obj->sc_plain_off, take);
          obj->sc_plain_off += take;
          if (obj->sc_plain_off == obj->sc_plain_len) {
            obj->sc_plain_off = 0;
            obj->sc_plain_len = 0;
          }
          *out_len = take;
          return 0;
        }
        continue;
      } else if (st == ENLNG_SEC_I_CONTEXT_EXPIRED) {
        obj->sc_eof = true;
        obj->sc_recv_len = 0;
        *out_len = 0;
        return 0;
      } else if (st != ENLNG_SEC_E_INCOMPLETE_MESSAGE) {
        snprintf(err_buf, err_cap, "tls_recv: Schannel DecryptMessage failed (0x%08lx).",
                 (unsigned long)st);
        return -1;
      }
    }

    if (enlng_tls_buf_ensure(&obj->sc_recv_buf, &obj->sc_recv_cap,
                             obj->sc_recv_len + 16384u) != 0) {
      snprintf(err_buf, err_cap, "tls_recv: buffer limit exceeded.");
      return -1;
    }
    int n = enlng_tls_raw_recv_chunk(obj->sock,
                                     obj->sc_recv_buf + obj->sc_recv_len,
                                     obj->sc_recv_cap - obj->sc_recv_len);
    if (n == 0) {
      if (obj->sc_recv_len == 0) {
        obj->sc_eof = true;
        *out_len = 0;
        return 0;
      }
      snprintf(err_buf, err_cap, "tls_recv: truncated TLS record on EOF.");
      return -1;
    }
    if (n < 0) {
      snprintf(err_buf, err_cap, "tls_recv: socket read failed or timed out.");
      return -1;
    }
    obj->sc_recv_len += (size_t)n;
  }
}

static inline void enlng_tls_schannel_shutdown(EnlngTlsObj *obj) {
  EnlngSecurityFunctionTableA *tbl = enlng_schannel.tbl;
  if (!tbl || !obj->sc_has_ctx || !tbl->ApplyControlToken)
    return;
  DWORD sd_type = ENLNG_SCHANNEL_SHUTDOWN;
  EnlngSecBuffer sb;
  sb.cbBuffer = sizeof(sd_type);
  sb.BufferType = ENLNG_SECBUFFER_TOKEN;
  sb.pvBuffer = &sd_type;
  EnlngSecBufferDesc sbd = {ENLNG_SECBUFFER_VERSION, 1, &sb};
  if (tbl->ApplyControlToken(&obj->sc_ctx, &sbd) == ENLNG_SEC_E_OK) {
    EnlngSecBuffer out_b = {0, ENLNG_SECBUFFER_TOKEN, NULL};
    EnlngSecBufferDesc out_d = {ENLNG_SECBUFFER_VERSION, 1, &out_b};
    ULONG attrs = 0;
    EnlngSecTimeStamp ts;
    ENLNG_SECURITY_STATUS st = tbl->InitializeSecurityContextA(
        &obj->sc_cred, &obj->sc_ctx, obj->sc_target, obj->sc_ctx_req, 0,
        ENLNG_SECURITY_NATIVE_DREP, NULL, 0, NULL, &out_d, &attrs, &ts);
    if ((st == ENLNG_SEC_E_OK || st == ENLNG_SEC_I_CONTEXT_EXPIRED) &&
        out_b.cbBuffer > 0 && out_b.pvBuffer) {
      (void)enlng_tls_raw_send_all(obj->sock, (const uint8_t *)out_b.pvBuffer,
                                   (size_t)out_b.cbBuffer);
      tbl->FreeContextBuffer(out_b.pvBuffer);
    }
  }
}

static inline void enlng_tls_schannel_peer_info(EnlngTlsObj *obj,
                                                char *proto_out, size_t pcap,
                                                char *cipher_out, size_t ccap) {
  EnlngSecPkgContext_ConnectionInfo ci;
  memset(&ci, 0, sizeof(ci));
  if (enlng_schannel.tbl &&
      enlng_schannel.tbl->QueryContextAttributesA(
          &obj->sc_ctx, ENLNG_SECPKG_ATTR_CONNECTION_INFO, &ci) ==
          ENLNG_SEC_E_OK) {
    if (ci.dwProtocol & 0x00003000u)
      snprintf(proto_out, pcap, "TLSv1.3");
    else if (ci.dwProtocol & 0x00000c00u)
      snprintf(proto_out, pcap, "TLSv1.2");
    else if (ci.dwProtocol & 0x00000300u)
      snprintf(proto_out, pcap, "TLSv1.1");
    else
      snprintf(proto_out, pcap, "TLSv1.0");

    const char *cname = "UNKNOWN";
    switch (ci.aiCipher) {
    case 0x6610u: cname = "AES_256"; break;
    case 0x660eu: cname = "AES_128"; break;
    case 0x660fu: cname = "AES_192"; break;
    case 0x6603u: cname = "3DES"; break;
    case 0x6801u: cname = "RC4"; break;
    default: break;
    }
    const char *hname = "SHA";
    switch (ci.aiHash) {
    case 0x800cu: hname = "SHA256"; break;
    case 0x800du: hname = "SHA384"; break;
    case 0x800eu: hname = "SHA512"; break;
    case 0x8004u: hname = "SHA1"; break;
    default: break;
    }
    snprintf(cipher_out, ccap, "%s_%s", cname, hname);
  } else {
    snprintf(proto_out, pcap, "TLSv1.2");
    snprintf(cipher_out, ccap, "SCHANNEL");
  }
}
#endif

/* ---------------------------------------------------------------------
 * 6. EnlngHttpTransport Bridge for http_server_start_tls
 * --------------------------------------------------------------------- */
typedef struct {
  void *ssl_ctx;
} EnlngTlsHttpServerCtx;

typedef struct {
  void *ssl;
  enlng_sock_t fd;
} EnlngTlsHttpConnCtx;

/* NOTE: M3 wraps accept_tp_fn, recv_fn, send_fn in enlng_wait_begin/end,
   so these callbacks perform pure C I/O with zero GC allocs & zero nesting. */
static int enlng_tls_http_recv(void *ctx, uint8_t *buf, size_t len) {
  EnlngTlsHttpConnCtx *hc = (EnlngTlsHttpConnCtx *)ctx;
  if (!hc || !hc->ssl)
    return -1;
  int want = len > 0x7fffffffu ? 0x7fffffff : (int)len;
  int r = enlng_ossl.SSL_read(hc->ssl, buf, want);
  if (r > 0)
    return r;
  int err = enlng_ossl.SSL_get_error(hc->ssl, r);
  if (r == 0 || err == ENLNG_OSSL_ERR_ZERO_RETURN)
    return 0;
  return -1;
}

static int enlng_tls_http_send(void *ctx, const uint8_t *buf, size_t len) {
  EnlngTlsHttpConnCtx *hc = (EnlngTlsHttpConnCtx *)ctx;
  if (!hc || !hc->ssl)
    return -1;
  if (len == 0)
    return 0;
  size_t off = 0;
  while (off < len) {
    size_t rem = len - off;
    int chunk = rem > 0x7fffffffu ? 0x7fffffff : (int)rem;
    int w = enlng_ossl.SSL_write(hc->ssl, buf + off, chunk);
    if (w <= 0)
      return -1;
    off += (size_t)w;
  }
  return off > 0x7fffffffu ? 0x7fffffff : (int)off;
}

static void enlng_tls_http_close(void *ctx) {
  EnlngTlsHttpConnCtx *hc = (EnlngTlsHttpConnCtx *)ctx;
  if (!hc)
    return;
  if (hc->ssl) {
    enlng_ossl.SSL_shutdown(hc->ssl);
    enlng_ossl.SSL_free(hc->ssl);
    hc->ssl = NULL;
  }
  if (hc->fd != ENLNG_BAD_SOCK) {
    enlng_sk_close(hc->fd);
    hc->fd = ENLNG_BAD_SOCK;
  }
  free(hc);
}

static int enlng_tls_http_accept(void *tls_ctx, intptr_t client_fd,
                                 EnlngHttpTransport *out_tp, char *remote_buf,
                                 size_t rsz) {
  (void)remote_buf;
  (void)rsz;
  EnlngTlsHttpServerCtx *sctx = (EnlngTlsHttpServerCtx *)tls_ctx;
  if (!sctx || !sctx->ssl_ctx || !out_tp)
    return -1;
  EnlngTlsHttpConnCtx *hc =
      (EnlngTlsHttpConnCtx *)calloc(1, sizeof(EnlngTlsHttpConnCtx));
  if (!hc)
    return -1;
  hc->fd = (enlng_sock_t)client_fd;
  hc->ssl = enlng_ossl.SSL_new(sctx->ssl_ctx);
  if (!hc->ssl) {
    free(hc);
    return -1;
  }
  if (enlng_ossl.SSL_set_fd(hc->ssl, (int)(intptr_t)hc->fd) != 1 ||
      enlng_ossl.SSL_accept(hc->ssl) != 1) {
    enlng_ossl.SSL_free(hc->ssl);
    free(hc);
    return -1;
  }
  out_tp->ctx = hc;
  out_tp->recv_fn = enlng_tls_http_recv;
  out_tp->send_fn = enlng_tls_http_send;
  out_tp->close_fn = enlng_tls_http_close;
  return 0;
}

static void enlng_tls_http_close_ctx(void *tls_ctx) {
  EnlngTlsHttpServerCtx *sctx = (EnlngTlsHttpServerCtx *)tls_ctx;
  if (!sctx)
    return;
  if (sctx->ssl_ctx && enlng_ossl.SSL_CTX_free) {
    enlng_ossl.SSL_CTX_free(sctx->ssl_ctx);
    sctx->ssl_ctx = NULL;
  }
  free(sctx);
}

#endif /* !__EMSCRIPTEN__ */

/* ---------------------------------------------------------------------
 * 7. Builtin Implementations (11 Builtins)
 * --------------------------------------------------------------------- */
static inline EnlngVal enlng_builtin_tls_available(void) {
#if defined(__EMSCRIPTEN__)
  return enlng_make_bool(false);
#else
  enlng_tls_init_once();
  return enlng_make_bool(enlng_tls_backend_active != ENLNG_TLS_BACKEND_NONE);
#endif
}

static inline EnlngVal enlng_builtin_tls_info(void) {
  EnlngVal m = enlng_make_map(enlng_map_create());
#if defined(__EMSCRIPTEN__)
  enlng_map_set(m, "available", enlng_make_bool(false));
  enlng_map_set(m, "backend", enlng_make_string("none"));
  enlng_map_set(m, "client", enlng_make_bool(false));
  enlng_map_set(m, "server", enlng_make_bool(false));
#else
  enlng_tls_init_once();
  bool avail = (enlng_tls_backend_active != ENLNG_TLS_BACKEND_NONE);
  const char *bname = "none";
  if (enlng_tls_backend_active == ENLNG_TLS_BACKEND_OPENSSL)
    bname = "openssl";
  else if (enlng_tls_backend_active == ENLNG_TLS_BACKEND_SCHANNEL)
    bname = "schannel";
  bool has_srv = (enlng_tls_backend_active == ENLNG_TLS_BACKEND_OPENSSL);
  enlng_map_set(m, "available", enlng_make_bool(avail));
  enlng_map_set(m, "backend", enlng_make_string(bname));
  enlng_map_set(m, "client", enlng_make_bool(avail));
  enlng_map_set(m, "server", enlng_make_bool(has_srv));
#endif
  return m;
}

static inline EnlngVal enlng_builtin_tls_connect(EnlngVal host_val,
                                                 EnlngVal port_val,
                                                 EnlngVal opts_val) {
#if defined(__EMSCRIPTEN__)
  (void)host_val;
  (void)port_val;
  (void)opts_val;
  enlng_throw("tls_connect: TLS is not available in the browser version.");
  return enlng_make_null();
#else
  const char *host = enlng_need_text("tls_connect", host_val);
  if (!host[0] || enlng_str_val_len(host_val) != strlen(host))
    enlng_throw("tls_connect: host must be a non-empty hostname or IP.");
  int port = enlng_need_port(port_val);

  const char *sni = NULL;
  bool verify = true;
  const char *ca_file = NULL;
  int64_t timeout_ms = 30000;

  if (opts_val.type != ENLNG_VAL_NULL) {
    if (opts_val.type != ENLNG_VAL_MAP || !opts_val.as.m)
      enlng_throw("tls_connect: options must be a map or null.");
    if (enlng_map_has(opts_val, "sni")) {
      EnlngVal sv = enlng_map_get(opts_val, "sni");
      if (sv.type != ENLNG_VAL_NULL) {
        if (sv.type != ENLNG_VAL_STRING || !sv.as.s || !sv.as.s[0] ||
            enlng_str_val_len(sv) != strlen(sv.as.s)) {
          enlng_throw("tls_connect: options.sni must be non-empty text.");
        }
        sni = sv.as.s;
      }
    }
    if (enlng_map_has(opts_val, "verify")) {
      EnlngVal vv = enlng_map_get(opts_val, "verify");
      if (vv.type != ENLNG_VAL_NULL) {
        if (vv.type != ENLNG_VAL_BOOL)
          enlng_throw("tls_connect: options.verify must be true or false.");
        verify = vv.as.b;
      }
    }
    if (enlng_map_has(opts_val, "ca_file")) {
      EnlngVal cv = enlng_map_get(opts_val, "ca_file");
      if (cv.type != ENLNG_VAL_NULL) {
        if (cv.type != ENLNG_VAL_STRING || !cv.as.s || !cv.as.s[0] ||
            enlng_str_val_len(cv) != strlen(cv.as.s)) {
          enlng_throw("tls_connect: options.ca_file must be non-empty text.");
        }
        ca_file = cv.as.s;
      }
    }
    if (enlng_map_has(opts_val, "timeout_ms")) {
      EnlngVal tv = enlng_map_get(opts_val, "timeout_ms");
      if (tv.type != ENLNG_VAL_NULL) {
        timeout_ms = enlng_need_whole("tls_connect", tv);
        if (timeout_ms < 0)
          enlng_throw("tls_connect: options.timeout_ms must be >= 0.");
      }
    }
  }

  enlng_tls_init_once();
  if (enlng_tls_backend_active == ENLNG_TLS_BACKEND_NONE)
    enlng_throw("tls_connect: no TLS backend (OpenSSL or Schannel) is available.");

  ENLNG_NET_OK();
  int dns_failed = 0;
  enlng_sock_t s = enlng_connect_tcp_host_port(host, port, &dns_failed);
  if (s == ENLNG_BAD_SOCK) {
    char msg[300];
    if (dns_failed)
      snprintf(msg, sizeof(msg), "tls_connect: could not resolve '%s'.", host);
    else
      snprintf(msg, sizeof(msg), "tls_connect: could not connect to '%s' on port %d.",
               host, port);
    enlng_throw(msg);
  }
  if (timeout_ms > 0)
    (void)enlng_sock_set_timeout_ms(s, timeout_ms);

  EnlngTlsObj *obj = (EnlngTlsObj *)calloc(1, sizeof(EnlngTlsObj));
  if (!obj) {
    enlng_sk_close(s);
    enlng_out_of_memory(sizeof(EnlngTlsObj));
  }
  obj->kind = ENLNG_TLS_KIND_CONN;
  obj->backend = enlng_tls_backend_active;
  obj->sock = s;

  if (enlng_tls_backend_active == ENLNG_TLS_BACKEND_OPENSSL) {
    const void *meth = enlng_ossl.TLS_client_method();
    void *ctx = meth ? enlng_ossl.SSL_CTX_new(meth) : NULL;
    if (!ctx) {
      enlng_tls_obj_free(obj);
      enlng_throw("tls_connect: SSL_CTX_new failed.");
    }
    obj->ssl_ctx = ctx;
    if (enlng_ossl.SSL_CTX_ctrl) {
      enlng_ossl.SSL_CTX_ctrl(ctx, ENLNG_OSSL_CTRL_SET_MIN_PROTO,
                              ENLNG_OSSL_TLS1_2_VERSION, NULL);
      enlng_ossl.SSL_CTX_ctrl(ctx, ENLNG_OSSL_CTRL_MODE,
                              ENLNG_OSSL_MODE_AUTO_RETRY, NULL);
    }
    if (verify) {
      if (ca_file) {
        FILE *fca = fopen(ca_file, "rb");
        if (!fca) {
          enlng_tls_obj_free(obj);
          enlng_throw("tls_connect: cannot read ca_file.");
        }
        fclose(fca);
        if (!enlng_ossl.SSL_CTX_load_verify_locations ||
            enlng_ossl.SSL_CTX_load_verify_locations(ctx, ca_file, NULL) != 1) {
          char ebuf[256];
          enlng_tls_ossl_err_msg(ebuf, sizeof(ebuf),
                                 "failed to load ca_file.");
          enlng_tls_obj_free(obj);
          char msg[320];
          snprintf(msg, sizeof(msg), "tls_connect: %s", ebuf);
          enlng_throw(msg);
        }
      } else if (enlng_ossl.SSL_CTX_set_default_verify_paths) {
        (void)enlng_ossl.SSL_CTX_set_default_verify_paths(ctx);
      }
      if (enlng_ossl.SSL_CTX_set_verify)
        enlng_ossl.SSL_CTX_set_verify(ctx, ENLNG_OSSL_VERIFY_PEER, NULL);
    } else if (enlng_ossl.SSL_CTX_set_verify) {
      enlng_ossl.SSL_CTX_set_verify(ctx, ENLNG_OSSL_VERIFY_NONE, NULL);
    }

    void *ssl = enlng_ossl.SSL_new(ctx);
    if (!ssl) {
      enlng_tls_obj_free(obj);
      enlng_throw("tls_connect: SSL_new failed.");
    }
    obj->ssl = ssl;

    if (enlng_ossl.SSL_set_verify) {
      enlng_ossl.SSL_set_verify(
          ssl, verify ? ENLNG_OSSL_VERIFY_PEER : ENLNG_OSSL_VERIFY_NONE, NULL);
    }

    const char *peer_id = sni ? sni : host;
    if (enlng_ossl.SSL_ctrl && (sni != NULL || !enlng_tls_is_ip_literal(host))) {
      enlng_ossl.SSL_ctrl(ssl, ENLNG_OSSL_CTRL_SET_TLSEXT_HOSTNAME,
                          ENLNG_OSSL_TLSEXT_NAMETYPE_HOSTNAME, (void *)peer_id);
    }
    if (verify) {
      int host_ok = 1;
      if (enlng_tls_is_ip_literal(peer_id)) {
        if (enlng_ossl.SSL_get0_param && enlng_ossl.X509_VERIFY_PARAM_set1_ip_asc) {
          void *param = enlng_ossl.SSL_get0_param(ssl);
          host_ok = param ? enlng_ossl.X509_VERIFY_PARAM_set1_ip_asc(param, peer_id) : 0;
        }
      } else if (enlng_ossl.SSL_set1_host) {
        host_ok = enlng_ossl.SSL_set1_host(ssl, peer_id);
      }
      if (host_ok != 1) {
        enlng_tls_obj_free(obj);
        enlng_throw("tls_connect: invalid hostname or IP for verification.");
      }
    }

    if (enlng_ossl.SSL_set_fd(ssl, (int)(intptr_t)s) != 1) {
      enlng_tls_obj_free(obj);
      enlng_throw("tls_connect: SSL_set_fd failed.");
    }

    enlng_wait_begin();
    int rc = enlng_ossl.SSL_connect(ssl);
    enlng_wait_end();
    if (rc != 1) {
      char ebuf[256];
      enlng_tls_ossl_err_msg(ebuf, sizeof(ebuf),
                             "TLS handshake or certificate verification failed.");
      enlng_tls_obj_free(obj);
      char msg[320];
      snprintf(msg, sizeof(msg), "tls_connect: %s", ebuf);
      enlng_throw(msg);
    }

    if (verify) {
      void *cert = NULL;
      if (enlng_ossl.SSL_get1_peer_certificate)
        cert = enlng_ossl.SSL_get1_peer_certificate(ssl);
      else if (enlng_ossl.SSL_get_peer_certificate)
        cert = enlng_ossl.SSL_get_peer_certificate(ssl);
      if (!cert) {
        enlng_tls_obj_free(obj);
        enlng_throw("tls_connect: server presented no certificate.");
      }
      if (enlng_ossl.X509_free)
        enlng_ossl.X509_free(cert);
      if (enlng_ossl.SSL_get_verify_result &&
          enlng_ossl.SSL_get_verify_result(ssl) != 0L) {
        enlng_tls_obj_free(obj);
        enlng_throw("tls_connect: server certificate verification failed.");
      }
    }
  } else {
#if defined(_WIN32)
    if (ca_file) {
      FILE *fca = fopen(ca_file, "rb");
      if (!fca) {
        enlng_tls_obj_free(obj);
        enlng_throw("tls_connect: cannot read ca_file.");
      }
      fclose(fca);
    }
    const char *target = sni ? sni : host;
    char ebuf[256];
    if (enlng_tls_schannel_handshake(obj, target, verify, ebuf, sizeof(ebuf)) !=
        0) {
      enlng_tls_obj_free(obj);
      char msg[320];
      snprintf(msg, sizeof(msg), "tls_connect: %s", ebuf);
      enlng_throw(msg);
    }
#else
    enlng_tls_obj_free(obj);
    enlng_throw("tls_connect: unsupported TLS backend.");
#endif
  }

  int64_t id = enlng_tls_register_obj(obj);
  if (id < 0) {
    enlng_tls_obj_free(obj);
    enlng_out_of_memory(sizeof(EnlngTlsObj));
  }
  return enlng_make_int(id);
#endif
}

static inline EnlngVal enlng_builtin_tls_listen(EnlngVal port_val,
                                                EnlngVal cert_val,
                                                EnlngVal key_val) {
#if defined(__EMSCRIPTEN__)
  (void)port_val;
  (void)cert_val;
  (void)key_val;
  enlng_throw("tls_listen: TLS is not available in the browser version.");
  return enlng_make_null();
#else
  int64_t p = enlng_need_whole("tls_listen", port_val);
  if (p < 0 || p > 65535)
    enlng_throw("tls_listen: port must be a whole number from 0 to 65535.");
  const char *cert_pem = enlng_need_text("tls_listen", cert_val);
  const char *key_pem = enlng_need_text("tls_listen", key_val);
  if (!cert_pem[0] || enlng_str_val_len(cert_val) != strlen(cert_pem))
    enlng_throw("tls_listen: cert_pem must be non-empty text.");
  if (!key_pem[0] || enlng_str_val_len(key_val) != strlen(key_pem))
    enlng_throw("tls_listen: key_pem must be non-empty text.");

  enlng_tls_init_once();
  if (enlng_tls_backend_active != ENLNG_TLS_BACKEND_OPENSSL) {
    enlng_throw(
        "tls_listen: TLS server requires OpenSSL (not available on this backend).");
  }

  char ebuf[256];
  void *ctx =
      enlng_tls_make_server_ssl_ctx(cert_pem, key_pem, ebuf, sizeof(ebuf));
  if (!ctx) {
    char msg[320];
    snprintf(msg, sizeof(msg), "tls_listen: %s", ebuf);
    enlng_throw(msg);
  }

  ENLNG_NET_OK();
  enlng_sock_t s = enlng_sk_socket(AF_INET, SOCK_STREAM, 0);
  if (s == ENLNG_BAD_SOCK) {
    enlng_ossl.SSL_CTX_free(ctx);
    enlng_throw("tls_listen: could not create TCP socket.");
  }
  enlng_sk_reuse(s);
  struct sockaddr_in a;
  memset(&a, 0, sizeof(a));
  a.sin_family = AF_INET;
  a.sin_port = enlng_sk_htons((int)p);
  a.sin_addr.s_addr = INADDR_ANY;
  if (enlng_sk_bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 ||
      enlng_sk_listen(s, 128) != 0) {
    enlng_sk_close(s);
    enlng_ossl.SSL_CTX_free(ctx);
    char msg[200];
    snprintf(msg, sizeof(msg), "tls_listen: could not listen on port %d.",
             (int)p);
    enlng_throw(msg);
  }

  int bound = enlng_tls_query_sock_port(s);
  if (bound <= 0)
    bound = (int)p;

  EnlngTlsObj *obj = (EnlngTlsObj *)calloc(1, sizeof(EnlngTlsObj));
  if (!obj) {
    enlng_sk_close(s);
    enlng_ossl.SSL_CTX_free(ctx);
    enlng_out_of_memory(sizeof(EnlngTlsObj));
  }
  obj->kind = ENLNG_TLS_KIND_SERVER;
  obj->backend = ENLNG_TLS_BACKEND_OPENSSL;
  obj->sock = s;
  obj->bound_port = bound;
  obj->ssl_ctx = ctx;

  int64_t id = enlng_tls_register_obj(obj);
  if (id < 0) {
    enlng_tls_obj_free(obj);
    enlng_out_of_memory(sizeof(EnlngTlsObj));
  }
  return enlng_make_int(id);
#endif
}

static inline EnlngVal enlng_builtin_tls_server_port(EnlngVal srv_val) {
#if defined(__EMSCRIPTEN__)
  (void)srv_val;
  enlng_throw("tls_server_port: TLS is not available in the browser version.");
  return enlng_make_null();
#else
  int64_t id = enlng_need_whole("tls_server_port", srv_val);
  EnlngTlsObj *obj = enlng_tls_acquire_obj(id, ENLNG_TLS_KIND_SERVER);
  if (!obj)
    enlng_throw("tls_server_port: invalid or closed TLS server handle.");
  int port = obj->bound_port;
  enlng_tls_obj_release(obj);
  return enlng_make_int((int64_t)port);
#endif
}

static inline EnlngVal enlng_builtin_tls_accept(EnlngVal srv_val) {
#if defined(__EMSCRIPTEN__)
  (void)srv_val;
  enlng_throw("tls_accept: TLS is not available in the browser version.");
  return enlng_make_null();
#else
  int64_t id = enlng_need_whole("tls_accept", srv_val);
  EnlngTlsObj *srv = enlng_tls_acquire_obj(id, ENLNG_TLS_KIND_SERVER);
  if (!srv)
    enlng_throw("tls_accept: invalid or closed TLS server handle.");

  enlng_wait_begin();
  enlng_sock_t c = enlng_sk_accept(srv->sock);
  enlng_wait_end();
  if (c == ENLNG_BAD_SOCK || srv->closed) {
    if (c != ENLNG_BAD_SOCK)
      enlng_sk_close(c);
    enlng_tls_obj_release(srv);
    enlng_throw("tls_accept: could not accept connection.");
  }

  void *ssl = enlng_ossl.SSL_new(srv->ssl_ctx);
  if (!ssl) {
    enlng_sk_close(c);
    enlng_tls_obj_release(srv);
    enlng_throw("tls_accept: SSL_new failed.");
  }
  if (enlng_ossl.SSL_set_fd(ssl, (int)(intptr_t)c) != 1) {
    enlng_ossl.SSL_free(ssl);
    enlng_sk_close(c);
    enlng_tls_obj_release(srv);
    enlng_throw("tls_accept: SSL_set_fd failed.");
  }

  enlng_wait_begin();
  int rc = enlng_ossl.SSL_accept(ssl);
  enlng_wait_end();
  if (rc != 1) {
    char ebuf[256];
    enlng_tls_ossl_err_msg(ebuf, sizeof(ebuf), "TLS server handshake failed.");
    enlng_ossl.SSL_free(ssl);
    enlng_sk_close(c);
    enlng_tls_obj_release(srv);
    char msg[320];
    snprintf(msg, sizeof(msg), "tls_accept: %s", ebuf);
    enlng_throw(msg);
  }

  EnlngTlsObj *conn = (EnlngTlsObj *)calloc(1, sizeof(EnlngTlsObj));
  if (!conn) {
    enlng_ossl.SSL_free(ssl);
    enlng_sk_close(c);
    enlng_tls_obj_release(srv);
    enlng_out_of_memory(sizeof(EnlngTlsObj));
  }
  conn->kind = ENLNG_TLS_KIND_CONN;
  conn->backend = ENLNG_TLS_BACKEND_OPENSSL;
  conn->sock = c;
  conn->ssl = ssl;

  int64_t cid = enlng_tls_register_obj(conn);
  enlng_tls_obj_release(srv);
  if (cid < 0) {
    enlng_tls_obj_free(conn);
    enlng_out_of_memory(sizeof(EnlngTlsObj));
  }
  return enlng_make_int(cid);
#endif
}

static inline EnlngVal enlng_builtin_tls_send(EnlngVal conn_val,
                                              EnlngVal data_val) {
#if defined(__EMSCRIPTEN__)
  (void)conn_val;
  (void)data_val;
  enlng_throw("tls_send: TLS is not available in the browser version.");
  return enlng_make_null();
#else
  int64_t id = enlng_need_whole("tls_send", conn_val);
  const uint8_t *ptr = NULL;
  size_t len = 0;
  if (data_val.type == ENLNG_VAL_STRING && data_val.as.s) {
    ptr = (const uint8_t *)data_val.as.s;
    len = enlng_str_val_len(data_val);
  } else if (data_val.type == ENLNG_VAL_BYTES && data_val.as.bytes) {
    ptr = data_val.as.bytes->data;
    len = data_val.as.bytes->len;
  } else {
    enlng_throw("tls_send: data must be text or bytes.");
  }

  EnlngTlsObj *obj = enlng_tls_acquire_obj(id, ENLNG_TLS_KIND_CONN);
  if (!obj)
    enlng_throw("tls_send: invalid or closed TLS connection handle.");

  if (len == 0) {
    enlng_tls_obj_release(obj);
    return enlng_make_int(0);
  }

  if (obj->backend == ENLNG_TLS_BACKEND_OPENSSL) {
    size_t off = 0;
    while (off < len) {
      size_t rem = len - off;
      int chunk = rem > 65536u ? 65536 : (int)rem;
      enlng_wait_begin();
      int w = enlng_ossl.SSL_write(obj->ssl, ptr + off, chunk);
      enlng_wait_end();
      if (w <= 0) {
        char ebuf[256];
        enlng_tls_ossl_err_msg(ebuf, sizeof(ebuf),
                               "TLS write failed or connection closed.");
        enlng_tls_obj_release(obj);
        char msg[320];
        snprintf(msg, sizeof(msg), "tls_send: %s", ebuf);
        enlng_throw(msg);
      }
      off += (size_t)w;
    }
  } else {
#if defined(_WIN32)
    char ebuf[256];
    if (enlng_tls_schannel_send(obj, ptr, len, ebuf, sizeof(ebuf)) != 0) {
      enlng_tls_obj_release(obj);
      enlng_throw(ebuf);
    }
#else
    enlng_tls_obj_release(obj);
    enlng_throw("tls_send: unsupported TLS backend.");
#endif
  }

  enlng_tls_obj_release(obj);
  return enlng_make_int((int64_t)len);
#endif
}

static inline EnlngVal enlng_builtin_tls_recv(EnlngVal conn_val,
                                              EnlngVal max_val) {
#if defined(__EMSCRIPTEN__)
  (void)conn_val;
  (void)max_val;
  enlng_throw("tls_recv: TLS is not available in the browser version.");
  return enlng_make_null();
#else
  int64_t id = enlng_need_whole("tls_recv", conn_val);
  int64_t max_b = enlng_need_whole("tls_recv", max_val);
  if (max_b < 1 || (uint64_t)max_b > (uint64_t)ENLNG_BYTES_MAX_CAP)
    enlng_throw("tls_recv: max_bytes must be between 1 and 268435456.");

  EnlngTlsObj *obj = enlng_tls_acquire_obj(id, ENLNG_TLS_KIND_CONN);
  if (!obj)
    enlng_throw("tls_recv: invalid or closed TLS connection handle.");

  size_t cap = (size_t)max_b;
  if (cap > 65536u)
    cap = 65536u;
  uint8_t *tmp = (uint8_t *)malloc(cap);
  if (!tmp) {
    enlng_tls_obj_release(obj);
    enlng_out_of_memory(cap);
  }

  size_t got = 0;
  if (obj->backend == ENLNG_TLS_BACKEND_OPENSSL) {
    enlng_wait_begin();
    int r = enlng_ossl.SSL_read(obj->ssl, tmp, (int)cap);
    enlng_wait_end();
    if (r > 0) {
      got = (size_t)r;
    } else {
      int err = enlng_ossl.SSL_get_error(obj->ssl, r);
      if (r == 0 || err == ENLNG_OSSL_ERR_ZERO_RETURN) {
        got = 0;
      } else {
        char ebuf[256];
        enlng_tls_ossl_err_msg(ebuf, sizeof(ebuf),
                               "TLS read failed or connection error.");
        free(tmp);
        enlng_tls_obj_release(obj);
        char msg[320];
        snprintf(msg, sizeof(msg), "tls_recv: %s", ebuf);
        enlng_throw(msg);
      }
    }
  } else {
#if defined(_WIN32)
    char ebuf[256];
    if (enlng_tls_schannel_recv(obj, tmp, cap, &got, ebuf, sizeof(ebuf)) != 0) {
      free(tmp);
      enlng_tls_obj_release(obj);
      enlng_throw(ebuf);
    }
#else
    free(tmp);
    enlng_tls_obj_release(obj);
    enlng_throw("tls_recv: unsupported TLS backend.");
#endif
  }

  enlng_tls_obj_release(obj);
  EnlngBytes *b = enlng_bytes_create(got);
  if (got > 0)
    memcpy(b->data, tmp, got);
  free(tmp);
  return enlng_make_bytes(b);
#endif
}

static inline EnlngVal enlng_builtin_tls_close(EnlngVal handle_val) {
#if defined(__EMSCRIPTEN__)
  (void)handle_val;
  enlng_throw("tls_close: TLS is not available in the browser version.");
  return enlng_make_null();
#else
  int64_t id = enlng_need_whole("tls_close", handle_val);
  EnlngTlsObj *obj = enlng_tls_detach_obj(id);
  if (!obj)
    return enlng_make_bool(false);

  if (obj->kind == ENLNG_TLS_KIND_CONN) {
    if (obj->backend == ENLNG_TLS_BACKEND_OPENSSL && obj->ssl) {
      enlng_wait_begin();
      (void)enlng_ossl.SSL_shutdown(obj->ssl);
      enlng_wait_end();
    } else {
#if defined(_WIN32)
      if (obj->backend == ENLNG_TLS_BACKEND_SCHANNEL)
        enlng_tls_schannel_shutdown(obj);
#endif
    }
  }
  enlng_tls_sock_shutdown_close(obj->sock);
  obj->sock = ENLNG_BAD_SOCK;
  enlng_tls_obj_release(obj);
  return enlng_make_bool(true);
#endif
}

static inline EnlngVal enlng_builtin_tls_peer_info(EnlngVal conn_val) {
#if defined(__EMSCRIPTEN__)
  (void)conn_val;
  enlng_throw("tls_peer_info: TLS is not available in the browser version.");
  return enlng_make_null();
#else
  int64_t id = enlng_need_whole("tls_peer_info", conn_val);
  EnlngTlsObj *obj = enlng_tls_acquire_obj(id, ENLNG_TLS_KIND_CONN);
  if (!obj)
    enlng_throw("tls_peer_info: invalid or closed TLS connection handle.");

  char proto[64] = "unknown";
  char cipher[128] = "unknown";
  if (obj->backend == ENLNG_TLS_BACKEND_OPENSSL && obj->ssl) {
    const char *pv =
        enlng_ossl.SSL_get_version ? enlng_ossl.SSL_get_version(obj->ssl) : NULL;
    if (pv && pv[0])
      snprintf(proto, sizeof(proto), "%s", pv);
    if (enlng_ossl.SSL_get_current_cipher && enlng_ossl.SSL_CIPHER_get_name) {
      const void *c = enlng_ossl.SSL_get_current_cipher(obj->ssl);
      const char *cn = c ? enlng_ossl.SSL_CIPHER_get_name(c) : NULL;
      if (cn && cn[0])
        snprintf(cipher, sizeof(cipher), "%s", cn);
    }
  } else {
#if defined(_WIN32)
    enlng_tls_schannel_peer_info(obj, proto, sizeof(proto), cipher,
                                 sizeof(cipher));
#endif
  }

  enlng_tls_obj_release(obj);
  EnlngVal m = enlng_make_map(enlng_map_create());
  enlng_map_set(m, "protocol", enlng_make_string(proto));
  enlng_map_set(m, "cipher", enlng_make_string(cipher));
  return m;
#endif
}

static inline EnlngVal enlng_builtin_http_server_start_tls(EnlngVal srv_val,
                                                           EnlngVal port_val,
                                                           EnlngVal cert_val,
                                                           EnlngVal key_val) {
#if defined(__EMSCRIPTEN__)
  (void)srv_val;
  (void)port_val;
  (void)cert_val;
  (void)key_val;
  enlng_throw(
      "http_server_start_tls: HTTPS server is not available in the browser version.");
  return enlng_make_null();
#else
  int64_t p = enlng_need_whole("http_server_start_tls", port_val);
  if (p < 0 || p > 65535)
    enlng_throw(
        "http_server_start_tls: port must be a whole number from 0 to 65535.");
  const char *cert_pem = enlng_need_text("http_server_start_tls", cert_val);
  const char *key_pem = enlng_need_text("http_server_start_tls", key_val);
  if (!cert_pem[0] || enlng_str_val_len(cert_val) != strlen(cert_pem))
    enlng_throw("http_server_start_tls: cert_pem must be non-empty text.");
  if (!key_pem[0] || enlng_str_val_len(key_val) != strlen(key_pem))
    enlng_throw("http_server_start_tls: key_pem must be non-empty text.");

  enlng_tls_init_once();
  if (enlng_tls_backend_active != ENLNG_TLS_BACKEND_OPENSSL) {
    enlng_throw(
        "http_server_start_tls: HTTPS server requires OpenSSL (not available on this backend).");
  }

  char ebuf[256];
  void *ctx =
      enlng_tls_make_server_ssl_ctx(cert_pem, key_pem, ebuf, sizeof(ebuf));
  if (!ctx) {
    char msg[320];
    snprintf(msg, sizeof(msg), "http_server_start_tls: %s", ebuf);
    enlng_throw(msg);
  }

  EnlngTlsHttpServerCtx *sctx =
      (EnlngTlsHttpServerCtx *)calloc(1, sizeof(EnlngTlsHttpServerCtx));
  if (!sctx) {
    enlng_ossl.SSL_CTX_free(ctx);
    enlng_out_of_memory(sizeof(EnlngTlsHttpServerCtx));
  }
  sctx->ssl_ctx = ctx;
  return enlng_http_server_start_custom(srv_val, (int)p, enlng_tls_http_accept,
                                        enlng_tls_http_close_ctx, sctx);
#endif
}

#define ENLNG_TLS_BUILTINS(X)                                                 \
  X(tls_available, 0) X(tls_info, 0) X(tls_connect, 3) X(tls_listen, 3)       \
  X(tls_server_port, 1) X(tls_accept, 1) X(tls_send, 2) X(tls_recv, 2)        \
  X(tls_close, 1) X(tls_peer_info, 1) X(http_server_start_tls, 4)

#endif /* ENLNG_WAVE2_TLS_INC */

/* --- Wave 3 M1 Builtins: Closure Cells, Generators, Typed Errors --- */
static inline EnlngVal enlng_builtin___cell_new(EnlngVal v) {
  enlng_str_mark_shared(v);
  EnlngCell *c = (EnlngCell *)malloc(sizeof(EnlngCell));
  if (!c)
    enlng_out_of_memory(sizeof(EnlngCell));
  enlng_gc_link_bytes(&c->gc, ENLNG_OBJ_CELL, sizeof(EnlngCell));
  c->value = v;
  EnlngVal out;
  out.type = ENLNG_VAL_CELL;
  out.as.cell = c;
  return out;
}

static inline EnlngVal enlng_builtin___cell_get(EnlngVal c) {
  if (c.type == ENLNG_VAL_CELL && c.as.cell)
    return c.as.cell->value;
  return c;
}

static inline EnlngVal enlng_builtin___cell_set(EnlngVal c, EnlngVal v) {
  if (c.type == ENLNG_VAL_CELL && c.as.cell) {
    enlng_str_mark_shared(v);
    c.as.cell->value = v;
    return v;
  }
  return v;
}

static inline EnlngVal enlng_builtin___call_val(EnlngVal fn, EnlngVal args) {
  if (fn.type != ENLNG_VAL_FUNC || !fn.as.fn) {
    enlng_not_a_function("function", fn);
    return enlng_make_null();
  }
  if (!enlng_call_hook) {
    enlng_throw("Cannot call function value without an active execution engine.");
    return enlng_make_null();
  }
  if (args.type == ENLNG_VAL_LIST && args.as.l)
    return enlng_call_hook(fn, args.as.l->count, args.as.l->items);
  return enlng_call_hook(fn, 0, NULL);
}

static inline EnlngVal enlng_builtin___gen_new(EnlngVal step_fn, EnlngVal state) {
  if (step_fn.type != ENLNG_VAL_FUNC)
    enlng_not_a_function("generator step", step_fn);
  enlng_str_mark_shared(state);
  EnlngGen *g = (EnlngGen *)malloc(sizeof(EnlngGen));
  if (!g)
    enlng_out_of_memory(sizeof(EnlngGen));
  enlng_gc_link_bytes(&g->gc, ENLNG_OBJ_GEN, sizeof(EnlngGen));
  g->step_fn = step_fn;
  g->state = state;
  g->done = false;
  EnlngVal out;
  out.type = ENLNG_VAL_GEN;
  out.as.gen = g;
  return out;
}

static inline EnlngVal enlng_builtin_next(EnlngVal g) {
  if (g.type != ENLNG_VAL_GEN || !g.as.gen)
    enlng_throw("'next' needs a generator.");
  EnlngVal out = enlng_make_null();
  if (!enlng_gen_step(g, &out))
    return enlng_make_null();
  return out;
}

static inline EnlngVal enlng_builtin_gen_done(EnlngVal g) {
  if (g.type != ENLNG_VAL_GEN || !g.as.gen)
    return enlng_make_bool(true);
  return enlng_make_bool(g.as.gen->done);
}

static inline EnlngVal enlng_builtin___fail_typed(EnlngVal typ, EnlngVal msg) {
  const char *t = (typ.type == ENLNG_VAL_STRING && typ.as.s && typ.as.s[0])
                      ? typ.as.s
                      : "RuntimeError";
  char mbuf[512];
  const char *m = enlng_val_to_str_buf(msg, mbuf, sizeof(mbuf));
  enlng_throw_typed(t, m);
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin___rethrow(EnlngVal typ, EnlngVal msg) {
  const char *t = (typ.type == ENLNG_VAL_STRING && typ.as.s && typ.as.s[0])
                      ? typ.as.s
                      : "RuntimeError";
  char mbuf[512];
  const char *m = enlng_val_to_str_buf(msg, mbuf, sizeof(mbuf));
  enlng_rethrow_typed(t, m);
  return enlng_make_null();
}

static inline EnlngVal enlng_builtin_error_type(void) {
  return enlng_make_string(enlng_try_stack.eg_type[0] ? enlng_try_stack.eg_type : "RuntimeError");
}

static inline void enlng_throw_val(EnlngVal m) {
  if (m.type == ENLNG_VAL_MAP && m.as.m && m.as.m->is_instance) {
    EnlngVal cv = enlng_map_get_len(m, "__class", 7);
    EnlngVal mv = enlng_map_get_len(m, "message", 7);
    if (mv.type == ENLNG_VAL_NULL)
      mv = enlng_map_get_len(m, "msg", 3);
    char buf[512];
    const char *t = (cv.type == ENLNG_VAL_STRING && cv.as.s && cv.as.s[0])
                        ? cv.as.s
                        : "RuntimeError";
    const char *s = (mv.type != ENLNG_VAL_NULL)
                        ? enlng_val_to_str_buf(mv, buf, sizeof(buf))
                        : t;
    enlng_throw_typed(t, s);
    return;
  }
  char buf[512];
  enlng_throw(enlng_val_to_str_buf(m, buf, sizeof(buf)));
}

#define ENLNG_M1_BUILTINS(X)                                                  \
  X(__cell_new, 1) X(__cell_get, 1) X(__cell_set, 2) X(__call_val, 2)         \
  X(__gen_new, 2) X(next, 1) X(gen_done, 1) X(__oop_reg_op, 3)                \
  X(__fail_typed, 2) X(__rethrow, 2) X(error_type, 0)

/* =====================================================================
 *  M4 Contiguous 32B-Aligned Tensor + Portable SIMD (AVX2 / NEON / Scalar)
 * ===================================================================== */

static inline EnlngVal enlng_make_tensor_val(EnlngTensor *t) {
  EnlngVal v;
  v.type = ENLNG_VAL_TENSOR;
  v.as.t = t;
  return v;
}

static inline EnlngTensor *enlng_tensor_alloc_raw(int dtype, int ndim, const int *shape) {
  if (ndim <= 0 || ndim > ENLNG_TENSOR_MAX_DIMS)
    enlng_throw("Tensor dimensions must be between 1 and 8.");
  size_t total = 1;
  for (int i = 0; i < ndim; i++) {
    if (shape[i] < 0)
      enlng_throw("Tensor shape dimension cannot be negative.");
    if (shape[i] > 0 && total > ((size_t)-1) / (size_t)shape[i])
      enlng_throw("Tensor element count overflows size limits.");
    total *= (size_t)shape[i];
  }
  size_t esz = (dtype == ENLNG_TENSOR_F32) ? sizeof(float) : sizeof(double);
  size_t bytes = total * esz;
  EnlngTensor *t = (EnlngTensor *)calloc(1, sizeof(EnlngTensor));
  if (!t)
    enlng_out_of_memory(sizeof(EnlngTensor));
  t->raw_alloc = calloc(1, bytes + 64u);
  if (!t->raw_alloc) {
    free(t);
    enlng_out_of_memory(bytes + 64u);
  }
  t->data = (void *)(((uintptr_t)t->raw_alloc + 31u) & ~(uintptr_t)31u);
  t->dtype = dtype;
  t->ndim = ndim;
  t->size = total;
  int st = 1;
  for (int i = ndim - 1; i >= 0; i--) {
    t->shape[i] = shape[i];
    t->strides[i] = st;
    st *= (shape[i] > 0 ? shape[i] : 1);
  }
  enlng_gc_link_bytes(&t->gc, ENLNG_OBJ_TENSOR, bytes);
  return t;
}

static inline EnlngTensor *enlng_need_tensor(const char *fn, EnlngVal v) {
  if (v.type == ENLNG_VAL_TENSOR && v.as.t)
    return v.as.t;
  char msg[200];
  snprintf(msg, sizeof(msg), "'%s' needs a tensor, but got %s.", fn, enlng_kind(v));
  enlng_throw(msg);
  return NULL;
}

static inline void enlng_tensor_parse_shape(const char *fn, EnlngVal sv, int *ndim_out, int *shape_out) {
  if (sv.type == ENLNG_VAL_INT) {
    if (sv.as.i < 0) enlng_throw("Tensor dimension cannot be negative.");
    *ndim_out = 1;
    shape_out[0] = (int)sv.as.i;
    return;
  }
  if (sv.type != ENLNG_VAL_LIST || !sv.as.l || sv.as.l->count <= 0 ||
      sv.as.l->count > ENLNG_TENSOR_MAX_DIMS) {
    char msg[200];
    snprintf(msg, sizeof(msg), "'%s' needs a shape list of 1..8 dimensions.", fn);
    enlng_throw(msg);
  }
  *ndim_out = sv.as.l->count;
  for (int i = 0; i < sv.as.l->count; i++) {
    int64_t d = enlng_need_whole(fn, sv.as.l->items[i]);
    if (d < 0 || d > 2147483647LL)
      enlng_throw("Tensor shape dimension is out of range.");
    shape_out[i] = (int)d;
  }
}

/* --- SIMD Kernels (f64 / f32) --- */
static inline void enlng_simd_bin_f64(char op, const double *a, const double *b, double *out, size_t n) {
  size_t i = 0;
#if defined(__AVX2__)
  for (; i + 4 <= n; i += 4) {
    __m256d va = _mm256_loadu_pd(a + i);
    __m256d vb = _mm256_loadu_pd(b + i);
    __m256d vr = (op == '+') ? _mm256_add_pd(va, vb) :
                 (op == '-') ? _mm256_sub_pd(va, vb) :
                 (op == '*') ? _mm256_mul_pd(va, vb) :
                               _mm256_div_pd(va, vb);
    _mm256_storeu_pd(out + i, vr);
  }
#elif defined(__ARM_NEON) && defined(__aarch64__)
  for (; i + 2 <= n; i += 2) {
    float64x2_t va = vld1q_f64(a + i);
    float64x2_t vb = vld1q_f64(b + i);
    float64x2_t vr = (op == '+') ? vaddq_f64(va, vb) :
                     (op == '-') ? vsubq_f64(va, vb) :
                     (op == '*') ? vmulq_f64(va, vb) :
                                   vdivq_f64(va, vb);
    vst1q_f64(out + i, vr);
  }
#endif
  for (; i < n; i++) {
    out[i] = (op == '+') ? (a[i] + b[i]) :
             (op == '-') ? (a[i] - b[i]) :
             (op == '*') ? (a[i] * b[i]) : (a[i] / b[i]);
  }
}

static inline void enlng_simd_bin_f32(char op, const float *a, const float *b, float *out, size_t n) {
  size_t i = 0;
#if defined(__AVX2__)
  for (; i + 8 <= n; i += 8) {
    __m256 va = _mm256_loadu_ps(a + i);
    __m256 vb = _mm256_loadu_ps(b + i);
    __m256 vr = (op == '+') ? _mm256_add_ps(va, vb) :
                (op == '-') ? _mm256_sub_ps(va, vb) :
                (op == '*') ? _mm256_mul_ps(va, vb) :
                              _mm256_div_ps(va, vb);
    _mm256_storeu_ps(out + i, vr);
  }
#elif defined(__ARM_NEON)
  for (; i + 4 <= n; i += 4) {
    float32x4_t va = vld1q_f32(a + i);
    float32x4_t vb = vld1q_f32(b + i);
    float32x4_t vr = (op == '+') ? vaddq_f32(va, vb) :
                     (op == '-') ? vsubq_f32(va, vb) :
                     (op == '*') ? vmulq_f32(va, vb) :
                                   vdivq_f32(va, vb);
    vst1q_f32(out + i, vr);
  }
#endif
  for (; i < n; i++) {
    out[i] = (op == '+') ? (a[i] + b[i]) :
             (op == '-') ? (a[i] - b[i]) :
             (op == '*') ? (a[i] * b[i]) : (a[i] / b[i]);
  }
}

static inline void enlng_simd_scalar_f64(char op, const double *a, double s, double *out, size_t n, bool s_left) {
  size_t i = 0;
#if defined(__AVX2__)
  if (!s_left && (op == '+' || op == '-' || op == '*' || op == '/')) {
    __m256d vs = _mm256_set1_pd(s);
    for (; i + 4 <= n; i += 4) {
      __m256d va = _mm256_loadu_pd(a + i);
      __m256d vr = (op == '+') ? _mm256_add_pd(va, vs) :
                   (op == '-') ? _mm256_sub_pd(va, vs) :
                   (op == '*') ? _mm256_mul_pd(va, vs) :
                                 _mm256_div_pd(va, vs);
      _mm256_storeu_pd(out + i, vr);
    }
  }
#endif
  for (; i < n; i++) {
    double l = s_left ? s : a[i], r = s_left ? a[i] : s;
    out[i] = (op == '+') ? (l + r) : (op == '-') ? (l - r) : (op == '*') ? (l * r) : (l / r);
  }
}

static inline void enlng_simd_scalar_f32(char op, const float *a, float s, float *out, size_t n, bool s_left) {
  size_t i = 0;
#if defined(__AVX2__)
  if (!s_left && (op == '+' || op == '-' || op == '*' || op == '/')) {
    __m256 vs = _mm256_set1_ps(s);
    for (; i + 8 <= n; i += 8) {
      __m256 va = _mm256_loadu_ps(a + i);
      __m256 vr = (op == '+') ? _mm256_add_ps(va, vs) :
                  (op == '-') ? _mm256_sub_ps(va, vs) :
                  (op == '*') ? _mm256_mul_ps(va, vs) :
                                _mm256_div_ps(va, vs);
      _mm256_storeu_ps(out + i, vr);
    }
  }
#elif defined(__ARM_NEON)
  if (!s_left && (op == '+' || op == '-' || op == '*')) {
    float32x4_t vs = vdupq_n_f32(s);
    for (; i + 4 <= n; i += 4) {
      float32x4_t va = vld1q_f32(a + i);
      float32x4_t vr = (op == '+') ? vaddq_f32(va, vs) :
                       (op == '-') ? vsubq_f32(va, vs) : vmulq_f32(va, vs);
      vst1q_f32(out + i, vr);
    }
  }
#endif
  for (; i < n; i++) {
    float l = s_left ? s : a[i], r = s_left ? a[i] : s;
    out[i] = (op == '+') ? (l + r) : (op == '-') ? (l - r) : (op == '*') ? (l * r) : (l / r);
  }
}

static inline double enlng_simd_dot_f64(const double *a, const double *b, size_t n) {
  double acc = 0.0;
  size_t i = 0;
#if defined(__AVX2__)
  __m256d vacc = _mm256_setzero_pd();
  for (; i + 4 <= n; i += 4) {
    __m256d va = _mm256_loadu_pd(a + i);
    __m256d vb = _mm256_loadu_pd(b + i);
    vacc = _mm256_add_pd(vacc, _mm256_mul_pd(va, vb));
  }
  double tmp[4];
  _mm256_storeu_pd(tmp, vacc);
  acc = tmp[0] + tmp[1] + tmp[2] + tmp[3];
#elif defined(__ARM_NEON) && defined(__aarch64__)
  float64x2_t vacc = vdupq_n_f64(0.0);
  for (; i + 2 <= n; i += 2)
    vacc = vaddq_f64(vacc, vmulq_f64(vld1q_f64(a + i), vld1q_f64(b + i)));
  acc = vgetq_lane_f64(vacc, 0) + vgetq_lane_f64(vacc, 1);
#endif
  for (; i < n; i++)
    acc += a[i] * b[i];
  return acc;
}

static inline double enlng_simd_dot_f32(const float *a, const float *b, size_t n) {
  double acc = 0.0;
  size_t i = 0;
#if defined(__AVX2__)
  __m256 vacc = _mm256_setzero_ps();
  for (; i + 8 <= n; i += 8) {
    __m256 va = _mm256_loadu_ps(a + i);
    __m256 vb = _mm256_loadu_ps(b + i);
    vacc = _mm256_add_ps(vacc, _mm256_mul_ps(va, vb));
  }
  float tmp[8];
  _mm256_storeu_ps(tmp, vacc);
  for (int j = 0; j < 8; j++) acc += (double)tmp[j];
#elif defined(__ARM_NEON)
  float32x4_t vacc = vdupq_n_f32(0.0f);
  for (; i + 4 <= n; i += 4)
    vacc = vaddq_f32(vacc, vmulq_f32(vld1q_f32(a + i), vld1q_f32(b + i)));
  float tmp[4];
  vst1q_f32(tmp, vacc);
  for (int j = 0; j < 4; j++) acc += (double)tmp[j];
#endif
  for (; i < n; i++)
    acc += (double)a[i] * (double)b[i];
  return acc;
}

static inline EnlngVal enlng_tensor_bin_op(char op, EnlngVal av, EnlngVal bv) {
  if (av.type == ENLNG_VAL_TENSOR && bv.type == ENLNG_VAL_TENSOR) {
    EnlngTensor *ta = av.as.t, *tb = bv.as.t;
    if (!ta || !tb || ta->dtype != tb->dtype || ta->ndim != tb->ndim || ta->size != tb->size)
      enlng_throw("Tensor shapes and dtypes must match for element-wise operation.");
    for (int d = 0; d < ta->ndim; d++)
      if (ta->shape[d] != tb->shape[d])
        enlng_throw("Tensor shapes must match for element-wise operation.");
    EnlngTensor *out = enlng_tensor_alloc_raw(ta->dtype, ta->ndim, ta->shape);
    if (ta->dtype == ENLNG_TENSOR_F32)
      enlng_simd_bin_f32(op, (const float *)ta->data, (const float *)tb->data, (float *)out->data, ta->size);
    else
      enlng_simd_bin_f64(op, (const double *)ta->data, (const double *)tb->data, (double *)out->data, ta->size);
    return enlng_make_tensor_val(out);
  }
  if (av.type == ENLNG_VAL_TENSOR && enlng_is_num(bv)) {
    EnlngTensor *ta = av.as.t;
    double s = enlng_num_d(bv);
    if (op == '/' && s == 0.0) enlng_throw("Cannot divide tensor by zero.");
    EnlngTensor *out = enlng_tensor_alloc_raw(ta->dtype, ta->ndim, ta->shape);
    if (ta->dtype == ENLNG_TENSOR_F32)
      enlng_simd_scalar_f32(op, (const float *)ta->data, (float)s, (float *)out->data, ta->size, false);
    else
      enlng_simd_scalar_f64(op, (const double *)ta->data, s, (double *)out->data, ta->size, false);
    return enlng_make_tensor_val(out);
  }
  if (bv.type == ENLNG_VAL_TENSOR && enlng_is_num(av)) {
    EnlngTensor *tb = bv.as.t;
    double s = enlng_num_d(av);
    EnlngTensor *out = enlng_tensor_alloc_raw(tb->dtype, tb->ndim, tb->shape);
    if (tb->dtype == ENLNG_TENSOR_F32)
      enlng_simd_scalar_f32(op, (const float *)tb->data, (float)s, (float *)out->data, tb->size, true);
    else
      enlng_simd_scalar_f64(op, (const double *)tb->data, s, (double *)out->data, tb->size, true);
    return enlng_make_tensor_val(out);
  }
  enlng_bad_operands("tensor op", av, bv);
  return enlng_make_null();
}

static inline EnlngVal enlng_tensor_neg_op(EnlngVal v) {
  EnlngTensor *t = enlng_need_tensor("-", v);
  EnlngTensor *out = enlng_tensor_alloc_raw(t->dtype, t->ndim, t->shape);
  if (t->dtype == ENLNG_TENSOR_F32) {
    enlng_simd_scalar_f32('*', (const float *)t->data, -1.0f, (float *)out->data, t->size, false);
  } else {
    enlng_simd_scalar_f64('*', (const double *)t->data, -1.0, (double *)out->data, t->size, false);
  }
  return enlng_make_tensor_val(out);
}

static inline void enlng_tensor_infer_list_shape(EnlngVal v, int depth, int *ndim, int *shape) {
  if (v.type != ENLNG_VAL_LIST || !v.as.l) {
    if (*ndim == 0) *ndim = depth;
    else if (*ndim != depth)
      enlng_throw("Nested list must be rectangular to build a tensor.");
    return;
  }
  if (depth >= ENLNG_TENSOR_MAX_DIMS)
    enlng_throw("Tensor exceeds maximum supported 8 dimensions.");
  int cnt = v.as.l->count;
  if (shape[depth] < 0) shape[depth] = cnt;
  else if (shape[depth] != cnt)
    enlng_throw("Nested list must have uniform row lengths to build a tensor.");
  if (cnt == 0) {
    if (*ndim == 0) *ndim = depth + 1;
    return;
  }
  for (int i = 0; i < cnt; i++)
    enlng_tensor_infer_list_shape(v.as.l->items[i], depth + 1, ndim, shape);
}

static inline void enlng_tensor_fill_from_list(EnlngVal v, int dtype, void *data, size_t *pos) {
  if (v.type != ENLNG_VAL_LIST || !v.as.l) {
    double val = enlng_need_num("tensor", v);
    if (dtype == ENLNG_TENSOR_F32) ((float *)data)[(*pos)++] = (float)val;
    else ((double *)data)[(*pos)++] = val;
    return;
  }
  for (int i = 0; i < v.as.l->count; i++)
    enlng_tensor_fill_from_list(v.as.l->items[i], dtype, data, pos);
}

static inline EnlngVal enlng_tensor_from_data(EnlngVal listv, int dtype) {
  if (listv.type != ENLNG_VAL_LIST || !listv.as.l)
    enlng_throw("'tensor' needs a list or nested list of numbers.");
  int shape[ENLNG_TENSOR_MAX_DIMS];
  for (int i = 0; i < ENLNG_TENSOR_MAX_DIMS; i++) shape[i] = -1;
  int ndim = 0;
  enlng_tensor_infer_list_shape(listv, 0, &ndim, shape);
  if (ndim <= 0) { ndim = 1; shape[0] = 0; }
  EnlngTensor *t = enlng_tensor_alloc_raw(dtype, ndim, shape);
  size_t pos = 0;
  enlng_tensor_fill_from_list(listv, dtype, t->data, &pos);
  return enlng_make_tensor_val(t);
}

static inline EnlngVal enlng_builtin_tensor(EnlngVal listv) {
  return enlng_tensor_from_data(listv, ENLNG_TENSOR_F64);
}
static inline EnlngVal enlng_builtin_tensor_f32(EnlngVal listv) {
  return enlng_tensor_from_data(listv, ENLNG_TENSOR_F32);
}
static inline EnlngVal enlng_builtin_tensor_zeros(EnlngVal sv) {
  int ndim = 0, shape[ENLNG_TENSOR_MAX_DIMS];
  enlng_tensor_parse_shape("tensor_zeros", sv, &ndim, shape);
  return enlng_make_tensor_val(enlng_tensor_alloc_raw(ENLNG_TENSOR_F64, ndim, shape));
}
static inline EnlngVal enlng_builtin_tensor_full(EnlngVal sv, EnlngVal fill) {
  int ndim = 0, shape[ENLNG_TENSOR_MAX_DIMS];
  enlng_tensor_parse_shape("tensor_full", sv, &ndim, shape);
  double val = enlng_need_num("tensor_full", fill);
  EnlngTensor *t = enlng_tensor_alloc_raw(ENLNG_TENSOR_F64, ndim, shape);
  double *d = (double *)t->data;
  for (size_t i = 0; i < t->size; i++) d[i] = val;
  return enlng_make_tensor_val(t);
}
static inline EnlngVal enlng_builtin_tensor_ones(EnlngVal sv) {
  return enlng_builtin_tensor_full(sv, enlng_make_float(1.0));
}
static inline EnlngVal enlng_builtin_tensor_arange(EnlngVal startv, EnlngVal stopv, EnlngVal stepv) {
  double st = enlng_need_num("tensor_arange", startv);
  double sp = enlng_need_num("tensor_arange", stopv);
  double d = (stepv.type == ENLNG_VAL_NULL) ? 1.0 : enlng_need_num("tensor_arange", stepv);
  if (d == 0.0) enlng_throw("'tensor_arange' step cannot be 0.");
  size_t n = 0;
  if ((d > 0.0 && sp > st) || (d < 0.0 && sp < st))
    n = (size_t)ceil((sp - st) / d - 1e-12);
  int shape[1] = {(int)n};
  EnlngTensor *t = enlng_tensor_alloc_raw(ENLNG_TENSOR_F64, 1, shape);
  double *out = (double *)t->data;
  for (size_t i = 0; i < n; i++) out[i] = st + (double)i * d;
  return enlng_make_tensor_val(t);
}
static inline EnlngVal enlng_builtin_tensor_linspace(EnlngVal startv, EnlngVal stopv, EnlngVal nv) {
  double st = enlng_need_num("tensor_linspace", startv);
  double sp = enlng_need_num("tensor_linspace", stopv);
  int64_t n = enlng_need_whole("tensor_linspace", nv);
  if (n < 0) enlng_throw("'tensor_linspace' count cannot be negative.");
  int shape[1] = {(int)n};
  EnlngTensor *t = enlng_tensor_alloc_raw(ENLNG_TENSOR_F64, 1, shape);
  double *out = (double *)t->data;
  if (n == 1) out[0] = st;
  else if (n > 1) {
    double step = (sp - st) / (double)(n - 1);
    for (int64_t i = 0; i < n; i++) out[i] = (i == n - 1) ? sp : st + (double)i * step;
  }
  return enlng_make_tensor_val(t);
}
static inline EnlngVal enlng_builtin_tensor_eye(EnlngVal nv) {
  int64_t n = enlng_need_whole("tensor_eye", nv);
  if (n < 0) enlng_throw("'tensor_eye' size cannot be negative.");
  int shape[2] = {(int)n, (int)n};
  EnlngTensor *t = enlng_tensor_alloc_raw(ENLNG_TENSOR_F64, 2, shape);
  double *out = (double *)t->data;
  for (int64_t i = 0; i < n; i++) out[(size_t)i * (size_t)n + (size_t)i] = 1.0;
  return enlng_make_tensor_val(t);
}
static inline EnlngVal enlng_builtin_tensor_shape(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_shape", tv);
  EnlngList *l = enlng_list_create();
  for (int i = 0; i < t->ndim; i++) enlng_list_push(l, enlng_make_int(t->shape[i]));
  return enlng_make_list(l);
}
static inline EnlngVal enlng_builtin_tensor_ndim(EnlngVal tv) {
  return enlng_make_int(enlng_need_tensor("tensor_ndim", tv)->ndim);
}
static inline EnlngVal enlng_builtin_tensor_size(EnlngVal tv) {
  return enlng_make_int((int64_t)enlng_need_tensor("tensor_size", tv)->size);
}
static inline EnlngVal enlng_builtin_tensor_dtype(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_dtype", tv);
  return enlng_make_string(t->dtype == ENLNG_TENSOR_F32 ? "f32" : "f64");
}
static inline EnlngVal enlng_builtin_tensor_reshape(EnlngVal tv, EnlngVal sv) {
  EnlngTensor *t = enlng_need_tensor("tensor_reshape", tv);
  if (sv.type != ENLNG_VAL_LIST || !sv.as.l || sv.as.l->count <= 0 ||
      sv.as.l->count > ENLNG_TENSOR_MAX_DIMS)
    enlng_throw("'tensor_reshape' needs a shape list of 1..8 dimensions.");
  int shape[ENLNG_TENSOR_MAX_DIMS];
  int nd = sv.as.l->count, neg_at = -1;
  size_t known = 1;
  for (int i = 0; i < nd; i++) {
    int64_t d = enlng_need_whole("tensor_reshape", sv.as.l->items[i]);
    if (d == -1) {
      if (neg_at >= 0) enlng_throw("'tensor_reshape' allows at most one -1 dimension.");
      neg_at = i;
      shape[i] = 0;
    } else if (d < 0) {
      enlng_throw("'tensor_reshape' dimensions must be positive or -1.");
    } else {
      shape[i] = (int)d;
      known *= (size_t)d;
    }
  }
  if (neg_at >= 0) {
    if (known == 0 || (t->size % known) != 0)
      enlng_throw("'tensor_reshape' cannot infer -1 dimension for total element count.");
    shape[neg_at] = (int)(t->size / known);
  }
  size_t total = 1;
  for (int i = 0; i < nd; i++) total *= (size_t)shape[i];
  if (total != t->size)
    enlng_throw("'tensor_reshape' total elements must equal original tensor size.");
  EnlngTensor *out = enlng_tensor_alloc_raw(t->dtype, nd, shape);
  size_t bytes = t->size * (t->dtype == ENLNG_TENSOR_F32 ? sizeof(float) : sizeof(double));
  if (bytes > 0) memcpy(out->data, t->data, bytes);
  return enlng_make_tensor_val(out);
}
static inline EnlngVal enlng_builtin_tensor_transpose(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_transpose", tv);
  if (t->ndim == 1) {
    EnlngTensor *out = enlng_tensor_alloc_raw(t->dtype, 1, t->shape);
    size_t bytes = t->size * (t->dtype == ENLNG_TENSOR_F32 ? sizeof(float) : sizeof(double));
    if (bytes > 0) memcpy(out->data, t->data, bytes);
    return enlng_make_tensor_val(out);
  }
  int nshape[ENLNG_TENSOR_MAX_DIMS];
  for (int d = 0; d < t->ndim; d++) nshape[d] = t->shape[t->ndim - 1 - d];
  EnlngTensor *out = enlng_tensor_alloc_raw(t->dtype, t->ndim, nshape);
  if (t->ndim == 2) {
    int R = t->shape[0], C = t->shape[1];
    if (t->dtype == ENLNG_TENSOR_F32) {
      const float *src = (const float *)t->data; float *dst = (float *)out->data;
      for (int r = 0; r < R; r++) for (int c = 0; c < C; c++) dst[(size_t)c * (size_t)R + (size_t)r] = src[(size_t)r * (size_t)C + (size_t)c];
    } else {
      const double *src = (const double *)t->data; double *dst = (double *)out->data;
      for (int r = 0; r < R; r++) for (int c = 0; c < C; c++) dst[(size_t)c * (size_t)R + (size_t)r] = src[(size_t)r * (size_t)C + (size_t)c];
    }
    return enlng_make_tensor_val(out);
  }
  for (size_t idx = 0; idx < out->size; idx++) {
    size_t rem = idx, src_idx = 0;
    for (int d = 0; d < out->ndim; d++) {
      size_t coord = rem / (size_t)out->strides[d];
      rem %= (size_t)out->strides[d];
      src_idx += coord * (size_t)t->strides[t->ndim - 1 - d];
    }
    if (t->dtype == ENLNG_TENSOR_F32) ((float *)out->data)[idx] = ((const float *)t->data)[src_idx];
    else ((double *)out->data)[idx] = ((const double *)t->data)[src_idx];
  }
  return enlng_make_tensor_val(out);
}
static inline size_t enlng_tensor_flat_index(const char *fn, EnlngTensor *t, EnlngVal idxv) {
  if (idxv.type == ENLNG_VAL_INT) {
    int64_t idx = idxv.as.i;
    if (idx < 0) idx += (int64_t)t->size;
    if (idx < 0 || (size_t)idx >= t->size) enlng_throw("Tensor index out of range.");
    return (size_t)idx;
  }
  if (idxv.type == ENLNG_VAL_LIST && idxv.as.l) {
    if (idxv.as.l->count != t->ndim)
      enlng_throw("Coordinate list length does not match tensor dimensions.");
    size_t flat = 0;
    for (int d = 0; d < t->ndim; d++) {
      int64_t c = enlng_need_whole(fn, idxv.as.l->items[d]);
      if (c < 0) c += t->shape[d];
      if (c < 0 || c >= t->shape[d]) enlng_throw("Tensor coordinate index out of range.");
      flat += (size_t)c * (size_t)t->strides[d];
    }
    return flat;
  }
  enlng_throw("Tensor index must be a whole number or list of coordinates.");
  return 0;
}
static inline EnlngVal enlng_builtin_tensor_get(EnlngVal tv, EnlngVal idxv) {
  EnlngTensor *t = enlng_need_tensor("tensor_get", tv);
  size_t flat = enlng_tensor_flat_index("tensor_get", t, idxv);
  double val = (t->dtype == ENLNG_TENSOR_F32) ? (double)((const float *)t->data)[flat]
                                              : ((const double *)t->data)[flat];
  return enlng_make_float(val);
}
static inline EnlngVal enlng_builtin_tensor_set(EnlngVal tv, EnlngVal idxv, EnlngVal val) {
  EnlngTensor *t = enlng_need_tensor("tensor_set", tv);
  if (t->frozen) enlng_frozen_refuse();
  size_t flat = enlng_tensor_flat_index("tensor_set", t, idxv);
  double dv = enlng_need_num("tensor_set", val);
  if (t->dtype == ENLNG_TENSOR_F32) ((float *)t->data)[flat] = (float)dv;
  else ((double *)t->data)[flat] = dv;
  return val;
}
static inline EnlngVal enlng_tensor_to_list_rec(const EnlngTensor *t, int dim, size_t offset) {
  EnlngList *l = enlng_list_create();
  if (dim == t->ndim - 1) {
    for (int i = 0; i < t->shape[dim]; i++) {
      double v = (t->dtype == ENLNG_TENSOR_F32)
                     ? (double)((const float *)t->data)[offset + (size_t)i]
                     : ((const double *)t->data)[offset + (size_t)i];
      enlng_list_push(l, enlng_make_float(v));
    }
  } else {
    for (int i = 0; i < t->shape[dim]; i++)
      enlng_list_push(l, enlng_tensor_to_list_rec(t, dim + 1, offset + (size_t)i * (size_t)t->strides[dim]));
  }
  return enlng_make_list(l);
}
static inline EnlngVal enlng_builtin_tensor_to_list(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_to_list", tv);
  if (t->size == 0) return enlng_make_list(enlng_list_create());
  return enlng_tensor_to_list_rec(t, 0, 0);
}
static inline EnlngVal enlng_builtin_tensor_add(EnlngVal a, EnlngVal b) { return enlng_tensor_bin_op('+', a, b); }
static inline EnlngVal enlng_builtin_tensor_sub(EnlngVal a, EnlngVal b) { return enlng_tensor_bin_op('-', a, b); }
static inline EnlngVal enlng_builtin_tensor_mul(EnlngVal a, EnlngVal b) { return enlng_tensor_bin_op('*', a, b); }
static inline EnlngVal enlng_builtin_tensor_div(EnlngVal a, EnlngVal b) { return enlng_tensor_bin_op('/', a, b); }
static inline EnlngVal enlng_builtin_tensor_scale(EnlngVal a, EnlngVal s) { return enlng_tensor_bin_op('*', a, s); }
static inline EnlngVal enlng_builtin_tensor_dot(EnlngVal av, EnlngVal bv) {
  EnlngTensor *ta = enlng_need_tensor("tensor_dot", av);
  EnlngTensor *tb = enlng_need_tensor("tensor_dot", bv);
  if (ta->dtype != tb->dtype || ta->size != tb->size)
    enlng_throw("'tensor_dot' requires tensors with matching dtype and equal size.");
  double r = (ta->dtype == ENLNG_TENSOR_F32)
                 ? enlng_simd_dot_f32((const float *)ta->data, (const float *)tb->data, ta->size)
                 : enlng_simd_dot_f64((const double *)ta->data, (const double *)tb->data, ta->size);
  return enlng_make_float(r);
}
static inline EnlngVal enlng_builtin_tensor_matmul(EnlngVal av, EnlngVal bv) {
  EnlngTensor *ta = enlng_need_tensor("tensor_matmul", av);
  EnlngTensor *tb = enlng_need_tensor("tensor_matmul", bv);
  if (ta->dtype != tb->dtype)
    enlng_throw("'tensor_matmul' requires matching dtypes.");
  if (ta->ndim == 1 && tb->ndim == 1)
    return enlng_builtin_tensor_dot(av, bv);
  if (ta->ndim == 2 && tb->ndim == 1) {
    int M = ta->shape[0], K = ta->shape[1];
    if (K != tb->shape[0]) enlng_throw("'tensor_matmul' inner dimensions do not match.");
    int oshape[1] = {M};
    EnlngTensor *out = enlng_tensor_alloc_raw(ta->dtype, 1, oshape);
    for (int i = 0; i < M; i++) {
      if (ta->dtype == ENLNG_TENSOR_F32)
        ((float *)out->data)[i] = (float)enlng_simd_dot_f32((const float *)ta->data + (size_t)i * (size_t)K, (const float *)tb->data, (size_t)K);
      else
        ((double *)out->data)[i] = enlng_simd_dot_f64((const double *)ta->data + (size_t)i * (size_t)K, (const double *)tb->data, (size_t)K);
    }
    return enlng_make_tensor_val(out);
  }
  if (ta->ndim != 2 || tb->ndim != 2 || ta->shape[1] != tb->shape[0])
    enlng_throw("'tensor_matmul' requires compatible 2D shapes [M,K] and [K,N].");
  int M = ta->shape[0], K = ta->shape[1], N = tb->shape[1];
  int oshape[2] = {M, N};
  EnlngTensor *out = enlng_tensor_alloc_raw(ta->dtype, 2, oshape);
  if (ta->dtype == ENLNG_TENSOR_F32) {
    const float *A = (const float *)ta->data, *B = (const float *)tb->data;
    float *C = (float *)out->data;
    for (int i = 0; i < M; i++) {
      for (int k = 0; k < K; k++) {
        float aik = A[(size_t)i * (size_t)K + (size_t)k];
        const float *bk = B + (size_t)k * (size_t)N;
        float *ci = C + (size_t)i * (size_t)N;
        int j = 0;
#if defined(__AVX2__)
        __m256 va = _mm256_set1_ps(aik);
        for (; j + 8 <= N; j += 8) {
          __m256 vc = _mm256_loadu_ps(ci + j);
          __m256 vb = _mm256_loadu_ps(bk + j);
          _mm256_storeu_ps(ci + j, _mm256_add_ps(vc, _mm256_mul_ps(va, vb)));
        }
#endif
        for (; j < N; j++) ci[j] += aik * bk[j];
      }
    }
  } else {
    const double *A = (const double *)ta->data, *B = (const double *)tb->data;
    double *C = (double *)out->data;
    for (int i = 0; i < M; i++) {
      for (int k = 0; k < K; k++) {
        double aik = A[(size_t)i * (size_t)K + (size_t)k];
        const double *bk = B + (size_t)k * (size_t)N;
        double *ci = C + (size_t)i * (size_t)N;
        int j = 0;
#if defined(__AVX2__)
        __m256d va = _mm256_set1_pd(aik);
        for (; j + 4 <= N; j += 4) {
          __m256d vc = _mm256_loadu_pd(ci + j);
          __m256d vb = _mm256_loadu_pd(bk + j);
          _mm256_storeu_pd(ci + j, _mm256_add_pd(vc, _mm256_mul_pd(va, vb)));
        }
#elif defined(__ARM_NEON) && defined(__aarch64__)
        float64x2_t va = vdupq_n_f64(aik);
        for (; j + 2 <= N; j += 2) {
          float64x2_t vc = vld1q_f64(ci + j);
          float64x2_t vb = vld1q_f64(bk + j);
          vst1q_f64(ci + j, vaddq_f64(vc, vmulq_f64(va, vb)));
        }
#endif
        for (; j < N; j++) ci[j] += aik * bk[j];
      }
    }
  }
  return enlng_make_tensor_val(out);
}
static inline EnlngVal enlng_builtin_tensor_sum(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_sum", tv);
  double acc = 0.0;
  size_t i = 0;
  if (t->dtype == ENLNG_TENSOR_F32) {
    const float *d = (const float *)t->data;
    for (; i < t->size; i++) acc += (double)d[i];
  } else {
    const double *d = (const double *)t->data;
#if defined(__AVX2__)
    __m256d va = _mm256_setzero_pd();
    for (; i + 4 <= t->size; i += 4) va = _mm256_add_pd(va, _mm256_loadu_pd(d + i));
    double tmp[4]; _mm256_storeu_pd(tmp, va); acc = tmp[0] + tmp[1] + tmp[2] + tmp[3];
#endif
    for (; i < t->size; i++) acc += d[i];
  }
  return enlng_make_float(acc);
}
static inline EnlngVal enlng_builtin_tensor_mean(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_mean", tv);
  if (t->size == 0) enlng_throw("'tensor_mean' requires a non-empty tensor.");
  EnlngVal s = enlng_builtin_tensor_sum(tv);
  return enlng_make_float(s.as.f / (double)t->size);
}
static inline EnlngVal enlng_builtin_tensor_min(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_min", tv);
  if (t->size == 0) enlng_throw("'tensor_min' requires a non-empty tensor.");
  double m = (t->dtype == ENLNG_TENSOR_F32) ? (double)((const float *)t->data)[0] : ((const double *)t->data)[0];
  for (size_t i = 1; i < t->size; i++) {
    double v = (t->dtype == ENLNG_TENSOR_F32) ? (double)((const float *)t->data)[i] : ((const double *)t->data)[i];
    if (v < m) m = v;
  }
  return enlng_make_float(m);
}
static inline EnlngVal enlng_builtin_tensor_max(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_max", tv);
  if (t->size == 0) enlng_throw("'tensor_max' requires a non-empty tensor.");
  double m = (t->dtype == ENLNG_TENSOR_F32) ? (double)((const float *)t->data)[0] : ((const double *)t->data)[0];
  for (size_t i = 1; i < t->size; i++) {
    double v = (t->dtype == ENLNG_TENSOR_F32) ? (double)((const float *)t->data)[i] : ((const double *)t->data)[i];
    if (v > m) m = v;
  }
  return enlng_make_float(m);
}
static inline EnlngVal enlng_builtin_tensor_relu(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_relu", tv);
  EnlngTensor *out = enlng_tensor_alloc_raw(t->dtype, t->ndim, t->shape);
  size_t i = 0;
  if (t->dtype == ENLNG_TENSOR_F32) {
    const float *a = (const float *)t->data; float *d = (float *)out->data;
#if defined(__AVX2__)
    __m256 z = _mm256_setzero_ps();
    for (; i + 8 <= t->size; i += 8) _mm256_storeu_ps(d + i, _mm256_max_ps(_mm256_loadu_ps(a + i), z));
#endif
    for (; i < t->size; i++) d[i] = a[i] > 0.0f ? a[i] : 0.0f;
  } else {
    const double *a = (const double *)t->data; double *d = (double *)out->data;
#if defined(__AVX2__)
    __m256d z = _mm256_setzero_pd();
    for (; i + 4 <= t->size; i += 4) _mm256_storeu_pd(d + i, _mm256_max_pd(_mm256_loadu_pd(a + i), z));
#endif
    for (; i < t->size; i++) d[i] = a[i] > 0.0 ? a[i] : 0.0;
  }
  return enlng_make_tensor_val(out);
}
static inline EnlngVal enlng_builtin_tensor_softmax(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_softmax", tv);
  if (t->size == 0 || t->ndim < 1)
    enlng_throw("'tensor_softmax' needs a non-empty tensor.");
  int last = t->shape[t->ndim - 1];
  if (last <= 0)
    enlng_throw("'tensor_softmax' needs a positive last dimension.");
  size_t rows = t->size / (size_t)last;
  EnlngTensor *out = enlng_tensor_alloc_raw(t->dtype, t->ndim, t->shape);
  if (t->dtype == ENLNG_TENSOR_F32) {
    const float *a = (const float *)t->data;
    float *d = (float *)out->data;
    for (size_t r = 0; r < rows; r++) {
      size_t base = r * (size_t)last;
      double max_v = (double)a[base];
      for (int j = 1; j < last; j++) {
        double v = (double)a[base + (size_t)j];
        if (v > max_v)
          max_v = v;
      }
      double sum = 0.0;
      for (int j = 0; j < last; j++) {
        double e = exp((double)a[base + (size_t)j] - max_v);
        d[base + (size_t)j] = (float)e;
        sum += e;
      }
      double inv = (sum > 0.0) ? (1.0 / sum) : 0.0;
      for (int j = 0; j < last; j++)
        d[base + (size_t)j] = (float)((double)d[base + (size_t)j] * inv);
    }
  } else {
    const double *a = (const double *)t->data;
    double *d = (double *)out->data;
    for (size_t r = 0; r < rows; r++) {
      size_t base = r * (size_t)last;
      double max_v = a[base];
      for (int j = 1; j < last; j++) {
        if (a[base + (size_t)j] > max_v)
          max_v = a[base + (size_t)j];
      }
      double sum = 0.0;
      for (int j = 0; j < last; j++) {
        double e = exp(a[base + (size_t)j] - max_v);
        d[base + (size_t)j] = e;
        sum += e;
      }
      double inv = (sum > 0.0) ? (1.0 / sum) : 0.0;
      for (int j = 0; j < last; j++)
        d[base + (size_t)j] *= inv;
    }
  }
  return enlng_make_tensor_val(out);
}
static inline EnlngVal enlng_builtin_tensor_norm(EnlngVal tv) {
  EnlngTensor *t = enlng_need_tensor("tensor_norm", tv);
  double sq = (t->dtype == ENLNG_TENSOR_F32)
                  ? enlng_simd_dot_f32((const float *)t->data, (const float *)t->data, t->size)
                  : enlng_simd_dot_f64((const double *)t->data, (const double *)t->data, t->size);
  return enlng_make_float(sqrt(sq));
}
static inline EnlngVal enlng_builtin_tensor_simd_backend(void) {
#if defined(__AVX2__)
  return enlng_make_string("avx2");
#elif defined(__ARM_NEON)
  return enlng_make_string("neon");
#else
  return enlng_make_string("scalar");
#endif
}

#define ENLNG_M4_BUILTINS(X)                                                  \
  X(tensor, 1) X(tensor_f32, 1) X(tensor_zeros, 1) X(tensor_ones, 1)          \
  X(tensor_full, 2) X(tensor_arange, 3) X(tensor_linspace, 3)                 \
  X(tensor_eye, 1) X(tensor_shape, 1) X(tensor_ndim, 1) X(tensor_size, 1)     \
  X(tensor_dtype, 1) X(tensor_reshape, 2) X(tensor_transpose, 1)              \
  X(tensor_get, 2) X(tensor_set, 3) X(tensor_to_list, 1)                      \
  X(tensor_add, 2) X(tensor_sub, 2) X(tensor_mul, 2) X(tensor_div, 2)         \
  X(tensor_scale, 2) X(tensor_dot, 2) X(tensor_matmul, 2)                     \
  X(tensor_sum, 1) X(tensor_mean, 1) X(tensor_min, 1) X(tensor_max, 1)        \
  X(tensor_relu, 1) X(tensor_softmax, 1) X(tensor_norm, 1) X(tensor_simd_backend, 0)

#define ENLNG_MORE_BUILTINS3(X)                                               \
  X(power, 2) X(test_result, 3) X(stop_program, 0) X(take_part, 3)            \
  X(pairs_of, 1) X(is_kind, 2) X(read_bytes, 1) X(write_data, 2)              \
  X(bytes_new, 1) X(bytes_from_text, 1) X(bytes_to_text, 1) X(bytes_len, 1)   \
  X(bytes_get, 2) X(bytes_set, 3) X(bytes_slice, 3) X(bytes_concat, 2)        \
  X(bytes_read_file, 1) X(bytes_write_file, 2) X(bytes_to_hex, 1)             \
  X(bytes_from_hex, 1) X(bytes_to_base64, 1) X(bytes_from_base64, 1)          \
  X(random_bytes, 1) X(hmac_sha256, 2) X(pbkdf2_sha256, 4) X(secure_equal, 2) \
  X(crc32, 1)                                                                 \
  X(sha512, 1) X(blake2b, 3)                                                  \
  X(aes256_gcm_encrypt, 4) X(aes256_gcm_decrypt, 4)                           \
  X(chacha20_poly1305_encrypt, 4) X(chacha20_poly1305_decrypt, 4)             \
  X(x25519_keypair, 0) X(x25519_shared, 2)                                    \
  X(ed25519_keypair, 0) X(ed25519_sign, 2) X(ed25519_verify, 3)               \
  X(argon2id, 6)                                                              \
  X(deflate_compress, 1) X(deflate_decompress, 1)                             \
  X(gzip_compress, 1) X(gzip_decompress, 1)                                   \
  X(zip_create, 2) X(zip_list, 1) X(zip_read, 2)                              \
  X(parse_toml, 1) X(to_toml, 1) X(parse_yaml, 1)                             \
  X(on_signal, 2) X(poll_signals, 0)                                          \
  X(tty_is_terminal, 0) X(tty_size, 0) X(tty_raw_begin, 0)                    \
  X(tty_raw_end, 0) X(tty_read_key, 1)                                        \
  ENLNG_FFI_V2_BUILTINS(X)                                                    \
  X(net_listen, 1) X(net_accept, 1) X(net_connect, 2) X(net_send, 2)          \
  X(net_receive, 1) X(net_close, 1) X(net_set_timeout, 2) X(net_poll, 2)      \
  X(udp_open, 1) X(udp_send, 4) X(udp_recv, 2) X(udp_close, 1)                \
  X(http_request, 5) X(serve, 2) X(run_together, 1)                           \
  ENLNG_CONCURRENCY_BUILTINS(X)                                               \
  ENLNG_REACTOR_BUILTINS(X)                                                   \
  ENLNG_HTTP_WS_BUILTINS(X)                                                   \
  ENLNG_TLS_BUILTINS(X)                                                       \
  ENLNG_M1_BUILTINS(X)                                                        \
  ENLNG_M4_BUILTINS(X)

#define ENLNG_MORE_BUILTINS2(X)                                               \
  X(random_seed, 1) X(random_float, 0) X(upper, 1) X(lower, 1) X(trim, 1)     \
  X(starts_with, 2) X(ends_with, 2) X(index_of, 2) X(replace, 3)              \
  X(pad_left, 3) X(pad_right, 3) X(is_digit, 1) X(is_letter, 1)               \
  X(is_space, 1) X(copy, 1) X(deep_copy, 1) X(sorted, 1) X(get, 3)            \
  X(sin, 1) X(cos, 1) X(tan, 1) X(asin, 1) X(acos, 1) X(atan, 1)              \
  X(sinh, 1) X(cosh, 1) X(tanh, 1) X(exp, 1) X(log, 1) X(log10, 1)            \
  X(log2, 1) X(cbrt, 1) X(degrees, 1) X(radians, 1) X(atan2, 2)               \
  X(hypot, 2) X(trunc, 1) X(sign, 1) X(is_nan, 1) X(round_to, 2)              \
  X(clamp, 3) X(gcd, 2) X(lcm, 2) X(bit_and, 2) X(bit_or, 2)                  \
  X(bit_xor, 2) X(bit_not, 1) X(shift_left, 2) X(shift_right, 2)              \
  X(sha256, 1) X(hex_encode, 1) X(base64_encode, 1) X(base64_decode, 1)       \
  X(uuid, 0) X(path_join, 2) X(path_basename, 1) X(path_dirname, 1)           \
  X(path_extension, 1) X(current_folder, 0) X(os_name, 0) X(file_size, 1)     \
  X(parse_csv, 1) X(to_csv, 1) X(read_line, 0) X(read_all_input, 0)           \
  ENLNG_MORE_BUILTINS3(X)

#define ENLNG_MORE_BUILTINS(X)                                                \
  X(to_json, 1) X(to_json_pretty, 1) X(from_json, 1) X(regex_match, 2)        \
  X(regex_find, 2) X(regex_find_all, 2) X(regex_groups, 2)                    \
  X(regex_replace, 3) X(regex_split, 2) X(format_time, 2) X(date_parts, 1)    \
  X(make_time, 1) X(is_folder, 1) X(list_folder, 1) X(make_folder, 1)         \
  X(delete_file, 1) X(rename_file, 2) X(run_command, 1) X(exec_process, 2)    \
  X(http_get, 1) X(http_post, 2) ENLNG_MORE_BUILTINS2(X)

/* --- The table of built-ins ---------------------------------------------
   One row per built-in: its name and how many inputs it takes. The
   interpreter, the C generator and function values all read this table, so
   a built-in is added in one place. */
#define ENLNG_BUILTINS(X)                                                     \
  X(sqrt, 1) X(pow, 2) X(abs, 1) X(floor, 1) X(ceil, 1) X(round, 1)           \
  X(min, 2) X(max, 2) X(random_number, 2) X(read_file, 1) X(write_file, 2)    \
  X(append_file, 2) X(file_exists, 1) X(time_now, 0) X(sleep, 1)              \
  X(append, 2) X(pop, 1) X(keys, 1) X(values, 1) X(has_key, 2) X(len, 1)      \
  X(split, 2) X(join, 2) X(contains, 2) X(string_add, 3)                      \
  X(string_insert, 3) X(string_remove_at, 2) X(string_remove, 2)              \
  X(string_set_at, 3) X(string_replace, 3) X(slc, 3) X(to_number, 1)          \
  X(to_text, 1) X(arguments, 0) X(env, 1) X(type_of, 1) X(char_code, 1)       \
  X(char_of, 1) X(unique, 1) X(remove_key, 2) X(insert_at, 3)                 \
  X(remove_at, 2) X(time_ms, 0) X(check, 2) X(error_trace, 0) ENLNG_MORE_BUILTINS(X)

#define ENLNG_BI_ARITY(nm, n)                                                 \
  if (strcmp(name, #nm) == 0)                                                 \
    return n;
/* Inputs a built-in takes, or -1 when no built-in has this name. */
static inline int enlng_builtin_arity(const char *name) {
  ENLNG_BUILTINS(ENLNG_BI_ARITY)
  return -1;
}

#define ENLNG_BI_ARGS0
#define ENLNG_BI_ARGS1 a[0]
#define ENLNG_BI_ARGS2 a[0], a[1]
#define ENLNG_BI_ARGS3 a[0], a[1], a[2]
#define ENLNG_BI_ARGS4 a[0], a[1], a[2], a[3]
#define ENLNG_BI_ARGS5 a[0], a[1], a[2], a[3], a[4]
#define ENLNG_BI_ARGS6 a[0], a[1], a[2], a[3], a[4], a[5]
#define ENLNG_BI_CALL(nm, n)                                                  \
  if (strcmp(name, #nm) == 0)                                                 \
    return enlng_builtin_##nm(ENLNG_BI_ARGS##n);
/* Runs a built-in; the caller has checked the number of inputs. */
static inline EnlngVal enlng_call_builtin(const char *name, EnlngVal *a) {
  (void)a;
  ENLNG_BUILTINS(ENLNG_BI_CALL)
  return enlng_make_null();
}

/* A built-in held in a value, such as f after remember f as sqrt. */
static inline EnlngVal enlng_call_builtin_value(const char *name, int argc, EnlngVal *a) {
  int need = enlng_builtin_arity(name);
  if (argc != need)
    enlng_wrong_arity(name, need, argc);
  return enlng_call_builtin(name, a);
}

#endif /* ENLNG_RUNTIME_H */
