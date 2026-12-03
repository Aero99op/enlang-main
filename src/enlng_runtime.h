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
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef _WIN32

#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#ifndef __EMSCRIPTEN__
#ifdef __linux__
#include <sys/syscall.h>
#endif
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <sys/wait.h>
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
enum { ENLNG_OBJ_STRING = 1, ENLNG_OBJ_LIST, ENLNG_OBJ_MAP, ENLNG_OBJ_FUNC, ENLNG_OBJ_BYTES };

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

static inline void enlng_gc_link(EnlngObj *o, int kind) {
  o->magic = ENLNG_GC_MAGIC;
  o->kind = (unsigned char)kind;
  o->mark = 0;
  o->next = enlng_gc_all;
  enlng_gc_all = o;
  enlng_gc_count++;
  enlng_gc_new++;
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
  ENLNG_VAL_BYTES /* a compact GC-managed binary byte buffer */
} EnlngValType;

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
  } as;
};

#ifndef ENLNG_FFI_TYPES_DEFINED
#define ENLNG_FFI_TYPES_DEFINED
typedef enum {
  ENLNG_FFI_VOID = 0,
  ENLNG_FFI_I64  = 1,
  ENLNG_FFI_I32  = 2,
  ENLNG_FFI_F64  = 3,
  ENLNG_FFI_CSTR = 4,
  ENLNG_FFI_PTR  = 5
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

/* A new text of len bytes; the caller fills it (it is ended with '\0' here) */
typedef struct EnlngStrHdr {
  EnlngObj gc;
  uint32_t len;
  uint32_t cap;
  uint8_t shared;
} EnlngStrHdr;

static inline EnlngStrHdr *enlng_str_hdr(const char *s) {
  if (!s)
    return NULL;
  EnlngStrHdr *h = ((EnlngStrHdr *)s) - 1;
  return (h->gc.magic == ENLNG_GC_MAGIC && h->gc.kind == ENLNG_OBJ_STRING) ? h : NULL;
}

static inline size_t enlng_str_len(const char *s) {
  if (!s)
    return 0;
  EnlngStrHdr *h = enlng_str_hdr(s);
  return h ? (size_t)h->len : strlen(s);
}

static inline void enlng_str_mark_shared(EnlngVal v) {
  if (v.type == ENLNG_VAL_STRING && v.as.s) {
    EnlngStrHdr *h = enlng_str_hdr(v.as.s);
    if (h)
      h->shared = 1;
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
  enlng_gc_link(&h->gc, ENLNG_OBJ_STRING);
  h->len = (uint32_t)len;
  h->cap = (uint32_t)cap;
  h->shared = 0;
  enlng_gc_bytes_new += cap + 1;
  val.as.s = (char *)(h + 1);
  val.as.s[len] = '\0';
  return val;
}

static inline EnlngVal enlng_alloc_string(size_t len) {
  return enlng_alloc_string_cap(len, len);
}

static inline EnlngVal enlng_make_string_len(const char *s, size_t len) {
  EnlngVal val = enlng_alloc_string_cap(len, len);
  if (s && len > 0)
    memcpy(val.as.s, s, len);
  return val;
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

static inline void enlng_throw(const char *msg);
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
  enlng_gc_link(&b->gc, ENLNG_OBJ_BYTES);
  enlng_gc_bytes_new += b->cap;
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
} enlng_try_stack;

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

static inline void enlng_throw(const char *msg) {
  if (!msg)
    msg = "error";
  bool is_rethrow = (msg >= enlng_try_stack.eg_msg &&
                     msg < enlng_try_stack.eg_msg + sizeof(enlng_try_stack.eg_msg));
  if (!is_rethrow || enlng_last_trace[0] == '\0') {
    if (enlng_trace_stack.depth > 0)
      enlng_trace_format(enlng_last_trace, sizeof(enlng_last_trace));
    else if (!is_rethrow)
      enlng_last_trace[0] = '\0';
  }
  if (enlng_try_stack.eg_depth > 0) {
    if (!is_rethrow) {
      snprintf(enlng_try_stack.eg_msg, sizeof(enlng_try_stack.eg_msg), "%s", msg);
    }
    longjmp(enlng_try_stack.eg_jb[enlng_try_stack.eg_depth - 1], 1);
  }
  fflush(stdout);
  fprintf(stderr,
          "\n-- Enlang RuntimeError --------------------------------------------------\n"
          "What: %s\n",
          msg);
  if (enlng_last_trace[0] != '\0')
    fprintf(stderr, "Trace:\n%s", enlng_last_trace);
  fprintf(stderr,
          "------------------------------------------------------------------------\n\n");
  exit(1);
}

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

static inline EnlngVal enlng_map_get_len(EnlngVal v, const char *key, size_t klen) {
  if (v.type != ENLNG_VAL_MAP || !v.as.m || !key)
    return enlng_make_null();
  EnlngMap *m = v.as.m;
  uint32_t h = enlng_hash_str_len(key, klen);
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

static inline EnlngVal enlng_map_get(EnlngVal v, const char *key) {
  return key ? enlng_map_get_len(v, key, strlen(key)) : enlng_make_null();
}

static inline void enlng_map_set_len(EnlngVal v, const char *key, size_t klen, EnlngVal item) {
  if (v.type != ENLNG_VAL_MAP || !v.as.m || !key)
    return;
  ENLNG_NOT_FROZEN(v);
  enlng_str_mark_shared(item);
  EnlngMap *m = v.as.m;
  if ((m->used + 1) * 4 > m->capacity * 3) {
    int ncap = (m->count * 2 >= m->capacity) ? m->capacity * 2 : m->capacity;
    enlng_map_rehash(m, ncap);
  }
  uint32_t h = enlng_hash_str_len(key, klen);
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

static inline void enlng_map_set(EnlngVal v, const char *key, EnlngVal item) {
  if (key)
    enlng_map_set_len(v, key, strlen(key), item);
}

static inline bool enlng_map_has_len(EnlngVal v, const char *key, size_t klen) {
  if (v.type != ENLNG_VAL_MAP || !v.as.m || !key)
    return false;
  EnlngMap *m = v.as.m;
  uint32_t h = enlng_hash_str_len(key, klen);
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

static inline bool enlng_map_has(EnlngVal v, const char *key) {
  return key ? enlng_map_has_len(v, key, strlen(key)) : false;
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
  return v;
}

/* `for each k in m`: a map is walked by its keys, a list or text item by item */
static inline EnlngVal enlng_builtin_split(EnlngVal str, EnlngVal sep);
static inline EnlngVal enlng_each_source(EnlngVal v) {
  if (v.type == ENLNG_VAL_MAP)
    return enlng_map_keys(v);
  if (v.type == ENLNG_VAL_STRING) /* characters, found in one pass */
    return enlng_builtin_split(v, enlng_make_string(""));
  return v;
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
    return h->gc.magic == ENLNG_GC_MAGIC && h->gc.kind == ENLNG_OBJ_STRING ? &h->gc : NULL;
  }
  if (v.type == ENLNG_VAL_LIST && v.as.l)
    return &v.as.l->gc;
  if (v.type == ENLNG_VAL_MAP && v.as.m)
    return &v.as.m->gc;
  if (v.type == ENLNG_VAL_FUNC && v.as.fn)
    return &v.as.fn->gc;
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes)
    return &v.as.bytes->gc;
  return NULL;
}

static inline void enlng_gc_push(EnlngVal v) {
  EnlngObj *o = enlng_gc_obj_of(v);
  if (!o || o->mark)
    return;
  o->mark = 1;
  if (o->kind == ENLNG_OBJ_STRING || o->kind == ENLNG_OBJ_BYTES)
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
static int enlng_gc_hold = 0; /* threads waiting outside the lock (run together) */
static inline bool enlng_gc_due(void) {
  if (enlng_gc_hold > 0)
    return false;
  if (enlng_gc_stress < 0) {
    const char *e = getenv("ENLNG_GC_STRESS");
    enlng_gc_stress = (e && e[0] == '1') ? 1 : 0;
  }
  if (enlng_gc_stress)
    return true;
  if (enlng_gc_new > 100000 && enlng_gc_new > enlng_gc_live)
    return true;
  return enlng_gc_bytes_new > ((size_t)64 << 20) && enlng_gc_bytes_new > enlng_gc_bytes_live;
}

/* Values the collector must keep while run together waits for its threads */
static EnlngVal enlng_gc_extra[256];
static int enlng_gc_nextra = 0;

/* --- Native C-codegen shadow-root GC API --- */
typedef struct EnlngRootFrame {
  struct EnlngRootFrame *prev;
  EnlngVal **slots;
  int count;
} EnlngRootFrame;
static EnlngRootFrame *enlng_native_roots = NULL;
static EnlngVal **enlng_native_globals = NULL;
static int enlng_native_global_count = 0;

static inline void enlng_gc_collect_native(void) {
  if (!enlng_gc_due())
    return;
  if (enlng_native_globals) {
    for (int i = 0; i < enlng_native_global_count; i++) {
      if (enlng_native_globals[i])
        enlng_gc_mark_val(*enlng_native_globals[i]);
    }
  }
  for (EnlngRootFrame *f = enlng_native_roots; f; f = f->prev) {
    if (f->slots) {
      for (int j = 0; j < f->count; j++) {
        if (f->slots[j])
          enlng_gc_mark_val(*f->slots[j]);
      }
    }
  }
  for (int i = 0; i < enlng_gc_nextra; i++)
    enlng_gc_mark_val(enlng_gc_extra[i]);
  enlng_gc_sweep();
}

/* --- Container Length --- */
static inline int64_t enlng_count_of(EnlngVal v) {
  if (v.type == ENLNG_VAL_LIST && v.as.l)
    return v.as.l->count;
  if (v.type == ENLNG_VAL_STRING && v.as.s)
    return enlng_u8_count(v.as.s);
  if (v.type == ENLNG_VAL_MAP && v.as.m)
    return (int64_t)v.as.m->count;
  if (v.type == ENLNG_VAL_BYTES && v.as.bytes)
    return (int64_t)v.as.bytes->len;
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

/* --- Universal Container Get & Set (Handles Lists, Strings, and Maps) --- */
static inline EnlngVal enlng_container_get(EnlngVal c, EnlngVal key) {
  if (c.type == ENLNG_VAL_MAP) {
    if (key.type == ENLNG_VAL_STRING)
      return key.as.s ? enlng_map_get_len(c, key.as.s, enlng_str_len(key.as.s)) : enlng_make_null();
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
        enlng_map_set_len(c, key.as.s, enlng_str_len(key.as.s), val);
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
  if (v.type == ENLNG_VAL_FUNC)
    return true;
  return false;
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
  if (a.type == ENLNG_VAL_BYTES && b.type == ENLNG_VAL_BYTES) {
    if (a.as.bytes == b.as.bytes)
      return true;
    if (!a.as.bytes || !b.as.bytes || a.as.bytes->len != b.as.bytes->len)
      return false;
    if (a.as.bytes->len == 0)
      return true;
    return memcmp(a.as.bytes->data, b.as.bytes->data, a.as.bytes->len) == 0;
  }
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
  return false;
}

static inline bool enlng_vals_gte(EnlngVal a, EnlngVal b) {
  return enlng_vals_gt(a, b) || enlng_vals_equal(a, b);
}

static inline bool enlng_vals_lte(EnlngVal a, EnlngVal b) {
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
static int enlng_threads_on = 0; /* run together blocks open now */
#if defined(_WIN32)
static CRITICAL_SECTION enlng_gil;
static int enlng_gil_ready = 0;
static inline void enlng_gil_lock(void) {
  if (!enlng_gil_ready) {
    InitializeCriticalSection(&enlng_gil);
    enlng_gil_ready = 1;
  }
  EnterCriticalSection(&enlng_gil);
}
static inline void enlng_gil_unlock(void) { LeaveCriticalSection(&enlng_gil); }
#elif !defined(__EMSCRIPTEN__)
static pthread_mutex_t enlng_gil = PTHREAD_MUTEX_INITIALIZER;
static inline void enlng_gil_lock(void) { pthread_mutex_lock(&enlng_gil); }
static inline void enlng_gil_unlock(void) { pthread_mutex_unlock(&enlng_gil); }
#else
static inline void enlng_gil_lock(void) {}
static inline void enlng_gil_unlock(void) {}
#endif

static inline void enlng_wait_begin(void) {
  if (enlng_threads_on) {
    enlng_gc_hold++;
    enlng_gil_unlock();
  }
}

static inline void enlng_wait_end(void) {
  if (enlng_threads_on) {
    enlng_gil_lock();
    enlng_gc_hold--;
  }
}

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
  if ((a.type == ENLNG_VAL_STRING || b.type == ENLNG_VAL_STRING) &&
      a.type != ENLNG_VAL_LIST && a.type != ENLNG_VAL_MAP &&
      b.type != ENLNG_VAL_LIST && b.type != ENLNG_VAL_MAP) {
    char buf_a[128], buf_b[128];
    const char *sa, *sb;
    size_t la, lb;
    if (a.type == ENLNG_VAL_STRING && a.as.s) {
      sa = a.as.s;
      la = enlng_str_len(sa);
    } else if (a.type == ENLNG_VAL_INT) {
      sa = enlng_i64_to_str(a.as.i, buf_a, &la);
    } else {
      sa = enlng_val_to_str_buf(a, buf_a, sizeof(buf_a));
      la = strlen(sa);
    }
    if (b.type == ENLNG_VAL_STRING && b.as.s) {
      sb = b.as.s;
      lb = enlng_str_len(sb);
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
  enlng_bad_operands("plus", a, b);
  return enlng_make_null();
}

static inline EnlngVal enlng_val_add_self(EnlngVal a, EnlngVal b) {
  if (a.type == ENLNG_VAL_STRING && a.as.s &&
      b.type != ENLNG_VAL_LIST && b.type != ENLNG_VAL_MAP) {
    char buf_b[128];
    const char *sb;
    size_t la = enlng_str_len(a.as.s), lb;
    if (b.type == ENLNG_VAL_STRING && b.as.s) {
      sb = b.as.s;
      lb = enlng_str_len(sb);
    } else if (b.type == ENLNG_VAL_INT) {
      sb = enlng_i64_to_str(b.as.i, buf_b, &lb);
    } else {
      sb = enlng_val_to_str_buf(b, buf_b, sizeof(buf_b));
      lb = strlen(sb);
    }
    EnlngStrHdr *h = enlng_str_hdr(a.as.s);
    if (h && !h->shared && a.as.s != sb) {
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
  if (!enlng_is_num(a) || !enlng_is_num(b)) {
    enlng_bad_operands("minus", a, b);
    return enlng_make_null();
  }
  return enlng_make_float(enlng_num_d(a) - enlng_num_d(b));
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
  if (!enlng_is_num(a) || !enlng_is_num(b)) {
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
  case ENLNG_VAL_MAP:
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
  default:
    enlng_buf_add(b, "null");
  }
}

static inline EnlngVal enlng_builtin_to_text(EnlngVal v) {
  if (v.type == ENLNG_VAL_STRING)
    return v;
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
  size_t klen = enlng_str_len(k);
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
    if (enlng_str_len(item.as.s) != strlen(item.as.s))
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
    stdin_len = enlng_str_len(stdin_val.as.s);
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
    *len = enlng_str_len(v.as.s);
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

static inline EnlngVal enlng_builtin_crc32(EnlngVal data_val) {
  const uint8_t *p = NULL;
  size_t len = 0;
  enlng_as_byte_slice("crc32", data_val, &p, &len);
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; i++) {
    crc ^= (uint32_t)p[i];
    for (int b = 0; b < 8; b++) {
      uint32_t mask = (uint32_t)(-(int32_t)(crc & 1u));
      crc = (crc >> 1) ^ (0xEDB88320u & mask);
    }
  }
  crc ^= 0xFFFFFFFFu;
  return enlng_make_int((int64_t)crc);
}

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

/* --- Tables: CSV text to a list of rows and back --- */
static inline EnlngVal enlng_builtin_parse_csv(EnlngVal text) {
  const char *s = enlng_need_text("parse_csv", text);
  EnlngList *rows = enlng_list_create();
  EnlngList *row = enlng_list_create();
  EnlngBuf cell = {NULL, 0, 0};
  enlng_buf_add(&cell, "");
  bool quoted = false, any = false;
  char one[2] = {0, 0};
  for (const char *p = s;; p++) {
    char c = *p;
    if (quoted) {
      if (c == '\0')
        break;
      if (c == '"' && p[1] == '"') {
        enlng_buf_add(&cell, "\"");
        p++;
      } else if (c == '"') {
        quoted = false;
      } else {
        one[0] = c;
        enlng_buf_add(&cell, one);
      }
      continue;
    }
    if (c == '"') {
      quoted = true;
      any = true;
    } else if (c == ',' || c == '\n' || c == '\0' || c == '\r') {
      if (c == '\r' && p[1] == '\n')
        continue;
      if (c == '\0' && !any && cell.n == 0 && row->count == 0)
        break;
      enlng_list_push(row, enlng_make_string(cell.s));
      cell.n = 0;
      cell.s[0] = '\0';
      any = false;
      if (c != ',') {
        enlng_list_push(rows, enlng_make_list(row));
        row = enlng_list_create();
      }
      if (c == '\0')
        break;
    } else {
      one[0] = c;
      enlng_buf_add(&cell, one);
      any = true;
    }
  }
  free(cell.s);
  return enlng_make_list(rows);
}

static inline EnlngVal enlng_builtin_to_csv(EnlngVal rows) {
  EnlngList *l = enlng_need_list("to_csv", rows);
  EnlngBuf b = {NULL, 0, 0};
  enlng_buf_add(&b, "");
  for (int i = 0; i < l->count; i++) {
    EnlngList *r = enlng_need_list("to_csv (each row)", l->items[i]);
    for (int j = 0; j < r->count; j++) {
      if (j > 0)
        enlng_buf_add(&b, ",");
      EnlngBuf c = {NULL, 0, 0};
      enlng_buf_add(&c, "");
      enlng_buf_val(&c, r->items[j]);
      if (strpbrk(c.s, ",\"\n\r")) {
        enlng_buf_add(&b, "\"");
        for (const char *q = c.s; *q; q++) {
          char one[3] = {*q, 0, 0};
          if (*q == '"') {
            one[1] = '"';
          }
          enlng_buf_add(&b, one);
        }
        enlng_buf_add(&b, "\"");
      } else {
        enlng_buf_add(&b, c.s);
      }
      free(c.s);
    }
    enlng_buf_add(&b, "\n");
  }
  EnlngVal v = enlng_make_string(b.s);
  free(b.s);
  return v;
}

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

/* Lets the runtime call a function value (the web server calls the
   program's function for each request). The interpreter and the generated
   program each set it. */
static EnlngVal (*enlng_call_hook)(EnlngVal f, int argc, EnlngVal *a) = NULL;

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

/* x is a number / x is a whole number / x is a text / ... */
static inline EnlngVal enlng_builtin_is_kind(EnlngVal v, EnlngVal kind) {
  const char *k = kind.type == ENLNG_VAL_STRING && kind.as.s ? kind.as.s : "";
  bool r = false;
  if (strcmp(k, "number") == 0)
    r = enlng_is_num(v);
  else if (strcmp(k, "whole number") == 0)
    r = enlng_is_whole(v);
  else if (strcmp(k, "small number") == 0)
    r = v.type == ENLNG_VAL_INT && v.as.i >= -2147483648LL && v.as.i <= 2147483647LL;
  else if (strcmp(k, "pointer") == 0)
    r = v.type == ENLNG_VAL_NULL || v.type == ENLNG_VAL_INT;
  else if (strcmp(k, "decimal") == 0)
    r = v.type == ENLNG_VAL_FLOAT;
  else if (strcmp(k, "text") == 0)
    r = v.type == ENLNG_VAL_STRING;
  else if (strcmp(k, "list") == 0)
    r = v.type == ENLNG_VAL_LIST;
  else if (strcmp(k, "map") == 0)
    r = v.type == ENLNG_VAL_MAP;
  else if (strcmp(k, "function") == 0)
    r = v.type == ENLNG_VAL_FUNC;
  else if (strcmp(k, "bytes") == 0)
    r = v.type == ENLNG_VAL_BYTES;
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
               "Could not open C library '%.160s' (ucrtbase.dll / msvcrt.dll).", lib);
      enlng_throw(msg);
      return NULL;
    }
    if (!fn) {
      snprintf(msg, sizeof(msg),
               "Could not find C function '%.120s' in library '%.120s'.", sym, lib);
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
               "Could not find C function '%.120s' in library '%.120s'.", sym, lib);
      enlng_throw(msg);
      return NULL;
    }
  }
#else
  void *h = NULL;
  if (strcmp(lib, "libm") == 0 || strcmp(lib, "m") == 0) {
#ifdef __APPLE__
    h = enlng_ffi_posix_open("libSystem.B.dylib");
#else
    h = enlng_ffi_posix_open("libm.so.6");
    if (!h)
      h = enlng_ffi_posix_open("libm.so");
#endif
  } else if (strcmp(lib, "libc") == 0 || strcmp(lib, "c") == 0) {
#ifdef __APPLE__
    h = enlng_ffi_posix_open("libSystem.B.dylib");
#else
    h = enlng_ffi_posix_open("libc.so.6");
    if (!h)
      h = enlng_ffi_posix_open("libc.so");
#endif
  } else {
    h = enlng_ffi_posix_open(lib);
  }
  if (!h) {
    snprintf(msg, sizeof(msg), "Could not open C library '%.200s'.", lib);
    enlng_throw(msg);
    return NULL;
  }
  (void)dlerror();
  fn = dlsym(h, sym);
  if (!fn) {
    snprintf(msg, sizeof(msg),
             "Could not find C function '%.120s' in library '%.120s'.", sym, lib);
    enlng_throw(msg);
    return NULL;
  }
#endif
  enlng_ffi_cache_add_sym(lib, sym, fn);
  return fn;
#endif
}

#define ENLNG_FFI_CALL_CASE(ret_t, fn_ptr, TYPES, VALS)                        \
  do {                                                                         \
    switch (ret_t) {                                                           \
    case ENLNG_FFI_VOID: {                                                     \
      typedef void (*enlng_fn_t) TYPES;                                        \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      enlng_f_ VALS;                                                           \
      return enlng_make_null();                                                \
    }                                                                          \
    case ENLNG_FFI_I64: {                                                      \
      typedef int64_t (*enlng_fn_t) TYPES;                                     \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      return enlng_make_int(enlng_f_ VALS);                                    \
    }                                                                          \
    case ENLNG_FFI_I32: {                                                      \
      typedef int32_t (*enlng_fn_t) TYPES;                                     \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      return enlng_make_int((int64_t)(int32_t)enlng_f_ VALS);                  \
    }                                                                          \
    case ENLNG_FFI_F64: {                                                      \
      typedef double (*enlng_fn_t) TYPES;                                      \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      return enlng_make_float(enlng_f_ VALS);                                  \
    }                                                                          \
    case ENLNG_FFI_CSTR: {                                                     \
      typedef const char *(*enlng_fn_t) TYPES;                                 \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      const char *enlng_r_ = enlng_f_ VALS;                                    \
      return enlng_r_ ? enlng_make_string(enlng_r_) : enlng_make_null();       \
    }                                                                          \
    case ENLNG_FFI_PTR: {                                                      \
      typedef void *(*enlng_fn_t) TYPES;                                       \
      enlng_fn_t enlng_f_;                                                     \
      memcpy(&enlng_f_, &(fn_ptr), sizeof(enlng_f_));                          \
      void *enlng_r_ = enlng_f_ VALS;                                          \
      return enlng_r_ ? enlng_make_int((int64_t)(intptr_t)enlng_r_)            \
                      : enlng_make_null();                                     \
    }                                                                          \
    default:                                                                   \
      enlng_throw("Unknown C library return kind.");                           \
      return enlng_make_null();                                                \
    }                                                                          \
  } while (0)

#if !defined(__i386__) && !defined(_M_IX86)
#define ENLNG_FFI_T0 int64_t
#define ENLNG_FFI_T1 double
#define ENLNG_FFI_V0(i) ia[i]
#define ENLNG_FFI_V1(i) da[i]

#define ENLNG_FFI_S1(b0)                                                       \
  case (b0):                                                                   \
    ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_T##b0),                       \
                        (ENLNG_FFI_V##b0(0)));                                 \
    break;
#define ENLNG_FFI_S2(b1, b0)                                                   \
  case (((b1) << 1) | (b0)):                                                   \
    ENLNG_FFI_CALL_CASE(ret_type, fn, (ENLNG_FFI_T##b0, ENLNG_FFI_T##b1),      \
                        (ENLNG_FFI_V##b0(0), ENLNG_FFI_V##b1(1)));             \
    break;
#define ENLNG_FFI_S3(b2, b1, b0)                                               \
  case (((b2) << 2) | ((b1) << 1) | (b0)):                                     \
    ENLNG_FFI_CALL_CASE(                                                       \
        ret_type, fn, (ENLNG_FFI_T##b0, ENLNG_FFI_T##b1, ENLNG_FFI_T##b2),     \
        (ENLNG_FFI_V##b0(0), ENLNG_FFI_V##b1(1), ENLNG_FFI_V##b2(2)));         \
    break;
#define ENLNG_FFI_S4(b3, b2, b1, b0)                                           \
  case (((b3) << 3) | ((b2) << 2) | ((b1) << 1) | (b0)):                       \
    ENLNG_FFI_CALL_CASE(ret_type, fn,                                          \
                        (ENLNG_FFI_T##b0, ENLNG_FFI_T##b1, ENLNG_FFI_T##b2,    \
                         ENLNG_FFI_T##b3),                                     \
                        (ENLNG_FFI_V##b0(0), ENLNG_FFI_V##b1(1),               \
                         ENLNG_FFI_V##b2(2), ENLNG_FFI_V##b3(3)));             \
    break;
#define ENLNG_FFI_S5(b4, b3, b2, b1, b0)                                       \
  case (((b4) << 4) | ((b3) << 3) | ((b2) << 2) | ((b1) << 1) | (b0)):         \
    ENLNG_FFI_CALL_CASE(ret_type, fn,                                          \
                        (ENLNG_FFI_T##b0, ENLNG_FFI_T##b1, ENLNG_FFI_T##b2,    \
                         ENLNG_FFI_T##b3, ENLNG_FFI_T##b4),                    \
                        (ENLNG_FFI_V##b0(0), ENLNG_FFI_V##b1(1),               \
                         ENLNG_FFI_V##b2(2), ENLNG_FFI_V##b3(3),               \
                         ENLNG_FFI_V##b4(4)));                                 \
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

#define ENLNG_FFI_X1(M) M(0) M(1)
#define ENLNG_FFI_X2_0(M, b1) M(b1, 0) M(b1, 1)
#define ENLNG_FFI_X2(M) ENLNG_FFI_X2_0(M, 0) ENLNG_FFI_X2_0(M, 1)
#define ENLNG_FFI_X3_0(M, b2, b1) M(b2, b1, 0) M(b2, b1, 1)
#define ENLNG_FFI_X3_1(M, b2) ENLNG_FFI_X3_0(M, b2, 0) ENLNG_FFI_X3_0(M, b2, 1)
#define ENLNG_FFI_X3(M) ENLNG_FFI_X3_1(M, 0) ENLNG_FFI_X3_1(M, 1)
#define ENLNG_FFI_X4_0(M, b3, b2, b1) M(b3, b2, b1, 0) M(b3, b2, b1, 1)
#define ENLNG_FFI_X4_1(M, b3, b2) ENLNG_FFI_X4_0(M, b3, b2, 0) ENLNG_FFI_X4_0(M, b3, b2, 1)
#define ENLNG_FFI_X4_2(M, b3) ENLNG_FFI_X4_1(M, b3, 0) ENLNG_FFI_X4_1(M, b3, 1)
#define ENLNG_FFI_X4(M) ENLNG_FFI_X4_2(M, 0) ENLNG_FFI_X4_2(M, 1)
#define ENLNG_FFI_X5_0(M, b4, b3, b2, b1) M(b4, b3, b2, b1, 0) M(b4, b3, b2, b1, 1)
#define ENLNG_FFI_X5_1(M, b4, b3, b2) ENLNG_FFI_X5_0(M, b4, b3, b2, 0) ENLNG_FFI_X5_0(M, b4, b3, b2, 1)
#define ENLNG_FFI_X5_2(M, b4, b3) ENLNG_FFI_X5_1(M, b4, b3, 0) ENLNG_FFI_X5_1(M, b4, b3, 1)
#define ENLNG_FFI_X5_3(M, b4) ENLNG_FFI_X5_2(M, b4, 0) ENLNG_FFI_X5_2(M, b4, 1)
#define ENLNG_FFI_X5(M) ENLNG_FFI_X5_3(M, 0) ENLNG_FFI_X5_3(M, 1)
#define ENLNG_FFI_X6_0(M, b5, b4, b3, b2, b1) M(b5, b4, b3, b2, b1, 0) M(b5, b4, b3, b2, b1, 1)
#define ENLNG_FFI_X6_1(M, b5, b4, b3, b2) ENLNG_FFI_X6_0(M, b5, b4, b3, b2, 0) ENLNG_FFI_X6_0(M, b5, b4, b3, b2, 1)
#define ENLNG_FFI_X6_2(M, b5, b4, b3) ENLNG_FFI_X6_1(M, b5, b4, b3, 0) ENLNG_FFI_X6_1(M, b5, b4, b3, 1)
#define ENLNG_FFI_X6_3(M, b5, b4) ENLNG_FFI_X6_2(M, b5, b4, 0) ENLNG_FFI_X6_2(M, b5, b4, 1)
#define ENLNG_FFI_X6_4(M, b5) ENLNG_FFI_X6_3(M, b5, 0) ENLNG_FFI_X6_3(M, b5, 1)
#define ENLNG_FFI_X6(M) ENLNG_FFI_X6_4(M, 0) ENLNG_FFI_X6_4(M, 1)
#endif

static inline EnlngVal enlng_ffi_call(const char *lib, const char *sym, int argc,
                                      const uint8_t *arg_types, uint8_t ret_type,
                                      EnlngVal *args) {
  char msg[320];
  if (argc < 0 || argc > 6) {
    snprintf(msg, sizeof(msg),
             "C library function '%.120s' cannot take %d inputs (maximum is 6).",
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
  if (ret_type > ENLNG_FFI_PTR) {
    enlng_throw("Unknown C library return kind.");
    return enlng_make_null();
  }

#if defined(__i386__) || defined(_M_IX86)
  /* 32-bit x86 cdecl: stack slots are 4-byte uint32_t words; I64/F64 take 2 words. */
  uint32_t w[12];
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
      else {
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
  }
#else
  int64_t ia[6] = {0, 0, 0, 0, 0, 0};
  double da[6] = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
  unsigned fmask = 0;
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
      break;
    case ENLNG_FFI_I32:
      if (v.type != ENLNG_VAL_INT) {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a small number, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      ia[i] = (int64_t)(int32_t)v.as.i;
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
      fmask |= (1u << i);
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
      break;
    case ENLNG_FFI_PTR:
      if (v.type == ENLNG_VAL_NULL)
        ia[i] = 0;
      else if (v.type == ENLNG_VAL_INT)
        ia[i] = (int64_t)(intptr_t)v.as.i;
      else {
        snprintf(msg, sizeof(msg),
                 "Input %d of C function '%.120s' needs a pointer, but got %s.",
                 i + 1, sym ? sym : "", enlng_kind(v));
        enlng_throw(msg);
        return enlng_make_null();
      }
      break;
    default:
      enlng_throw("Unknown C library input kind.");
      return enlng_make_null();
    }
  }
  switch (argc) {
  case 0:
    ENLNG_FFI_CALL_CASE(ret_type, fn, (void), ());
    break;
  case 1:
    switch (fmask) { ENLNG_FFI_X1(ENLNG_FFI_S1) }
    break;
  case 2:
    switch (fmask) { ENLNG_FFI_X2(ENLNG_FFI_S2) }
    break;
  case 3:
    switch (fmask) { ENLNG_FFI_X3(ENLNG_FFI_S3) }
    break;
  case 4:
    switch (fmask) { ENLNG_FFI_X4(ENLNG_FFI_S4) }
    break;
  case 5:
    switch (fmask) { ENLNG_FFI_X5(ENLNG_FFI_S5) }
    break;
  case 6:
    switch (fmask) { ENLNG_FFI_X6(ENLNG_FFI_S6) }
    break;
  }
#endif
  return enlng_make_null();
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
  size_t len = enlng_str_len(s);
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
  size_t slen = enlng_str_len(s);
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
  size_t n = enlng_str_len(s);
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

#if defined(__EMSCRIPTEN__)
  free(socks);
  free(ready);
  enlng_net_unavailable();
  return enlng_make_null();
#elif defined(_WIN32)
  int poll_err = 0;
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
  int poll_err = 0;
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
  size_t mlen = enlng_str_len(method);
  if (mlen == 0 || strlen(method) != mlen)
    enlng_throw("http_request: method must be a non-empty token.");
  for (size_t i = 0; i < mlen; i++) {
    unsigned char c = (unsigned char)method[i];
    if (c <= 0x20u || c == 0x7fu)
      enlng_throw("http_request: invalid character in HTTP method.");
  }

  const char *url = enlng_need_text("http_request", url_val);
  size_t ulen = enlng_str_len(url);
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
    body_len = enlng_str_len(body_val.as.s);
  } else if (body_val.type == ENLNG_VAL_BYTES && body_val.as.bytes) {
    body_ptr = body_val.as.bytes->data;
    body_len = body_val.as.bytes->len;
  } else if (body_val.type == ENLNG_VAL_LIST || body_val.type == ENLNG_VAL_MAP) {
    json_body = enlng_builtin_to_json(body_val);
    body_ptr = (const uint8_t *)json_body.as.s;
    body_len = json_body.as.s ? enlng_str_len(json_body.as.s) : 0;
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

  HINTERNET_E hSess = wh.open_(L"enlng/2026.2", 0, NULL, NULL, 0);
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
  size_t raw_len = enlng_str_len(raw);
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

/* The interpreter runs a function value in a new thread through this; the
   generated program leaves it NULL and uses enlng_call_hook. On an error it
   sets *failed and the message. */
static EnlngVal (*enlng_thread_call_hook)(EnlngVal f, char *err, size_t errsz,
                                          int *failed) = NULL;

typedef struct {
  EnlngVal fn;
  EnlngList *out;
  int i;
  int failed;
  char err[512];
} EnlngTogetherJob;

static void enlng_together_run(EnlngTogetherJob *j) {
  EnlngVal r = enlng_make_null();
  if (enlng_thread_call_hook) {
    r = enlng_thread_call_hook(j->fn, j->err, sizeof(j->err), &j->failed);
  } else {
    int saved = enlng_try_stack.eg_depth;
    EnlngRootFrame *saved_roots = enlng_native_roots;
    if (saved >= ENLNG_MAX_TRY) {
      j->failed = 1;
      snprintf(j->err, sizeof(j->err), "Too many 'try' blocks inside each other.");
    } else {
      enlng_try_stack.eg_depth = saved + 1;
      if (setjmp(enlng_try_stack.eg_jb[saved]) == 0) {
        r = enlng_call_hook(j->fn, 0, NULL);
      } else {
        j->failed = 1;
        snprintf(j->err, sizeof(j->err), "%s", enlng_try_stack.eg_msg);
      }
      enlng_try_stack.eg_depth = saved;
      enlng_native_roots = saved_roots;
    }
  }
  j->out->items[j->i] = r;
}

#define ENLNG_THREAD_STACK ((size_t)8 * 1024 * 1024)
#if defined(_WIN32)
static DWORD WINAPI enlng_together_thread(LPVOID arg) {
  enlng_gil_lock();
  enlng_together_run((EnlngTogetherJob *)arg);
  enlng_gil_unlock();
  return 0;
}
#elif !defined(__EMSCRIPTEN__)
static void *enlng_together_thread(void *arg) {
  enlng_gil_lock();
  enlng_together_run((EnlngTogetherJob *)arg);
  enlng_gil_unlock();
  return NULL;
}
#endif

/* run together: calls every function in the list at the same time and
   gives the list of what each gave back, once all are done. */
static inline EnlngVal enlng_builtin_run_together(EnlngVal fns) {
  if (fns.type != ENLNG_VAL_LIST || !fns.as.l)
    enlng_throw("'run together' needs a list of functions.");
  int n = fns.as.l->count;
  for (int i = 0; i < n; i++)
    if (fns.as.l->items[i].type != ENLNG_VAL_FUNC)
      enlng_throw("'run together' needs a list of functions.");
  if (!enlng_call_hook && !enlng_thread_call_hook)
    enlng_throw("'run together' is not available here.");
  if (enlng_gc_nextra + 2 > (int)(sizeof(enlng_gc_extra) / sizeof(enlng_gc_extra[0])))
    enlng_throw("Too many 'run together' blocks inside each other.");
  EnlngList *out = enlng_list_create();
  for (int i = 0; i < n; i++)
    enlng_list_push(out, enlng_make_null());
  EnlngVal outv = enlng_make_list(out);
  int base = enlng_gc_nextra;
  enlng_gc_extra[enlng_gc_nextra++] = fns;
  enlng_gc_extra[enlng_gc_nextra++] = outv;
  EnlngTogetherJob *jobs = (EnlngTogetherJob *)calloc((size_t)(n ? n : 1), sizeof(EnlngTogetherJob));
  for (int i = 0; i < n; i++) {
    jobs[i].fn = fns.as.l->items[i];
    jobs[i].out = out;
    jobs[i].i = i;
  }
  fflush(stdout);
#if defined(__EMSCRIPTEN__)
  for (int i = 0; i < n; i++)
    enlng_together_run(&jobs[i]);
#else
  bool outer = enlng_threads_on == 0;
  if (outer)
    enlng_gil_lock();
  enlng_threads_on++;
#if defined(_WIN32)
  HANDLE *th = (HANDLE *)calloc((size_t)(n ? n : 1), sizeof(HANDLE));
#else
  pthread_t *th = (pthread_t *)calloc((size_t)(n ? n : 1), sizeof(pthread_t));
  bool *started = (bool *)calloc((size_t)(n ? n : 1), sizeof(bool));
  pthread_attr_t attr;
  pthread_attr_init(&attr);
  pthread_attr_setstacksize(&attr, ENLNG_THREAD_STACK);
#endif
  for (int i = 0; i < n; i++) {
#if defined(_WIN32)
    th[i] = CreateThread(NULL, ENLNG_THREAD_STACK, enlng_together_thread, &jobs[i],
                         STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
#else
    started[i] = pthread_create(&th[i], &attr, enlng_together_thread, &jobs[i]) == 0;
#endif
  }
  enlng_gil_unlock();
  for (int i = 0; i < n; i++) {
#if defined(_WIN32)
    if (th[i]) {
      WaitForSingleObject(th[i], INFINITE);
      CloseHandle(th[i]);
    }
#else
    if (started[i])
      pthread_join(th[i], NULL);
#endif
  }
  enlng_gil_lock();
  /* a thread that could not be made: its line runs here */
  for (int i = 0; i < n; i++) {
#if defined(_WIN32)
    bool ran = th[i] != NULL;
#else
    bool ran = started[i];
#endif
    if (!ran)
      enlng_together_run(&jobs[i]);
  }
#if !defined(_WIN32)
  pthread_attr_destroy(&attr);
  free(started);
#endif
  free(th);
  enlng_threads_on--;
  if (outer)
    enlng_gil_unlock();
#endif
  enlng_gc_nextra = base;
  for (int i = 0; i < n; i++) {
    if (jobs[i].failed) {
      char msg[512];
      snprintf(msg, sizeof(msg), "%s", jobs[i].err);
      free(jobs);
      fflush(stdout);
      enlng_throw(msg);
    }
  }
  free(jobs);
  fflush(stdout);
  return outv;
}

#define ENLNG_MORE_BUILTINS3(X)                                               \
  X(power, 2) X(test_result, 3) X(stop_program, 0) X(take_part, 3)            \
  X(pairs_of, 1) X(is_kind, 2) X(read_bytes, 1) X(write_data, 2)              \
  X(bytes_new, 1) X(bytes_from_text, 1) X(bytes_to_text, 1) X(bytes_len, 1)   \
  X(bytes_get, 2) X(bytes_set, 3) X(bytes_slice, 3) X(bytes_concat, 2)        \
  X(bytes_read_file, 1) X(bytes_write_file, 2) X(bytes_to_hex, 1)             \
  X(bytes_from_hex, 1) X(bytes_to_base64, 1) X(bytes_from_base64, 1)          \
  X(random_bytes, 1) X(hmac_sha256, 2) X(pbkdf2_sha256, 4) X(secure_equal, 2) \
  X(crc32, 1)                                                                 \
  X(net_listen, 1) X(net_accept, 1) X(net_connect, 2) X(net_send, 2)          \
  X(net_receive, 1) X(net_close, 1) X(net_set_timeout, 2) X(net_poll, 2)      \
  X(udp_open, 1) X(udp_send, 4) X(udp_recv, 2) X(udp_close, 1)                \
  X(http_request, 5) X(serve, 2) X(run_together, 1)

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
