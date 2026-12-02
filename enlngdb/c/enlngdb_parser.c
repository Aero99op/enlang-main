#include "enlngdb.h"
#include <ctype.h>
#include <time.h>
#include <math.h>
#include <stdarg.h>
#define ENLNGDB_WRAP_ALLOC
#include "enlngdb.h"

/* Output of a statement can be held back until it is known to stand: a statement whose triggers fail
   is taken back, and then the "rows changed" line it printed must not be shown. */
static char* q_hold = NULL;
static size_t q_hold_len = 0, q_hold_cap = 0;
static int q_holding = 0;

int enlngdb_printf(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n;
    if (!q_holding) {
        /* names with spaces hold ENLNGDB_NAME_SPACE inside the engine: shown as spaces */
        char shown_text[2048];
        va_list ap2;
        va_copy(ap2, ap);
        n = vsnprintf(shown_text, sizeof(shown_text), fmt, ap2);
        va_end(ap2);
        if (n >= 0 && (size_t)n < sizeof(shown_text)) {
            if (strchr(shown_text, ENLNGDB_NAME_SPACE)) for (char* c = shown_text; *c; c++) if (*c == ENLNGDB_NAME_SPACE) *c = ' ';
            fputs(shown_text, stdout);
        } else if (n > 0) {
            char* big = (char*)malloc((size_t)n + 1);
            if (big) {
                vsnprintf(big, (size_t)n + 1, fmt, ap);
                for (char* c = big; *c; c++) if (*c == ENLNGDB_NAME_SPACE) *c = ' ';
                fputs(big, stdout);
                free(big);
            }
        }
    } else {
        va_list ap2;
        va_copy(ap2, ap);
        n = vsnprintf(NULL, 0, fmt, ap2);
        va_end(ap2);
        if (n > 0 && q_hold_len + (size_t)n + 1 > q_hold_cap) {
            size_t cap = (q_hold_len + (size_t)n + 1) * 2;
            char* g = (char*)realloc(q_hold, cap);
            if (g) { q_hold = g; q_hold_cap = cap; }
        }
        if (n > 0 && q_hold_len + (size_t)n + 1 <= q_hold_cap) {
            vsnprintf(q_hold + q_hold_len, q_hold_cap - q_hold_len, fmt, ap);
            for (size_t i = q_hold_len; i < q_hold_len + (size_t)n; i++) if (q_hold[i] == ENLNGDB_NAME_SPACE) q_hold[i] = ' ';
            q_hold_len += (size_t)n;
        }
    }
    va_end(ap);
    return n;
}
#define printf enlngdb_printf

/* who runs the statements: NULL is the owner of the file (nothing is checked); set while a server runs a client's script */
static const char* q_session_user = NULL;
static bool q_session_admin = true;
static int q_session_id = 0;
static bool q_user_admin_only(bool print_output, const char* what);

static char* trim(char* s) {
    while (isspace((unsigned char)*s) || *s == ';') s++;
    if (*s == 0) return s;
    char* end = s + strlen(s) - 1;
    while (end > s && (isspace((unsigned char)*end) || *end == ';')) end--;
    end[1] = '\0';
    return s;
}

static bool str_starts_with_ci(const char* str, const char* prefix) {
    while (*prefix) {
        if (tolower((unsigned char)*str) != tolower((unsigned char)*prefix)) return false;
        str++;
        prefix++;
    }
    return true;
}

static int str_ci_cmp(const char* s1, const char* s2) {
    if (!s1 && !s2) return 0;
    if (!s1) return -1;
    if (!s2) return 1;
    while (*s1 && *s2) {
        int diff = tolower((unsigned char)*s1) - tolower((unsigned char)*s2);
        if (diff != 0) return diff;
        s1++;
        s2++;
    }
    return tolower((unsigned char)*s1) - tolower((unsigned char)*s2);
}

static EnlngVal parse_val_clean(char* t);

/* a value as written in a statement: "text", 'text', 5, 2.5, true, null, or a bare word */
static EnlngVal parse_val_token(const char* token) {
    char sbuf[256];
    size_t tl = strlen(token);
    char* clean = tl < sizeof(sbuf) ? sbuf : (char*)malloc(tl + 1);
    if (!clean) return enlng_null();
    memcpy(clean, token, tl + 1);
    EnlngVal out = parse_val_clean(trim(clean));
    if (clean != sbuf) free(clean);
    return out;
}

static EnlngVal parse_val_clean(char* t) {

    // Strips enclosing quotes
    size_t len = strlen(t);
    if (len >= 2 && ((t[0] == '"' && t[len - 1] == '"') || (t[0] == '\'' && t[len - 1] == '\''))) {
        t[len - 1] = '\0';
        return enlng_str(t + 1);
    }

    if (strcmp(t, "true") == 0 || strcmp(t, "True") == 0) return enlng_bool(true);
    if (strcmp(t, "false") == 0 || strcmp(t, "False") == 0) return enlng_bool(false);
    if (strcmp(t, "null") == 0 || strcmp(t, "Null") == 0) return enlng_null();

    // Check if integer or double
    char* endptr = NULL;
    long long iv = strtoll(t, &endptr, 10);
    if (endptr && *endptr == '\0' && strlen(t) > 0) {
        return enlng_int(iv);
    }

    double dv = strtod(t, &endptr);
    if (endptr && *endptr == '\0' && strlen(t) > 0) {
        return enlng_double(dv);
    }

    return enlng_str(t);
}

/* "Table 'x' does not exist" with a way forward: what tables exist, a likely typo,
 * and how to create the table. */
static int edit_distance(const char* a, const char* b) {
    int la = (int)strlen(a), lb = (int)strlen(b);
    if (la > 63 || lb > 63) return 99;
    int prev[64], cur[64];
    for (int j = 0; j <= lb; j++) prev[j] = j;
    for (int i = 1; i <= la; i++) {
        cur[0] = i;
        for (int j = 1; j <= lb; j++) {
            int cost = tolower((unsigned char)a[i - 1]) == tolower((unsigned char)b[j - 1]) ? 0 : 1;
            int best = prev[j - 1] + cost;
            if (prev[j] + 1 < best) best = prev[j] + 1;
            if (cur[j - 1] + 1 < best) best = cur[j - 1] + 1;
            cur[j] = best;
        }
        for (int j = 0; j <= lb; j++) prev[j] = cur[j];
    }
    return prev[lb];
}

/* the last error a statement gave, kept even when nothing was printed (a trigger runs its statements silently) */
static char q_last_error[400];

/* the one of the names that looks most like 'word' (a letter more, less, different or two swapped), or NULL.
   A short word may differ by one letter, a longer one by two. */
static const char* q_near(const char* word, const char* const* names, int n) {
    size_t wl = strlen(word);
    if (wl < 2) return NULL;
    int limit = wl <= 4 ? 1 : 2;
    const char* best = NULL;
    int best_d = limit + 1;
    for (int i = 0; i < n; i++) {
        if (!names[i] || str_ci_cmp(names[i], word) == 0) continue;
        int d = edit_distance(names[i], word);
        /* two letters swapped (studnet) is one slip, not two */
        size_t nl = strlen(names[i]);
        if (nl == wl && d == 2) {
            size_t k = 0;
            while (k < wl && tolower((unsigned char)names[i][k]) == tolower((unsigned char)word[k])) k++;
            if (k + 1 < wl && tolower((unsigned char)names[i][k]) == tolower((unsigned char)word[k + 1]) &&
                tolower((unsigned char)names[i][k + 1]) == tolower((unsigned char)word[k]) && str_ci_cmp(names[i] + k + 2, word + k + 2) == 0) d = 1;
        }
        if (d < best_d) { best_d = d; best = names[i]; }
    }
    return best;
}

static void print_missing_table(const EnlngDatabase* db, const char* name) {
    printf("ERROR: Table '%s' does not exist in database '%s'.\n", name, db->name);
    if (db->table_count == 0) {
        printf("       This database has no tables yet. Create one with:\n");
        printf("         create table %s with id, name;\n", name);
        printf("       (or insert a record, which creates the table: insert into %s with id 1, name \"A\";)\n\n", name);
        return;
    }
    size_t nlen = strlen(name);
    for (int i = 0; i < db->table_count; i++) {
        const char* t = db->tables[i].name;
        size_t tlen = strlen(t);
        /* same name in another case, a missing/extra letter, or a swapped pair (studnet) */
        int d = edit_distance(t, name);
        bool close_match = str_ci_cmp(t, name) == 0 || (d <= 2 && tlen >= 4 && nlen >= 4);
        (void)tlen;
        if (close_match) {
            printf("       Did you mean '%s'?\n", t);
            break;
        }
    }
    printf("       Tables in '%s':", db->name);
    for (int i = 0; i < db->table_count; i++) printf("%s %s", i ? "," : "", db->tables[i].name);
    printf("\n\n");
}

/* ---- Queries ---------------------------------------------------------------
 *   [with <name> as (<query>), ...]
 *   find|fetch|select|get [top N | first N] [distinct] <what> [from <source>
 *       [inner|left|right|full|cross join <source> [on <condition> | using (<column>)]] ...
 *       [where <condition>] [group by <expr>, ...] [having <condition>]
 *       [order by <expr> [asc|desc], ...] [limit N] [offset N]]
 *   <query> union [all] | intersect | except <query>
 *   <what>: records, *, or expressions: columns, a + b, upper(name), case when ... end,
 *           sum(x) avg(x) min(x) max(x) count(*) count(distinct x), rank() over (...), (subquery)
 *   <condition>: comparisons (is, is at least, =, >), between, in (...), in (<query>), like, is null,
 *           exists (<query>), not, and, or, ( )
 *   count records in <table> [where ...] [group by <column>]
 */

typedef enum { QT_WORD, QT_STR, QT_SYM, QT_END } QTokKind;
typedef struct {
    QTokKind kind;
    char text[128];             /* the token; a longer text is cut here and kept whole in 'big' */
    char* big;                  /* NULL, or the whole text of a long quoted value (with its quotes) */
} QTok;

#define Q_MAX_COLS ENLNGDB_MAX_RESULT_COLS
#define Q_MAX_ITEMS 64
#define Q_MAX_SRC 8
#define Q_MAX_GROUP 8
#define Q_MAX_ORD 8
#define Q_MAX_WITH 8
#define Q_MAX_ARGS 16

typedef struct {
    QTok* t;                    /* n tokens, then one QT_END; grows with the statement */
    int n, pos, cap;
    char err[300];
} QLex;

/* the whole text of a token, also when it is longer than t->text */
static const char* q_tok_text(const QTok* t) {
    return t->big ? t->big : t->text;
}

static void q_lex_free(QLex* L) {
    if (!L) return;
    if (L->t) for (int i = 0; i < L->cap; i++) free(L->t[i].big);
    free(L->t);
    free(L);
}

static void q_lex(QLex* L, const char* s) {
    L->n = L->pos = 0;
    L->err[0] = '\0';
    L->cap = 64;
    L->t = (QTok*)calloc((size_t)L->cap, sizeof(QTok));
    if (!L->t) { L->cap = 0; snprintf(L->err, sizeof(L->err), "out of memory while reading the statement"); return; }
    while (*s) {
        if (isspace((unsigned char)*s) || *s == ';') { s++; continue; }
        if (L->n + 2 > L->cap) {
            int ncap = L->cap * 2;
            QTok* nt = (QTok*)realloc(L->t, (size_t)ncap * sizeof(QTok));
            if (!nt) { snprintf(L->err, sizeof(L->err), "out of memory while reading the statement"); break; }
            memset(nt + L->cap, 0, (size_t)(ncap - L->cap) * sizeof(QTok));
            L->t = nt;
            L->cap = ncap;
        }
        QTok* t = &L->t[L->n++];
        size_t k = 0;
        if (*s == '"' || *s == '\'') {
            char q = *s;
            const char* start = s;
            t->kind = QT_STR;
            t->text[k++] = *s++;
            while (*s && *s != q) { if (k < sizeof(t->text) - 2) t->text[k++] = *s; s++; }
            bool closed = *s == q;
            if (closed) s++;
            t->text[k++] = q;
            size_t whole = (size_t)(s - start);
            if (whole + (closed ? 0 : 1) > k) {
                /* longer than t->text: the whole value is kept, with both quotes */
                t->big = (char*)malloc(whole + 2);
                if (t->big) {
                    memcpy(t->big, start, whole);
                    if (!closed) t->big[whole++] = q;
                    t->big[whole] = '\0';
                }
            }
        } else if (strchr("(),+*/%", *s)) {
            t->kind = QT_SYM;
            t->text[k++] = *s++;
        } else if (s[0] == '<' && s[1] == '-' && s[2] == '>') {
            /* join marks: <-> both tables whole, <- the first whole, -> the second whole, - matches only */
            t->kind = QT_SYM;
            memcpy(t->text, "<->", 3);
            k = 3;
            s += 3;
        } else if (s[0] == '<' && s[1] == '-' && !isdigit((unsigned char)s[2]) && s[2] != '.') {
            t->kind = QT_SYM;
            memcpy(t->text, "<-", 2);
            k = 2;
            s += 2;
        } else if (s[0] == '-' && s[1] == '>') {
            t->kind = QT_SYM;
            memcpy(t->text, "->", 2);
            k = 2;
            s += 2;
        } else if (s[0] == '-' && !isdigit((unsigned char)s[1]) && s[1] != '.') {
            /* a lone '-' is a join mark or a minus; -5 stays a number */
            t->kind = QT_SYM;
            t->text[k++] = *s++;
        } else if (s[0] == '|' && s[1] == '|') {
            t->kind = QT_SYM;
            memcpy(t->text, "||", 2);
            k = 2;
            s += 2;
        } else if (s[0] == '<' && s[1] == '>') {
            t->kind = QT_SYM;
            memcpy(t->text, "<>", 2);
            k = 2;
            s += 2;
        } else if (strchr("=<>!", *s)) {
            t->kind = QT_SYM;
            t->text[k++] = *s++;
            if (*s == '=') t->text[k++] = *s++;
        } else {
            t->kind = QT_WORD;
            while (*s && !isspace((unsigned char)*s) && !strchr("(),\"'=<>!;+*/%", *s) && !(s[0] == '|' && s[1] == '|')) {
                if (k < sizeof(t->text) - 1) t->text[k++] = *s;
                s++;
            }
        }
        t->text[k] = '\0';
    }
    L->t[L->n].kind = QT_END;
    L->t[L->n].text[0] = '\0';
}

static QTok* q_peek(QLex* L, int off) {
    int i = L->pos + off;
    return i < L->n ? &L->t[i] : &L->t[L->n];
}

/* the next token is the word (or symbol) w */
static bool q_is(QLex* L, int off, const char* w) {
    QTok* t = q_peek(L, off);
    return t->kind != QT_END && t->kind != QT_STR && str_ci_cmp(t->text, w) == 0;
}

static bool q_take(QLex* L, const char* w) {
    if (q_is(L, 0, w)) { L->pos++; return true; }
    return false;
}

/* the tokens from..to written out again, as the title of a column: sum(amount), marks + 5 */
static void q_text(const QLex* L, int from, int to, char* out, size_t n) {
    size_t k = 0;
    out[0] = '\0';
    for (int i = from; i < to && k + 2 < n; i++) {
        const QTok* t = &L->t[i];
        if (i > from) {
            const QTok* p = &L->t[i - 1];
            bool prev_open = p->kind == QT_SYM && p->text[0] == '(';
            bool cur_close = t->kind == QT_SYM && (t->text[0] == ')' || t->text[0] == ',');
            bool call_open = t->kind == QT_SYM && t->text[0] == '(' && p->kind == QT_WORD && str_ci_cmp(p->text, "over") != 0;
            if (!(prev_open || cur_close || call_open)) out[k++] = ' ';
        }
        for (const char* x = q_tok_text(t); *x && k + 1 < n; x++) out[k++] = *x;
    }
    out[k] = '\0';
}

/* ---- Expressions ---- */
typedef struct QExpr QExpr;
typedef struct QQuery QQuery;

typedef enum {
    EK_LIT, EK_NAME, EK_NEG, EK_NOT, EK_BIN, EK_CMP, EK_AND, EK_OR,
    EK_BETWEEN, EK_INLIST, EK_INSUB, EK_EXISTS, EK_ISNULL, EK_LIKE,
    EK_FUNC, EK_AGG, EK_CASE, EK_SCALAR, EK_WIN
} QKind;

/* How a bare word is read: NM_COL must be a column; the soft ones fall back to the word itself as a value
 * ("where city is Pune"). NM_SOFT_COL prefers a column of that name ("on id is student_id"). */
enum { NM_COL, NM_SOFT_LIT, NM_SOFT_COL };

typedef enum { QA_NONE, QA_COUNT, QA_SUM, QA_AVG, QA_MIN, QA_MAX, QA_CONCAT } QAgg;
typedef enum { QW_NONE, QW_ROW_NUMBER, QW_RANK, QW_DENSE_RANK, QW_LAG, QW_LEAD, QW_AGG } QWin;

struct QExpr {
    QKind kind;
    EnlngVal val;               /* a literal; for a soft name, the word as a value */
    char text[130];             /* a column name, a function name, a cast type */
    int mode;
    int op;                     /* EnlngOp for a comparison; + - * / % for arithmetic */
    bool neg;                   /* not between / not in / not like / is not null */
    bool distinct, star;
    QAgg agg;
    QWin win;
    QExpr *a, *b, *c;
    QExpr* args[Q_MAX_ARGS];
    int nargs;
    QQuery* sub;
    struct QSetS* cache;        /* a subquery that does not look at the outer row runs once */
    bool cacheable_known, cacheable;
    /* over (...) */
    QExpr* part[4];
    int npart;
    QExpr* ord[4];
    bool ord_desc[4];
    int nord;
    EnlngVal* wval;             /* the value for each row or group, computed before the rows are shown */
    size_t wn;
};

typedef struct {
    QExpr* e;
    char title[130];
    bool star;
    char star_table[64];
} QSel;

typedef struct {
    char table[64];
    char alias[64];
    QQuery* sub;
    int jk;                     /* JoinKind; the first source has none */
    QExpr* on;
    char using_col[64];
    bool natural;               /* natural join: every column with the same name in both must match */
} QSrc;

typedef struct {
    QExpr* e;
    bool desc;
} QOrdKey;

typedef enum { SO_NONE, SO_UNION, SO_UNION_ALL, SO_INTERSECT, SO_EXCEPT } QSetOp;

struct QQuery {
    bool count_style, distinct, all_cols, has_from;
    long limit, offset;
    QSel sel[Q_MAX_ITEMS];
    int nsel;
    QSrc src[Q_MAX_SRC];
    int nsrc;
    QExpr* where;
    QExpr* group[Q_MAX_GROUP];
    int ngroup;
    QExpr* having;
    QOrdKey ord[Q_MAX_ORD];
    int nord;
    int setop;
    QQuery* next;
    QOrdKey cord[Q_MAX_ORD];    /* order by / limit / offset after the last part of a union */
    int ncord;
    long climit, coffset;
    struct { char name[64]; QQuery* q; bool rec; } with[Q_MAX_WITH];
    int nwith;
};

static void q_free_query(QQuery* q);

static QExpr* qe_new(QKind kind) {
    QExpr* e = (QExpr*)calloc(1, sizeof(QExpr));
    e->kind = kind;
    e->val = enlng_null();
    return e;
}

static void q_free_set_cache(struct QSetS* s);

static void q_free_expr(QExpr* e) {
    while (e) {
        QExpr* next = e->a;
        enlng_free_val(&e->val);
        q_free_expr(e->b);
        q_free_expr(e->c);
        for (int i = 0; i < e->nargs; i++) q_free_expr(e->args[i]);
        for (int i = 0; i < e->npart; i++) q_free_expr(e->part[i]);
        for (int i = 0; i < e->nord; i++) q_free_expr(e->ord[i]);
        if (e->sub) q_free_query(e->sub);
        if (e->cache) q_free_set_cache(e->cache);
        if (e->wval) {
            for (size_t i = 0; i < e->wn; i++) enlng_free_val(&e->wval[i]);
            free(e->wval);
        }
        free(e);
        e = next;
    }
}

static void q_free_query(QQuery* q) {
    while (q) {
        QQuery* next = q->next;
        for (int i = 0; i < q->nsel; i++) q_free_expr(q->sel[i].e);
        for (int i = 0; i < q->nsrc; i++) {
            q_free_query(q->src[i].sub);
            q_free_expr(q->src[i].on);
        }
        q_free_expr(q->where);
        for (int i = 0; i < q->ngroup; i++) q_free_expr(q->group[i]);
        q_free_expr(q->having);
        for (int i = 0; i < q->nord; i++) q_free_expr(q->ord[i].e);
        for (int i = 0; i < q->ncord; i++) q_free_expr(q->cord[i].e);
        for (int i = 0; i < q->nwith; i++) q_free_query(q->with[i].q);
        free(q);
        q = next;
    }
}

#define Q_MAX_EXPR_DEPTH 128

/* parse state */
typedef struct {
    QLex* L;
    int rhs_mode;               /* how bare words right of a comparison are read */
    bool in_rhs;
    bool cond;                  /* a bare value in a condition is an error: "expected a comparison" */
    bool no_bool;               /* a select item: 'and' separates items */
    bool no_minus_star;         /* in "on ...", '-' and '*' are join marks */
    int depth;                  /* expression / subquery nesting depth */
} QP;

static QExpr* qp_or(QP* P);
static QExpr* qp_add(QP* P);
static QQuery* qp_query(QP* P);

static QExpr* qp_fail(QP* P, const char* fmt, const char* a) {
    snprintf(P->L->err, sizeof(P->L->err), fmt, a);
    return NULL;
}

static bool q_query_start(QLex* L, int off) {
    return q_is(L, off, "find") || q_is(L, off, "select") || q_is(L, off, "fetch") || q_is(L, off, "get") ||
           q_is(L, off, "count") || q_is(L, off, "show") || q_is(L, off, "with");
}

/* a comparison phrase made of several tokens: "is at least", ">=", "is not" ... */
static EnlngOp q_take_op(QLex* L) {
    static const struct { const char* words; EnlngOp op; } ops[] = {
        {"is greater than or equal to", OP_GTE}, {"greater than or equal to", OP_GTE},
        {"is at least", OP_GTE}, {"at least", OP_GTE}, {">=", OP_GTE},
        {"is less than or equal to", OP_LTE}, {"less than or equal to", OP_LTE},
        {"is at most", OP_LTE}, {"at most", OP_LTE}, {"<=", OP_LTE},
        {"is greater than", OP_GT}, {"greater than", OP_GT}, {"is more than", OP_GT}, {"more than", OP_GT},
        {"is above", OP_GT}, {"above", OP_GT}, {">", OP_GT},
        {"is less than", OP_LT}, {"less than", OP_LT}, {"is under", OP_LT}, {"under", OP_LT},
        {"is below", OP_LT}, {"below", OP_LT}, {"<", OP_LT},
        {"is not equal to", OP_NEQ}, {"not equal to", OP_NEQ}, {"is not", OP_NEQ}, {"!=", OP_NEQ}, {"<>", OP_NEQ},
        {"is equal to", OP_EQ}, {"equal to", OP_EQ}, {"equals", OP_EQ}, {"==", OP_EQ}, {"=", OP_EQ},
        {"is", OP_EQ},
        {NULL, OP_NONE}
    };
    for (int i = 0; ops[i].words; i++) {
        char buf[64];
        strncpy(buf, ops[i].words, sizeof(buf) - 1);
        buf[sizeof(buf) - 1] = '\0';
        int off = 0;
        bool ok = true;
        for (char* w = strtok(buf, " "); w; w = strtok(NULL, " ")) {
            if (!q_is(L, off, w)) { ok = false; break; }
            off++;
        }
        if (ok) { L->pos += off; return ops[i].op; }
    }
    return OP_NONE;
}

static QAgg q_agg_word(const char* w) {
    if (str_ci_cmp(w, "count") == 0) return QA_COUNT;
    if (str_ci_cmp(w, "sum") == 0 || str_ci_cmp(w, "total") == 0) return QA_SUM;
    if (str_ci_cmp(w, "avg") == 0 || str_ci_cmp(w, "average") == 0) return QA_AVG;
    if (str_ci_cmp(w, "min") == 0 || str_ci_cmp(w, "lowest") == 0) return QA_MIN;
    if (str_ci_cmp(w, "max") == 0 || str_ci_cmp(w, "highest") == 0) return QA_MAX;
    if (str_ci_cmp(w, "group_concat") == 0 || str_ci_cmp(w, "string_agg") == 0 || str_ci_cmp(w, "join_text") == 0) return QA_CONCAT;
    return QA_NONE;
}

static bool q_is_number_word(const char* s) {
    if (*s == '-' || *s == '+') s++;
    return isdigit((unsigned char)*s) || (*s == '.' && isdigit((unsigned char)s[1]));
}

/* ( query ) is a subquery when a query word follows the bracket */
static QExpr* qp_subquery_expr(QP* P, QKind kind) {
    QLex* L = P->L;
    if (P->depth >= Q_MAX_EXPR_DEPTH) return qp_fail(P, "query or expression is too deeply nested%s", "");
    QExpr* e = qe_new(kind);
    QP inner = *P;
    inner.in_rhs = false;
    inner.cond = false;
    inner.no_bool = false;
    inner.no_minus_star = false;
    inner.depth = P->depth + 1;
    e->sub = qp_query(&inner);
    if (!e->sub) { q_free_expr(e); return NULL; }
    if (!q_take(L, ")")) {
        snprintf(L->err, sizeof(L->err), "a '(' before a subquery has no ')'");
        q_free_expr(e);
        return NULL;
    }
    return e;
}

static QExpr* qp_case(QP* P) {
    QLex* L = P->L;
    QExpr* e = qe_new(EK_CASE);
    bool save_bool = P->no_bool, save_cond = P->cond;
    P->no_bool = false;
    if (!q_is(L, 0, "when")) {
        e->a = qp_add(P);                       /* case x when 1 then ... */
        if (!e->a) { q_free_expr(e); return NULL; }
    }
    while (q_take(L, "when")) {
        P->cond = e->a == NULL;
        QExpr* w = e->a ? qp_add(P) : qp_or(P);
        if (!w) { q_free_expr(e); return NULL; }
        if (e->nargs + 2 > Q_MAX_ARGS) { q_free_expr(w); q_free_expr(e); return qp_fail(P, "a case has too many 'when' parts%s", ""); }
        e->args[e->nargs++] = w;
        if (!q_take(L, "then")) { q_free_expr(e); return qp_fail(P, "a 'when' needs 'then' after it%s", ""); }
        P->cond = false;
        QExpr* th = qp_or(P);
        if (!th) { q_free_expr(e); return NULL; }
        e->args[e->nargs++] = th;
    }
    if (e->nargs == 0) { q_free_expr(e); return qp_fail(P, "a case needs at least one 'when ... then ...'%s", ""); }
    if (q_take(L, "else")) {
        e->b = qp_or(P);
        if (!e->b) { q_free_expr(e); return NULL; }
    }
    if (!q_take(L, "end")) { q_free_expr(e); return qp_fail(P, "a case ends with 'end'%s", ""); }
    P->no_bool = save_bool;
    P->cond = save_cond;
    return e;
}

static bool qp_order_list(QP* P, QExpr** exprs, bool* desc, int* n, int max);

/* over ( partition by ..., order by ... ) */
static bool qp_over(QP* P, QExpr* e) {
    QLex* L = P->L;
    if (!q_take(L, "(")) { snprintf(L->err, sizeof(L->err), "'over' needs a bracket: over (order by ...)"); return false; }
    if (q_is(L, 0, "partition") && q_is(L, 1, "by")) {
        L->pos += 2;
        for (;;) {
            if (e->npart >= 4) { snprintf(L->err, sizeof(L->err), "'partition by' can name at most 4 expressions"); return false; }
            QExpr* x = qp_add(P);
            if (!x) return false;
            e->part[e->npart++] = x;
            if (!q_take(L, ",")) break;
        }
    }
    if ((q_is(L, 0, "order") || q_is(L, 0, "sorted")) && q_is(L, 1, "by")) {
        L->pos += 2;
        if (!qp_order_list(P, e->ord, e->ord_desc, &e->nord, 4)) return false;
    }
    if (!q_take(L, ")")) { snprintf(L->err, sizeof(L->err), "'over (' has no ')'"); return false; }
    return true;
}

static QExpr* qp_primary(QP* P) {
    QLex* L = P->L;
    QTok* t = q_peek(L, 0);
    if (t->kind == QT_STR) {
        QExpr* e = qe_new(EK_LIT);
        e->val = parse_val_token(q_tok_text(t));
        L->pos++;
        return e;
    }
    if (t->kind == QT_SYM && t->text[0] == '(' && t->text[1] == '\0') {
        if (P->depth >= Q_MAX_EXPR_DEPTH) return qp_fail(P, "expression is too deeply nested (at most %s levels)", "128");
        L->pos++;
        if (q_query_start(L, 0)) return qp_subquery_expr(P, EK_SCALAR);
        bool save_bool = P->no_bool, save_cond = P->cond, save_ms = P->no_minus_star;
        P->no_bool = false;
        P->cond = false;
        P->no_minus_star = false;
        P->depth++;
        QExpr* e = qp_or(P);
        P->depth--;
        P->no_bool = save_bool;
        P->cond = save_cond;
        P->no_minus_star = save_ms;
        if (!e) return NULL;
        if (!q_take(L, ")")) { q_free_expr(e); return qp_fail(P, "a '(' has no ')'%s", ""); }
        return e;
    }
    if (t->kind != QT_WORD) {
        snprintf(L->err, sizeof(L->err), "expected a value or a column name, found '%s'", t->kind == QT_END ? "the end" : t->text);
        return NULL;
    }
    if (q_is(L, 0, "case")) {
        if (P->depth >= Q_MAX_EXPR_DEPTH) return qp_fail(P, "expression is too deeply nested (at most %s levels)", "128");
        L->pos++;
        P->depth++;
        QExpr* e = qp_case(P);
        P->depth--;
        return e;
    }
    if (q_is(L, 0, "exists") && q_is(L, 1, "(")) {
        L->pos += 2;
        return qp_subquery_expr(P, EK_EXISTS);
    }
    if (q_is(L, 0, "cast") && q_is(L, 1, "(")) {
        if (P->depth >= Q_MAX_EXPR_DEPTH) return qp_fail(P, "expression is too deeply nested (at most %s levels)", "128");
        L->pos += 2;
        QExpr* e = qe_new(EK_FUNC);
        strcpy(e->text, "cast");
        bool save_bool = P->no_bool;
        P->no_bool = false;
        P->depth++;
        e->args[0] = qp_or(P);
        P->depth--;
        P->no_bool = save_bool;
        e->nargs = e->args[0] ? 1 : 0;
        if (!e->args[0]) { q_free_expr(e); return NULL; }
        if (!q_take(L, "as") || q_peek(L, 0)->kind != QT_WORD) { q_free_expr(e); return qp_fail(P, "cast needs a type: cast(x as text)%s", ""); }
        snprintf(e->text + 5, sizeof(e->text) - 5, "%s", q_peek(L, 0)->text);   /* "cast" NUL <type> */
        L->pos++;
        if (!q_take(L, ")")) { q_free_expr(e); return qp_fail(P, "cast( has no ')'%s", ""); }
        return e;
    }
    if (q_is(L, 1, "(") && !q_is(L, 0, "in") && !q_is(L, 0, "from")) {
        if (P->depth >= Q_MAX_EXPR_DEPTH) return qp_fail(P, "expression is too deeply nested (at most %s levels)", "128");
        /* a function, an aggregate, or a window function */
        char fname[64];
        snprintf(fname, sizeof(fname), "%s", t->text);
        for (char* c = fname; *c; c++) *c = (char)tolower((unsigned char)*c);
        L->pos += 2;
        QExpr* e = qe_new(EK_FUNC);
        snprintf(e->text, sizeof(e->text), "%s", fname);
        e->agg = q_agg_word(fname);
        bool save_bool = P->no_bool, save_cond = P->cond, save_ms = P->no_minus_star;
        P->no_bool = false;
        P->cond = false;
        P->no_minus_star = false;
        P->depth++;
        if (q_take(L, "distinct")) e->distinct = true;
        if (q_is(L, 0, "*") && q_is(L, 1, ")")) {
            e->star = true;
            L->pos++;
        } else if (!q_is(L, 0, ")")) {
            for (;;) {
                if (e->nargs >= Q_MAX_ARGS) { P->depth--; P->no_bool = save_bool; P->cond = save_cond; P->no_minus_star = save_ms; q_free_expr(e); return qp_fail(P, "too many arguments to %s", fname); }
                QExpr* x = qp_or(P);
                if (!x) { P->depth--; P->no_bool = save_bool; P->cond = save_cond; P->no_minus_star = save_ms; q_free_expr(e); return NULL; }
                e->args[e->nargs++] = x;
                if (!q_take(L, ",")) break;
            }
        }
        P->depth--;
        P->no_bool = save_bool;
        P->cond = save_cond;
        P->no_minus_star = save_ms;
        if (!q_take(L, ")")) { snprintf(L->err, sizeof(L->err), "%s( has no ')'", fname); q_free_expr(e); return NULL; }
        if (e->star && e->agg != QA_COUNT) {
            snprintf(L->err, sizeof(L->err), "%s(*) is not possible; name a column, like %s(marks)", fname, fname);
            q_free_expr(e);
            return NULL;
        }
        /* a window function, or an aggregate over ( ... ) */
        QWin w = QW_NONE;
        if (strcmp(fname, "row_number") == 0) w = QW_ROW_NUMBER;
        else if (strcmp(fname, "rank") == 0) w = QW_RANK;
        else if (strcmp(fname, "dense_rank") == 0) w = QW_DENSE_RANK;
        else if (strcmp(fname, "lag") == 0) w = QW_LAG;
        else if (strcmp(fname, "lead") == 0) w = QW_LEAD;
        if (q_is(L, 0, "over")) {
            L->pos++;
            if (w == QW_NONE && e->agg != QA_NONE) w = QW_AGG;
            if (w == QW_NONE) { q_free_expr(e); return qp_fail(P, "'over' can follow count, sum, avg, min, max, row_number, rank, dense_rank, lag or lead, not %s", fname); }
            e->kind = EK_WIN;
            e->win = w;
            if (!qp_over(P, e)) { q_free_expr(e); return NULL; }
            if ((w == QW_LAG || w == QW_LEAD || w == QW_AGG) && e->nargs == 0 && !e->star) {
                snprintf(L->err, sizeof(L->err), "%s( ) needs a column name, like %s(marks)", fname, fname);
                q_free_expr(e);
                return NULL;
            }
            if ((w == QW_ROW_NUMBER || w == QW_RANK || w == QW_DENSE_RANK) && e->nord == 0) {
                q_free_expr(e);
                return qp_fail(P, "%s needs an order: over (order by ...)", fname);
            }
            return e;
        }
        if (w != QW_NONE && w != QW_AGG) { q_free_expr(e); return qp_fail(P, "%s needs 'over (...)' after it", fname); }
        if (e->agg != QA_NONE) e->kind = EK_AGG;
        return e;
    }
    /* a number, a true/false/null, or a bare word */
    if (q_is_number_word(t->text) || str_ci_cmp(t->text, "true") == 0 || str_ci_cmp(t->text, "false") == 0 || str_ci_cmp(t->text, "null") == 0) {
        EnlngVal v = parse_val_token(t->text);
        if (v.type != ENLNG_VAL_STRING) {
            QExpr* e = qe_new(EK_LIT);
            e->val = v;
            L->pos++;
            return e;
        }
        enlng_free_val(&v);
    }
    QExpr* e = qe_new(EK_NAME);
    snprintf(e->text, sizeof(e->text), "%s", t->text);
    e->mode = P->in_rhs ? P->rhs_mode : NM_COL;
    e->val = parse_val_token(t->text);
    L->pos++;
    return e;
}

static QExpr* qp_unary(QP* P) {
    QLex* L = P->L;
    if (q_is(L, 0, "-")) {
        if (P->depth >= Q_MAX_EXPR_DEPTH) return qp_fail(P, "expression is too deeply nested (at most %s levels)", "128");
        L->pos++;
        P->depth++;
        QExpr* x = qp_unary(P);
        P->depth--;
        if (!x) return NULL;
        QExpr* e = qe_new(EK_NEG);
        e->a = x;
        return e;
    }
    if (q_is(L, 0, "+")) {
        if (P->depth >= Q_MAX_EXPR_DEPTH) return qp_fail(P, "expression is too deeply nested (at most %s levels)", "128");
        L->pos++;
        P->depth++;
        QExpr* x = qp_unary(P);
        P->depth--;
        return x;
    }
    return qp_primary(P);
}

static QExpr* qp_bin(QKind kind, int op, QExpr* a, QExpr* b) {
    QExpr* e = qe_new(kind);
    e->op = op;
    e->a = a;
    e->b = b;
    return e;
}

static QExpr* qp_mul(QP* P) {
    QLex* L = P->L;
    QExpr* left = qp_unary(P);
    while (left) {
        int op = 0;
        if (q_is(L, 0, "*") && !P->no_minus_star) op = '*';
        else if (q_is(L, 0, "/")) op = '/';
        else if (q_is(L, 0, "%")) op = '%';
        else break;
        L->pos++;
        QExpr* right = qp_unary(P);
        if (!right) { q_free_expr(left); return NULL; }
        left = qp_bin(EK_BIN, op, left, right);
    }
    return left;
}

static QExpr* qp_add(QP* P) {
    QLex* L = P->L;
    QExpr* left = qp_mul(P);
    while (left) {
        QTok* t = q_peek(L, 0);
        if (q_is(L, 0, "+") || q_is(L, 0, "||")) {
            int op = q_is(L, 0, "||") ? '|' : '+';
            L->pos++;
            QExpr* right = qp_mul(P);
            if (!right) { q_free_expr(left); return NULL; }
            left = qp_bin(EK_BIN, op, left, right);
        } else if (q_is(L, 0, "-") && !P->no_minus_star) {
            L->pos++;
            QExpr* right = qp_mul(P);
            if (!right) { q_free_expr(left); return NULL; }
            left = qp_bin(EK_BIN, '-', left, right);
        } else if (t->kind == QT_WORD && t->text[0] == '-' && q_is_number_word(t->text) && !P->no_minus_star) {
            /* "marks -5": the lexer read -5 as one number */
            QExpr* lit = qe_new(EK_LIT);
            lit->val = parse_val_token(t->text + 1);
            L->pos++;
            left = qp_bin(EK_BIN, '-', left, lit);
        } else {
            break;
        }
    }
    return left;
}

static bool q_word_is_select_end(QLex* L) {
    QTok* t = q_peek(L, 0);
    if (t->kind == QT_END) return true;
    if (t->kind == QT_SYM) return t->text[0] == ')' || t->text[0] == ',';
    return false;
}

/* one comparison: a is b, a between x and y, a in (...), a like p, a is null */
static QExpr* qp_pred(QP* P) {
    QLex* L = P->L;
    QExpr* left = qp_add(P);
    if (!left) return NULL;

    /* "marks of the student is 90": the words between the column and the comparison are skipped */
    if (left->kind == EK_NAME && q_is(L, 0, "of")) {
        int save = L->pos;
        L->pos++;
        q_take(L, "the");
        if (q_peek(L, 0)->kind == QT_WORD) L->pos++;
        if (!(q_is(L, 0, "is") || q_peek(L, 0)->kind == QT_SYM || q_is(L, 0, "like") || q_is(L, 0, "between") || q_is(L, 0, "in") || q_is(L, 0, "not") ||
              q_is(L, 0, "greater") || q_is(L, 0, "less") || q_is(L, 0, "at") || q_is(L, 0, "more") || q_is(L, 0, "above") || q_is(L, 0, "below") ||
              q_is(L, 0, "under") || q_is(L, 0, "equals") || q_is(L, 0, "equal"))) L->pos = save;
    }

    bool negate = false;
    if (q_is(L, 0, "is")) {
        int k = 1;
        bool n = false;
        if (q_is(L, k, "not")) { n = true; k++; }
        if (q_is(L, k, "null")) {
            L->pos += k + 1;
            QExpr* e = qe_new(EK_ISNULL);
            e->a = left;
            e->neg = n;
            return e;
        }
        if (q_is(L, k, "between") || q_is(L, k, "like") || (q_is(L, k, "in") && q_is(L, k + 1, "("))) {
            L->pos += n ? 2 : 1;
            negate = n;
        }
    } else if (q_is(L, 0, "not") && (q_is(L, 1, "between") || q_is(L, 1, "like") || (q_is(L, 1, "in") && q_is(L, 2, "(")))) {
        L->pos++;
        negate = true;
    }

    bool save_rhs = P->in_rhs;
    if (q_take(L, "between")) {
        P->in_rhs = true;
        QExpr* lo = qp_add(P);
        QExpr* hi = NULL;
        if (lo && q_take(L, "and")) hi = qp_add(P);
        else if (lo) qp_fail(P, "'between' needs 'and', like: between 70 and 90%s", "");
        P->in_rhs = save_rhs;
        if (!lo || !hi) { q_free_expr(left); q_free_expr(lo); q_free_expr(hi); return NULL; }
        QExpr* e = qe_new(EK_BETWEEN);
        e->a = left;
        e->b = lo;
        e->c = hi;
        e->neg = negate;
        return e;
    }
    if (q_is(L, 0, "in") && q_is(L, 1, "(")) {
        L->pos += 2;
        if (q_query_start(L, 0)) {
            QExpr* e = qp_subquery_expr(P, EK_INSUB);
            if (!e) { q_free_expr(left); return NULL; }
            e->a = left;
            e->neg = negate;
            return e;
        }
        QExpr* e = qe_new(EK_INLIST);
        e->a = left;
        e->neg = negate;
        P->in_rhs = true;
        bool save_bool = P->no_bool;
        P->no_bool = false;
        for (;;) {
            if (e->nargs >= Q_MAX_ARGS) { qp_fail(P, "an 'in' list can hold at most %s values", "16"); break; }
            QExpr* x = qp_add(P);
            if (!x) { q_free_expr(e); P->in_rhs = save_rhs; P->no_bool = save_bool; return NULL; }
            e->args[e->nargs++] = x;
            if (!q_take(L, ",")) break;
        }
        P->in_rhs = save_rhs;
        P->no_bool = save_bool;
        if (L->err[0] || !q_take(L, ")")) {
            if (!L->err[0]) qp_fail(P, "an 'in (' list has no ')'%s", "");
            q_free_expr(e);
            return NULL;
        }
        return e;
    }
    if (q_take(L, "like")) {
        P->in_rhs = true;
        QExpr* pat = qp_add(P);
        P->in_rhs = save_rhs;
        if (!pat) { q_free_expr(left); return NULL; }
        QExpr* e = qe_new(EK_LIKE);
        e->a = left;
        e->b = pat;
        e->neg = negate;
        return e;
    }

    int save = L->pos;
    EnlngOp op = q_take_op(L);
    if (op == OP_NONE) {
        if (P->cond && (left->kind == EK_NAME || left->kind == EK_LIT || left->kind == EK_BIN)) {
            snprintf(L->err, sizeof(L->err), "after '%s' expected a comparison such as 'is', 'is at least' or '>'",
                     left->kind == EK_NAME ? left->text : "the value");
            q_free_expr(left);
            return NULL;
        }
        return left;
    }
    (void)save;
    QTok* v = q_peek(L, 0);
    if (v->kind == QT_END || (v->kind == QT_SYM && v->text[0] != '(' && v->text[0] != '-')) {
        snprintf(L->err, sizeof(L->err), "the comparison on '%s' has no value", left->kind == EK_NAME ? left->text : "the left side");
        q_free_expr(left);
        return NULL;
    }
    P->in_rhs = true;
    QExpr* right = qp_add(P);
    P->in_rhs = save_rhs;
    if (!right) { q_free_expr(left); return NULL; }
    QExpr* e = qp_bin(EK_CMP, op, left, right);
    return e;
}

static QExpr* qp_not(QP* P) {
    QLex* L = P->L;
    if (q_is(L, 0, "not") && !q_is(L, 1, "between") && !q_is(L, 1, "like")) {
        if (P->depth >= Q_MAX_EXPR_DEPTH) return qp_fail(P, "expression is too deeply nested (at most %s levels)", "128");
        L->pos++;
        P->depth++;
        QExpr* x = qp_not(P);
        P->depth--;
        if (!x) return NULL;
        QExpr* e = qe_new(EK_NOT);
        e->a = x;
        return e;
    }
    return qp_pred(P);
}

static QExpr* qp_and(QP* P) {
    QLex* L = P->L;
    QExpr* left = qp_not(P);
    while (left && !P->no_bool && q_is(L, 0, "and")) {
        L->pos++;
        QExpr* right = qp_not(P);
        if (!right) { q_free_expr(left); return NULL; }
        left = qp_bin(EK_AND, 0, left, right);
    }
    return left;
}

static QExpr* qp_or(QP* P) {
    QLex* L = P->L;
    QExpr* left = qp_and(P);
    while (left && !P->no_bool && q_is(L, 0, "or")) {
        L->pos++;
        QExpr* right = qp_and(P);
        if (!right) { q_free_expr(left); return NULL; }
        left = qp_bin(EK_OR, 0, left, right);
    }
    return left;
}

/* a condition: where, having, on, case when, check */
static QExpr* qp_condition(QP* P, int rhs_mode, bool no_minus_star) {
    bool s_rhs = P->in_rhs, s_cond = P->cond, s_mode = P->rhs_mode, s_ms = P->no_minus_star, s_bool = P->no_bool;
    P->in_rhs = false;
    P->cond = true;
    P->rhs_mode = rhs_mode;
    P->no_minus_star = no_minus_star;
    P->no_bool = false;
    QExpr* e = qp_or(P);
    P->in_rhs = s_rhs;
    P->cond = s_cond;
    P->rhs_mode = s_mode;
    P->no_minus_star = s_ms;
    P->no_bool = s_bool;
    return e;
}

/* a value: set column to <value>, values (...) */
static QExpr* qp_value(QP* P, int rhs_mode) {
    bool s_rhs = P->in_rhs, s_cond = P->cond, s_mode = P->rhs_mode, s_ms = P->no_minus_star, s_bool = P->no_bool;
    P->in_rhs = true;
    P->cond = false;
    P->rhs_mode = rhs_mode;
    P->no_minus_star = false;
    P->no_bool = true;
    QExpr* e = qp_or(P);
    P->in_rhs = s_rhs;
    P->cond = s_cond;
    P->rhs_mode = s_mode;
    P->no_minus_star = s_ms;
    P->no_bool = s_bool;
    return e;
}

/* expr [asc|desc|highest first|lowest first], ... */
static bool qp_order_list(QP* P, QExpr** exprs, bool* desc, int* n, int max) {
    QLex* L = P->L;
    for (;;) {
        if (*n >= max) { snprintf(L->err, sizeof(L->err), "'order by' can name at most %d expressions", max); return false; }
        bool s_bool = P->no_bool;
        P->no_bool = false;
        QExpr* x = qp_add(P);
        P->no_bool = s_bool;
        if (!x) return false;
        bool d = false;
        if (q_take(L, "desc") || q_take(L, "descending")) d = true;
        else if (q_take(L, "asc") || q_take(L, "ascending")) d = false;
        else if (q_is(L, 0, "highest") || q_is(L, 0, "largest") || q_is(L, 0, "biggest")) { L->pos++; q_take(L, "first"); d = true; }
        else if (q_is(L, 0, "lowest") || q_is(L, 0, "smallest")) { L->pos++; q_take(L, "first"); d = false; }
        exprs[*n] = x;
        desc[*n] = d;
        (*n)++;
        if (!q_take(L, ",")) break;
    }
    return true;
}

/* ---- Joins ---------------------------------------------------------------
 *   join, inner join      only the rows that match                         -
 *   left join             every row of the first table                     <-
 *   right join            every row of the table after the join word       ->
 *   full join             every row of both                                <->
 *   cross join            every row with every row (no 'on')               *
 * "left outer join" and so on are the same. The marks on the right are the other way to write them:
 * the arrow points at the table whose rows all stay.
 */
typedef enum { JK_INNER, JK_LEFT, JK_RIGHT, JK_FULL, JK_CROSS } JoinKind;

static bool q_take_join(QLex* L, JoinKind* kind) {
    static const struct { const char* word; JoinKind kind; bool outer_ok; } words[] = {
        {"inner", JK_INNER, false}, {"left", JK_LEFT, true}, {"right", JK_RIGHT, true},
        {"full", JK_FULL, true}, {"cross", JK_CROSS, false}, {NULL, JK_INNER, false}
    };
    static const struct { const char* mark; JoinKind kind; } marks[] = {
        {"<->", JK_FULL}, {"<-", JK_LEFT}, {"->", JK_RIGHT}, {"-", JK_INNER}, {"*", JK_CROSS}, {NULL, JK_INNER}
    };
    if (q_take(L, "join")) { *kind = JK_INNER; return true; }
    for (int i = 0; words[i].word; i++) {
        if (!q_is(L, 0, words[i].word)) continue;
        if (q_is(L, 1, "join")) { L->pos += 2; *kind = words[i].kind; return true; }
        if (words[i].outer_ok && q_is(L, 1, "outer") && q_is(L, 2, "join")) { L->pos += 3; *kind = words[i].kind; return true; }
    }
    for (int i = 0; marks[i].mark; i++) {
        if (q_is(L, 0, marks[i].mark)) { L->pos++; *kind = marks[i].kind; return true; }
    }
    return false;
}

static bool q_reserved_word(const char* w);

/* "the" and "a" before a table name are skipped (but not in "from a where ...": a is the table) */
static void q_skip_silent(QLex* L) {
    while ((q_is(L, 0, "the") || q_is(L, 0, "a") || q_is(L, 0, "an")) && q_peek(L, 1)->kind == QT_WORD && !q_reserved_word(q_peek(L, 1)->text)) L->pos++;
}

static bool q_reserved_word(const char* w) {
    static const char* words[] = {
        "join", "inner", "left", "right", "full", "cross", "outer", "natural", "on", "using", "where", "group", "order",
        "sorted", "sort", "limit", "offset", "skip", "having", "union", "intersect", "except", "minus", "and", "or", "not",
        "as", "set", "values", "select", "find", "fetch", "get", "from", "in", "with", "confirmed", "top", "first",
        "distinct", NULL
    };
    for (int i = 0; words[i]; i++) if (str_ci_cmp(w, words[i]) == 0) return true;
    return false;
}

/* a table (or view, or common table) name, or ( query ), then an optional alias */
static bool qp_source(QP* P, QSrc* s) {
    QLex* L = P->L;
    q_skip_silent(L);
    if (q_is(L, 0, "(")) {
        L->pos++;
        QP inner = *P;
        inner.in_rhs = inner.cond = inner.no_bool = inner.no_minus_star = false;
        inner.depth = P->depth + 1;
        s->sub = qp_query(&inner);
        if (!s->sub) return false;
        if (!q_take(L, ")")) { snprintf(L->err, sizeof(L->err), "a '(' before a subquery has no ')'"); return false; }
    } else {
        QTok* t = q_peek(L, 0);
        if (t->kind != QT_WORD && t->kind != QT_STR) {
            snprintf(L->err, sizeof(L->err), "expected a table name after 'from'");
            return false;
        }
        EnlngVal nv = parse_val_token(t->text);
        snprintf(s->table, sizeof(s->table), "%s", nv.type == ENLNG_VAL_STRING && nv.str_val ? nv.str_val : t->text);
        enlng_free_val(&nv);
        L->pos++;
    }
    QTok* a = q_peek(L, 0);
    if (q_take(L, "as")) {
        a = q_peek(L, 0);
        if (a->kind != QT_WORD || isdigit((unsigned char)a->text[0])) { snprintf(L->err, sizeof(L->err), "'as' needs a name after it"); return false; }
        snprintf(s->alias, sizeof(s->alias), "%s", a->text);
        L->pos++;
    } else if (a->kind == QT_WORD && !q_reserved_word(a->text) && !q_is(L, 1, "(")) {
        snprintf(s->alias, sizeof(s->alias), "%s", a->text);
        L->pos++;
    }
    if (!s->alias[0]) snprintf(s->alias, sizeof(s->alias), "%s", s->table[0] ? s->table : "subquery");
    return true;
}

static bool q_compound_word(QLex* L, int* op) {
    if (q_is(L, 0, "union")) { L->pos++; *op = q_take(L, "all") ? SO_UNION_ALL : SO_UNION; return true; }
    if (q_is(L, 0, "intersect")) { L->pos++; *op = SO_INTERSECT; return true; }
    if (q_is(L, 0, "except") || q_is(L, 0, "minus")) { L->pos++; *op = SO_EXCEPT; return true; }
    return false;
}

static bool q_at_compound(QLex* L) {
    return q_is(L, 0, "union") || q_is(L, 0, "intersect") || q_is(L, 0, "except") || q_is(L, 0, "minus");
}

/* one find ... from ... where ... (no union): the select list, the sources and the clauses */
static QQuery* qp_select(QP* P) {
    QLex* L = P->L;
    QQuery* q = (QQuery*)calloc(1, sizeof(QQuery));
    q->limit = -1;
    q->climit = -1;

    if (q_take(L, "count")) {
        q->count_style = true;
    } else if (q_take(L, "show")) {
        if (!q_take(L, "all")) { snprintf(L->err, sizeof(L->err), "expected 'show all records from <table>'"); goto fail; }
    } else if (!(q_take(L, "find") || q_take(L, "fetch") || q_take(L, "select") || q_take(L, "get"))) {
        snprintf(L->err, sizeof(L->err), "expected find, select, fetch or get");
        goto fail;
    }

    for (;;) {
        if ((q_is(L, 0, "top") || q_is(L, 0, "first")) && q_peek(L, 1)->kind == QT_WORD && isdigit((unsigned char)q_peek(L, 1)->text[0])) {
            q->limit = atol(q_peek(L, 1)->text);
            L->pos += 2;
        } else if (q_take(L, "distinct") || q_take(L, "different") || q_take(L, "unique")) {
            q->distinct = true;
        } else {
            break;
        }
    }

    /* what to show */
    bool from_next = q_is(L, 0, "from") || (q_is(L, 0, "in") && !q_is(L, 1, "("));
    if (q->count_style) {
        /* count records in t / count all from t / count employees from t */
        while (!(q_is(L, 0, "from") || q_is(L, 0, "in")) && q_peek(L, 0)->kind != QT_END) L->pos++;
    } else if (from_next) {
        q->all_cols = true;
    } else {
        /* "all the records", "every record", "*": only such words before 'from' mean every column */
        static const char* every[] = {"all", "the", "*", "records", "record", "rows", "row", "every", "of", NULL};
        int k = 0;
        for (;; k++) {
            bool word = false;
            for (int w = 0; every[w]; w++) word = word || q_is(L, k, every[w]);
            if (!word) break;
        }
        if (k > 0 && (q_is(L, k, "from") || q_is(L, k, "in"))) {
            L->pos += k;
            q->all_cols = true;
        }
    }
    if (!q->count_style && !q->all_cols) {
        for (;;) {
            if (q->nsel >= Q_MAX_ITEMS) { snprintf(L->err, sizeof(L->err), "at most %d columns can be shown", Q_MAX_ITEMS); goto fail; }
            QSel* it = &q->sel[q->nsel];
            int start = L->pos;
            if (q_is(L, 0, "*")) {
                L->pos++;
                it->star = true;
            } else if (q_peek(L, 0)->kind == QT_WORD && q_is(L, 1, "*") && q_peek(L, 0)->text[0] && q_peek(L, 0)->text[strlen(q_peek(L, 0)->text) - 1] == '.') {
                /* student.* */
                snprintf(it->star_table, sizeof(it->star_table), "%.*s", (int)strlen(q_peek(L, 0)->text) - 1, q_peek(L, 0)->text);
                it->star = true;
                L->pos += 2;
            } else {
                bool s_bool = P->no_bool, s_rhs = P->in_rhs, s_cond = P->cond;
                P->no_bool = true;
                P->in_rhs = false;
                P->cond = false;
                it->e = qp_or(P);
                P->no_bool = s_bool;
                P->in_rhs = s_rhs;
                P->cond = s_cond;
                if (!it->e) goto fail;
                /* t.* : a word ending in .* */
                q_text(L, start, L->pos, it->title, sizeof(it->title));
                if (q_take(L, "as")) {
                    QTok* a = q_peek(L, 0);
                    if (a->kind != QT_WORD && a->kind != QT_STR) { snprintf(L->err, sizeof(L->err), "'as' needs a name after it"); goto fail; }
                    EnlngVal av = parse_val_token(a->text);
                    snprintf(it->title, sizeof(it->title), "%s", av.type == ENLNG_VAL_STRING && av.str_val ? av.str_val : a->text);
                    enlng_free_val(&av);
                    L->pos++;
                }
            }
            q->nsel++;
            if (!(q_take(L, ",") || q_take(L, "and"))) break;
        }
        /* "t.*" arrives as the word t.* */
        for (int i = 0; i < q->nsel; i++) {
            QSel* it = &q->sel[i];
            if (it->e && it->e->kind == EK_NAME) {
                size_t n = strlen(it->e->text);
                if (n >= 2 && strcmp(it->e->text + n - 2, ".*") == 0) {
                    snprintf(it->star_table, sizeof(it->star_table), "%.*s", (int)(n - 2), it->e->text);
                    it->star = true;
                    q_free_expr(it->e);
                    it->e = NULL;
                }
            }
        }
        from_next = q_is(L, 0, "from") || (q_is(L, 0, "in") && !q_is(L, 1, "("));
        /* find users where ...: one word and no 'from' is the table */
        if (!from_next && q->nsel == 1 && q->sel[0].e && q->sel[0].e->kind == EK_NAME && q->sel[0].e->mode == NM_COL &&
            !strchr(q->sel[0].e->text, '.') && !q_is(L, 0, ")") && !q_at_compound(L)) {
            QSrc* s = &q->src[0];
            snprintf(s->table, sizeof(s->table), "%s", q->sel[0].e->text);
            snprintf(s->alias, sizeof(s->alias), "%s", s->table);
            q->nsrc = 1;
            q->has_from = true;
            q_free_expr(q->sel[0].e);
            q->sel[0].e = NULL;
            q->nsel = 0;
            q->all_cols = true;
        }
    }

    if (!q->has_from) {
        if (q_is(L, 0, "from") || (q_is(L, 0, "in") && !q_is(L, 1, "("))) {
            L->pos++;
            q->has_from = true;
            QSrc* s = &q->src[q->nsrc];
            if (!qp_source(P, s)) goto fail;
            q->nsrc++;
        } else if (q->all_cols || q->count_style) {
            snprintf(L->err, sizeof(L->err), "expected 'from <table>'");
            goto fail;
        }
    }

    /* joins */
    JoinKind jk;
    for (;;) {
        bool natural = q->has_from && q_is(L, 0, "natural");
        if (natural) L->pos++;
        if (!(q->has_from && q_take_join(L, &jk))) {
            if (natural) { snprintf(L->err, sizeof(L->err), "'natural' needs a join after it: natural join, natural left join ..."); goto fail; }
            break;
        }
        if (q->nsrc >= Q_MAX_SRC) { snprintf(L->err, sizeof(L->err), "at most %d tables can be joined in one query", Q_MAX_SRC); goto fail; }
        QSrc* s = &q->src[q->nsrc];
        s->jk = jk;
        s->natural = natural;
        if (natural && jk == JK_CROSS) { snprintf(L->err, sizeof(L->err), "a cross join pairs every row with every row, so it cannot be natural"); goto fail; }
        if (!qp_source(P, s)) goto fail;
        q->nsrc++;
        if (natural) {
            if (q_is(L, 0, "on") || q_is(L, 0, "using")) { snprintf(L->err, sizeof(L->err), "a natural join matches the columns with the same name, so it has no '%s'", q_peek(L, 0)->text); goto fail; }
        } else if (jk == JK_CROSS) {
            if (q_is(L, 0, "on")) { snprintf(L->err, sizeof(L->err), "a cross join pairs every row with every row, so it has no 'on'"); goto fail; }
        } else if (q_take(L, "on")) {
            s->on = qp_condition(P, NM_SOFT_COL, true);
            if (!s->on) goto fail;
        } else if (q_take(L, "using")) {
            if (!q_take(L, "(") || q_peek(L, 0)->kind != QT_WORD) { snprintf(L->err, sizeof(L->err), "'using' needs a column in brackets: using (id)"); goto fail; }
            snprintf(s->using_col, sizeof(s->using_col), "%s", q_peek(L, 0)->text);
            L->pos++;
            if (!q_take(L, ")")) { snprintf(L->err, sizeof(L->err), "'using (' has no ')'"); goto fail; }
        }
    }

    /* where, group by, having, order by, limit, offset: in any order */
    while (q_peek(L, 0)->kind != QT_END) {
        if (q_is(L, 0, ")") || q_at_compound(L)) break;
        if (q_take(L, "where")) {
            if (q->where) { snprintf(L->err, sizeof(L->err), "only one 'where' is possible; join conditions with 'and' / 'or'"); goto fail; }
            q->where = qp_condition(P, NM_SOFT_LIT, false);
            if (!q->where) goto fail;
        } else if (q_is(L, 0, "group") && q_is(L, 1, "by")) {
            L->pos += 2;
            for (;;) {
                if (q->ngroup >= Q_MAX_GROUP) { snprintf(L->err, sizeof(L->err), "'group by' can name at most %d expressions", Q_MAX_GROUP); goto fail; }
                bool s_bool = P->no_bool;
                P->no_bool = false;
                QExpr* g = qp_add(P);
                P->no_bool = s_bool;
                if (!g) goto fail;
                q->group[q->ngroup++] = g;
                if (!q_take(L, ",")) break;
            }
        } else if (q_take(L, "having")) {
            if (q->having) { snprintf(L->err, sizeof(L->err), "only one 'having' is possible; join conditions with 'and' / 'or'"); goto fail; }
            q->having = qp_condition(P, NM_SOFT_LIT, false);
            if (!q->having) goto fail;
        } else if ((q_is(L, 0, "order") || q_is(L, 0, "sorted") || q_is(L, 0, "sort")) && q_is(L, 1, "by")) {
            L->pos += 2;
            QExpr* es[Q_MAX_ORD];
            bool ds[Q_MAX_ORD];
            int n = 0;
            if (!qp_order_list(P, es, ds, &n, Q_MAX_ORD - q->nord)) goto fail;
            for (int i = 0; i < n; i++) { q->ord[q->nord].e = es[i]; q->ord[q->nord].desc = ds[i]; q->nord++; }
        } else if (q_take(L, "limit")) {
            QTok* t = q_peek(L, 0);
            if (t->kind != QT_WORD || !isdigit((unsigned char)t->text[0])) { snprintf(L->err, sizeof(L->err), "'limit' needs a number"); goto fail; }
            q->limit = atol(t->text);
            L->pos++;
        } else if (q_take(L, "offset") || q_take(L, "skip")) {
            QTok* t = q_peek(L, 0);
            if (t->kind != QT_WORD || !isdigit((unsigned char)t->text[0])) { snprintf(L->err, sizeof(L->err), "'offset' needs a number"); goto fail; }
            q->offset = atol(t->text);
            L->pos++;
        } else {
            snprintf(L->err, sizeof(L->err), "I don't understand '%s' here. After the table can come: a join (inner, left, right, full or cross join; or the marks - <- -> <-> *), where, group by, having, order by, limit, offset, union, intersect, except", q_peek(L, 0)->text);
            goto fail;
        }
    }
    (void)q_word_is_select_end;
    return q;

fail:
    q_free_query(q);
    return NULL;
}

/* [with name as (query), ...] query [union|intersect|except query ...] [order by ...] [limit ...] */
static QQuery* qp_query(QP* P) {
    QLex* L = P->L;
    if (P->depth >= Q_MAX_EXPR_DEPTH) {
        snprintf(L->err, sizeof(L->err), "query or expression is too deeply nested");
        return NULL;
    }
    QQuery* head = NULL;
    QQuery* ctes[Q_MAX_WITH] = {0};
    char names[Q_MAX_WITH][64];
    int nctes = 0;
    bool recursive = false;

    if (q_take(L, "with")) {
        recursive = q_take(L, "recursive");
        for (;;) {
            QTok* t = q_peek(L, 0);
            if (t->kind != QT_WORD || nctes >= Q_MAX_WITH) {
                snprintf(L->err, sizeof(L->err), nctes >= Q_MAX_WITH ? "a 'with' can name at most %d queries" : "'with' needs a name: with big as (find ...)", Q_MAX_WITH);
                goto fail;
            }
            snprintf(names[nctes], sizeof(names[0]), "%s", t->text);
            L->pos++;
            if (!q_take(L, "as") || !q_take(L, "(")) { snprintf(L->err, sizeof(L->err), "'with %s' needs: as (find ...)", names[nctes]); goto fail; }
            QP inner = *P;
            inner.in_rhs = inner.cond = inner.no_bool = inner.no_minus_star = false;
            inner.depth = P->depth + 1;
            ctes[nctes] = qp_query(&inner);
            if (!ctes[nctes]) goto fail;
            nctes++;
            if (!q_take(L, ")")) { snprintf(L->err, sizeof(L->err), "a '(' before a subquery has no ')'"); goto fail; }
            if (!q_take(L, ",")) break;
        }
    }

    head = qp_select(P);
    if (!head) goto fail;
    QQuery* cur = head;
    int op;
    while (q_compound_word(L, &op)) {
        cur->setop = op;
        QQuery* nxt = qp_select(P);
        if (!nxt) goto fail;
        cur->next = nxt;
        cur = nxt;
    }
    if (head->next) {
        /* order by / limit after the last part belong to the whole result */
        for (QQuery* p = head; p->next; p = p->next) {
            if (p->nord || p->offset || p->limit >= 0) {
                snprintf(L->err, sizeof(L->err), "put 'order by' and 'limit' once, after the last query of a union");
                goto fail;
            }
        }
        for (int i = 0; i < cur->nord; i++) head->cord[head->ncord++] = cur->ord[i];
        cur->nord = 0;
        head->climit = cur->limit;
        head->coffset = cur->offset;
        cur->limit = -1;
        cur->offset = 0;
    }
    for (int i = 0; i < nctes; i++) {
        snprintf(head->with[i].name, sizeof(head->with[i].name), "%s", names[i]);
        head->with[i].q = ctes[i];
        head->with[i].rec = recursive;
    }
    head->nwith = nctes;
    return head;

fail:
    q_free_query(head);
    for (int i = 0; i < nctes; i++) q_free_query(ctes[i]);
    return NULL;
}

/* ---- Rows being worked on, and evaluating an expression on them ---- */

/* ---- Looking rows up by value ----
 * Two values that enlng_compare_vals calls equal get the same hash: whole numbers by their value (90, 90.0
 * and "90" alike), text by its letters without case, true and false apart. A number with a fraction cannot be
 * hashed (equal means "within 1e-9" there), and neither can null: those rows are looked at one by one. */
static bool q_val_hash(const EnlngVal* v, uint64_t* out) {
    uint64_t h = 1469598103934665603ULL;
    double d = 0;
    switch (v->type) {
        case ENLNG_VAL_NULL:
            return false;
        case ENLNG_VAL_BOOL:
            *out = v->bool_val ? 0x9e3779b97f4a7c15ULL : 0x7f4a7c159e3779b9ULL;
            return true;
        case ENLNG_VAL_INT:
            d = (double)v->int_val;
            if (d > 9e15 || d < -9e15) { h ^= (uint64_t)v->int_val; *out = h * 1099511628211ULL; return true; }
            break;
        case ENLNG_VAL_DOUBLE:
            d = v->double_val;
            break;
        case ENLNG_VAL_STRING: {
            const char* t = v->str_val ? v->str_val : "";
            char* end = NULL;
            double ds = strtod(t, &end);
            if (*t && end && *end == '\0') { d = ds; break; }      /* "90" is the number 90 */
            for (const char* c = t; *c; c++) { h ^= (uint64_t)(unsigned char)tolower((unsigned char)*c); h *= 1099511628211ULL; }
            *out = h ^ 0x5bd1e995ULL;
            return true;
        }
    }
    if (!(d == d) || d > 9e15 || d < -9e15 || d != (double)(int64_t)d) return false;
    int64_t i = (int64_t)d;
    uint64_t x = (uint64_t)i * 0x9e3779b97f4a7c15ULL;
    *out = x ^ (x >> 29) ^ 0x2545f4914f6cdd1dULL;
    return true;
}

/* items (row numbers) chained by hash; an item can be added again with a new hash, and stale ones are told
   apart by comparing the values themselves */
typedef struct QHashS {
    int64_t* head;              /* nb buckets: the newest item, or -1 */
    int64_t* next;              /* per entry: the next entry in the bucket, or -1 */
    int64_t* item;              /* per entry: the row number */
    uint64_t* hv;               /* per entry: its hash */
    size_t nb, n, cap;
    bool usable;                /* false: some value could not be hashed, so every row must be looked at */
} QHash;

static void qh_free(QHash* H) {
    if (!H) return;
    free(H->head); free(H->next); free(H->item); free(H->hv);
    free(H);
}

static void qh_rehash(QHash* H, size_t nb) {
    free(H->head);
    H->head = (int64_t*)malloc(nb * sizeof(int64_t));
    for (size_t i = 0; i < nb; i++) H->head[i] = -1;
    H->nb = nb;
    for (size_t e = 0; e < H->n; e++) {
        size_t b = (size_t)(H->hv[e] & (nb - 1));
        H->next[e] = H->head[b];
        H->head[b] = (int64_t)e;
    }
}

static QHash* qh_new(size_t expect) {
    QHash* H = (QHash*)calloc(1, sizeof(QHash));
    H->usable = true;
    H->cap = expect < 16 ? 16 : expect;
    H->next = (int64_t*)malloc(H->cap * sizeof(int64_t));
    H->item = (int64_t*)malloc(H->cap * sizeof(int64_t));
    H->hv = (uint64_t*)malloc(H->cap * sizeof(uint64_t));
    size_t nb = 16;
    while (nb < H->cap * 2) nb <<= 1;
    qh_rehash(H, nb);
    return H;
}

static void qh_add(QHash* H, int64_t item, uint64_t h) {
    if (H->n >= H->cap) {
        H->cap *= 2;
        H->next = (int64_t*)realloc(H->next, H->cap * sizeof(int64_t));
        H->item = (int64_t*)realloc(H->item, H->cap * sizeof(int64_t));
        H->hv = (uint64_t*)realloc(H->hv, H->cap * sizeof(uint64_t));
    }
    size_t e = H->n++;
    H->item[e] = item;
    H->hv[e] = h;
    size_t b = (size_t)(h & (H->nb - 1));
    H->next[e] = H->head[b];
    H->head[b] = (int64_t)e;
    if (H->n * 2 > H->nb) qh_rehash(H, H->nb * 2);
}

/* the entries with hash h: start with qh_first, go on with qh_next; -1 at the end. Use H->item[e]. */
static int64_t qh_scan(const QHash* H, int64_t e, uint64_t h) {
    while (e >= 0 && H->hv[e] != h) e = H->next[e];
    return e;
}
static int64_t qh_first(const QHash* H, uint64_t h) { return qh_scan(H, H->head[h & (H->nb - 1)], h); }
static int64_t qh_next(const QHash* H, int64_t e, uint64_t h) { return qh_scan(H, H->next[e], h); }

/* several columns as one hash; false if one of them cannot be hashed */
static bool q_vals_hash(const EnlngVal* cells, const int* cols, int n, uint64_t* out) {
    uint64_t h = 0x84222325cbf29ce4ULL;
    for (int k = 0; k < n; k++) {
        uint64_t one;
        if (!q_val_hash(&cells[cols[k]], &one)) return false;
        h = (h ^ one) * 0x100000001b3ULL;
        h ^= h >> 31;
    }
    *out = h;
    return true;
}

/* rows being worked on: every column is named table.column */
typedef struct QSetS {
    int ncols;
    char names[Q_MAX_COLS][130];
    EnlngVal** rows;
    size_t nrows, cap;
    QHash* hash1;               /* the rows by the value of their first column, made when 'in (...)' needs it */
} QSet;

static QSet* qs_new(void) {
    return (QSet*)calloc(1, sizeof(QSet));
}

static void q_set_add(QSet* S, EnlngVal* row) {
    if (S->nrows >= S->cap) {
        S->cap = S->cap ? S->cap * 2 : 16;
        S->rows = (EnlngVal**)realloc(S->rows, S->cap * sizeof(EnlngVal*));
    }
    S->rows[S->nrows++] = row;
}

static void q_set_clear(QSet* S) {
    for (size_t r = 0; r < S->nrows; r++) {
        if (!S->rows[r]) continue;
        for (int c = 0; c < S->ncols; c++) enlng_free_val(&S->rows[r][c]);
        free(S->rows[r]);
    }
    free(S->rows);
    S->rows = NULL;
    S->nrows = S->cap = 0;
}

static void q_set_free(QSet* S) {
    if (!S) return;
    q_set_clear(S);
    qh_free(S->hash1);
    free(S);
}

static void q_free_set_cache(struct QSetS* s) {
    q_set_free(s);
}

static EnlngVal* q_row_new(int n) {
    return (EnlngVal*)malloc((n ? n : 1) * sizeof(EnlngVal));
}

static const char* q_short(const char* name) {
    const char* dot = strchr(name, '.');
    return dot ? dot + 1 : name;
}

/* the place of a column: "marks" or "student.marks"; -1 if none, -2 if more than one table has it */
static int q_find_col(const QSet* S, const char* name) {
    for (int c = 0; c < S->ncols; c++) {
        if (str_ci_cmp(S->names[c], name) == 0) return c;
    }
    if (strchr(name, '.')) return -1;
    int found = -1;
    for (int c = 0; c < S->ncols; c++) {
        if (str_ci_cmp(q_short(S->names[c]), name) == 0) {
            if (found >= 0) return -2;
            found = c;
        }
    }
    return found;
}

static void q_col_error(const QSet* S, const char* name, int place, char* err, size_t n) {
    if (place == -2) {
        snprintf(err, n, "more than one table has a column '%s'; write it as table.%s", name, name);
        return;
    }
    /* one table: its columns by their short names */
    bool one_table = true;
    size_t plen = S->ncols ? (size_t)(q_short(S->names[0]) - S->names[0]) : 0;
    for (int c = 1; c < S->ncols; c++) one_table = one_table && strncmp(S->names[c], S->names[0], plen) == 0;
    const char* shorts[Q_MAX_COLS];
    for (int c = 0; c < S->ncols; c++) shorts[c] = q_short(S->names[c]);
    const char* guess = q_near(strchr(name, '.') ? strchr(name, '.') + 1 : name, shorts, S->ncols);
    size_t k = (size_t)snprintf(err, n, "there is no column '%s'.", name);
    if (guess && k < n) k += (size_t)snprintf(err + k, n - k, " Did you mean '%s'?", guess);
    if (k < n) k += (size_t)snprintf(err + k, n - k, " The columns are:");
    for (int c = 0; c < S->ncols && k < n; c++) k += (size_t)snprintf(err + k, n - k, " %s", one_table ? q_short(S->names[c]) : S->names[c]);
}

typedef struct {
    EnlngDatabase* db;
    bool print;
    char err[300];
    bool err_printed;
    struct { const char* name; QQuery* q; struct QSetS* rows; } ctes[32];   /* rows: a recursive one, worked out */
    int nctes;
    int outer_hits;             /* how many names a subquery took from the row outside it */
    int depth;
} QRun;

typedef struct QEnv {
    const QSet* set;
    EnlngVal* row;
    EnlngVal** grp;             /* the rows of the current group, for sum(), count() ... */
    size_t ngrp;
    bool has_grp;
    size_t unit;                /* which row or group, for window functions */
    const struct QEnv* outer;
    QRun* R;
} QEnv;

static void q_run_error(QRun* R, const char* fmt, const char* a, const char* b) {
    if (R->err[0]) return;
    snprintf(R->err, sizeof(R->err), fmt, a, b);
}

static bool q_exec(QRun* R, QQuery* q, const QEnv* outer, QSet* out);
static EnlngVal q_eval(const QEnv* E, QExpr* e);

/* ---- values ---- */
static bool q_num(const EnlngVal* v, double* d, bool* is_int, int64_t* iv) {
    if (v->type == ENLNG_VAL_INT) { *d = (double)v->int_val; *iv = v->int_val; *is_int = true; return true; }
    if (v->type == ENLNG_VAL_DOUBLE) { *d = v->double_val; *iv = (int64_t)v->double_val; *is_int = false; return true; }
    if (v->type == ENLNG_VAL_STRING && v->str_val && *v->str_val) {
        char* end = NULL;
        long long l = strtoll(v->str_val, &end, 10);
        if (*end == '\0') { *d = (double)l; *iv = l; *is_int = true; return true; }
        double x = strtod(v->str_val, &end);
        if (*end == '\0') { *d = x; *iv = (int64_t)x; *is_int = false; return true; }
    }
    return false;
}

static void q_val_text(const EnlngVal* v, char* buf, size_t n) {
    if (v->type == ENLNG_VAL_INT) snprintf(buf, n, "%lld", (long long)v->int_val);
    else if (v->type == ENLNG_VAL_DOUBLE) snprintf(buf, n, "%g", v->double_val);
    else if (v->type == ENLNG_VAL_STRING) snprintf(buf, n, "%s", v->str_val ? v->str_val : "");
    else if (v->type == ENLNG_VAL_BOOL) snprintf(buf, n, "%s", v->bool_val ? "true" : "false");
    else snprintf(buf, n, "null");
}

static bool q_truth(const EnlngVal* v) {
    switch (v->type) {
        case ENLNG_VAL_BOOL: return v->bool_val;
        case ENLNG_VAL_INT: return v->int_val != 0;
        case ENLNG_VAL_DOUBLE: return v->double_val != 0;
        case ENLNG_VAL_STRING: return v->str_val && *v->str_val && str_ci_cmp(v->str_val, "false") != 0;
        default: return false;
    }
}

static bool q_vals_equal(const EnlngVal* a, const EnlngVal* b) {
    if (a->type == ENLNG_VAL_NULL || b->type == ENLNG_VAL_NULL) return a->type == b->type;
    return enlng_compare_vals(a, b) == 0;
}

/* a name: the column in the current row, else in the row outside (for a subquery) */
static const EnlngVal* q_lookup(const QEnv* E, const char* name, int* status) {
    int depth = 0;
    for (const QEnv* e = E; e; e = e->outer, depth++) {
        if (!e->set || !e->row) continue;
        int ci = q_find_col(e->set, name);
        if (ci >= 0) {
            if (depth > 0) E->R->outer_hits++;
            return &e->row[ci];
        }
        if (ci == -2) { *status = -2; return NULL; }
    }
    *status = -1;
    return NULL;
}

static EnlngVal q_arith(QRun* R, int op, const EnlngVal* a, const EnlngVal* b) {
    if (a->type == ENLNG_VAL_NULL || b->type == ENLNG_VAL_NULL) return enlng_null();
    double da, db;
    bool ia, ib;
    int64_t la, lb;
    bool na = q_num(a, &da, &ia, &la), nb = q_num(b, &db, &ib, &lb);
    /* two texts are joined, even when both look like numbers: "80" + "1" is "801" */
    if (op == '+' && a->type == ENLNG_VAL_STRING && b->type == ENLNG_VAL_STRING) na = false;
    if (op == '|') na = false;              /* a || b always joins, as in SQL */
    if (!(na && nb)) {
        if (op == '+' || op == '|') {
            /* text + text (or a word and a number) joins them */
            /* any length: a text is taken as it is, a number is written out */
            char xn[64], yn[64];
            const char* x = a->type == ENLNG_VAL_STRING ? (a->str_val ? a->str_val : "") : (q_val_text(a, xn, sizeof(xn)), xn);
            const char* y = b->type == ENLNG_VAL_STRING ? (b->str_val ? b->str_val : "") : (q_val_text(b, yn, sizeof(yn)), yn);
            size_t lx = strlen(x), ly = strlen(y);
            char* z = (char*)malloc(lx + ly + 1);
            if (!z) return enlng_null();
            memcpy(z, x, lx);
            memcpy(z + lx, y, ly + 1);
            EnlngVal out = enlng_str(z);
            free(z);
            return out;
        }
        char o[2] = {(char)op, 0};
        q_run_error(R, "cannot work out '%s' on text that is not a number (use + to join texts, or check the column)", o, "");
        return enlng_null();
    }
    bool both_int = ia && ib;
    switch (op) {
        case '+': return both_int ? enlng_int(la + lb) : enlng_double(da + db);
        case '-': return both_int ? enlng_int(la - lb) : enlng_double(da - db);
        case '*': return both_int ? enlng_int(la * lb) : enlng_double(da * db);
        case '/':
            if (db == 0) { q_run_error(R, "division by zero%s%s", "", ""); return enlng_null(); }
            if (both_int && la % lb == 0) return enlng_int(la / lb);
            return enlng_double(da / db);
        case '%':
            if (db == 0) { q_run_error(R, "division by zero%s%s", "", ""); return enlng_null(); }
            return both_int ? enlng_int(la % lb) : enlng_double(fmod(da, db));
    }
    return enlng_null();
}

/* ---- dates: YYYY-MM-DD with an optional time ---- */
static bool q_parse_date(const char* s, int* y, int* m, int* d) {
    if (!s) return false;
    int n = 0;
    if (sscanf(s, "%d-%d-%d%n", y, m, d, &n) != 3) return false;
    if (*m < 1 || *m > 12 || *d < 1 || *d > 31) return false;
    return true;
}

static long q_days(int y, int m, int d) {
    y -= m <= 2;
    long era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (long)doe - 719468;
}

static bool q_is_date_text(const char* s) {
    int y, m, d, n = 0;
    if (!s || sscanf(s, "%d-%d-%d%n", &y, &m, &d, &n) != 3 || n < 8) return false;
    static const int days[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (y < 1 || m < 1 || m > 12 || d < 1 || d > days[m - 1]) return false;
    if (m == 2 && d == 29 && !((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return false;
    const char* rest = s + n;
    if (*rest == '\0') return true;
    if (*rest != ' ' && *rest != 'T') return false;
    int hh = 0, mm = 0, ss = 0, k = 0;
    int got = sscanf(rest + 1, "%d:%d%n", &hh, &mm, &k);
    if (got != 2 || hh < 0 || hh > 23 || mm < 0 || mm > 59) return false;
    const char* tail = rest + 1 + k;
    if (*tail == ':') {
        int k2 = 0;
        if (sscanf(tail + 1, "%d%n", &ss, &k2) != 1 || ss < 0 || ss > 59) return false;
        tail += 1 + k2;
    }
    return *tail == '\0';
}

/* ---- functions ---- */

/* a value written out as text, of any length; free() it */
static char* q_text_dup(const EnlngVal* v) {
    if (v->type == ENLNG_VAL_STRING) return strdup(v->str_val ? v->str_val : "");
    char b[64];
    q_val_text(v, b, sizeof(b));
    return strdup(b);
}

/* a text value made from a buffer that is then freed */
static EnlngVal q_str_take(char* t) {
    if (!t) return enlng_null();
    EnlngVal v = enlng_str(t);
    free(t);
    return v;
}

/* ---- moments in time, JSON and bytes ------------------------------------------------------------------------
 * A timestamp column keeps a moment as "YYYY-MM-DD HH:MM:SSZ" (in UTC, and saying so). Text with a zone after it (Z, UTC, +05:30,
 * -0800) is turned to UTC; text without one is read in the zone of 'set time zone' (UTC unless it was set, so a
 * script that never sets one keeps what it writes). Zones are offsets from UTC, or 'local' (the computer's,
 * with its summer time); names like Asia/Kolkata are not known (there is no list of them on every computer).
 * A json column keeps text that is JSON. A blob column keeps bytes, written as 0x and two hex digits a byte. */

static int q_zone_min = 0;          /* the offset of 'set time zone', in minutes */
static bool q_zone_local = false;   /* 'set time zone local' */

/* the date of a day number (days since 1970-01-01) */
static void q_civil(long z, int* y, int* m, int* d) {
    z += 719468;
    long era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long yy = (long)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yy + (*m <= 2));
}

/* the offset of the computer's zone from UTC at a moment, in minutes */
static int q_local_offset(int64_t secs) {
    time_t t = (time_t)secs;
    struct tm lt, gt;
    struct tm* p = localtime(&t);
    if (!p) return 0;
    lt = *p;
    p = gmtime(&t);
    if (!p) return 0;
    gt = *p;
    long a = q_days(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday) * 1440L + lt.tm_hour * 60 + lt.tm_min;
    long b = q_days(gt.tm_year + 1900, gt.tm_mon + 1, gt.tm_mday) * 1440L + gt.tm_hour * 60 + gt.tm_min;
    return (int)(a - b);
}

/* a zone written as text: UTC, Z, GMT, local, +05:30, -8, +0530; *local for 'local' */
static bool q_parse_zone(const char* s, int* minutes, bool* local) {
    while (isspace((unsigned char)*s)) s++;
    *local = false;
    *minutes = 0;
    if (str_ci_cmp(s, "utc") == 0 || str_ci_cmp(s, "z") == 0 || str_ci_cmp(s, "gmt") == 0) return true;
    if (str_ci_cmp(s, "local") == 0) { *local = true; return true; }
    if (*s != '+' && *s != '-') return false;
    int sign = *s == '-' ? -1 : 1;
    s++;
    int hh = 0, mm = 0, digits = 0;
    while (isdigit((unsigned char)*s) && digits < 2) { hh = hh * 10 + (*s - '0'); s++; digits++; }
    if (digits == 0) return false;
    if (*s == ':') s++;
    if (isdigit((unsigned char)*s)) {
        if (!isdigit((unsigned char)s[1])) return false;
        mm = (s[0] - '0') * 10 + (s[1] - '0');
        s += 2;
    }
    while (isspace((unsigned char)*s)) s++;
    if (*s || hh > 14 || mm > 59) return false;
    *minutes = sign * (hh * 60 + mm);
    return true;
}

/* the parts of a written moment: date, time (if there is one) and where the zone starts (NULL: none) */
static bool q_moment_parts(const char* s, int* y, int* mo, int* d, int* hh, int* mi, int* ss, bool* has_time, const char** zone) {
    int n = 0;
    *hh = *mi = *ss = 0;
    *has_time = false;
    *zone = NULL;
    while (isspace((unsigned char)*s)) s++;
    if (sscanf(s, "%d-%d-%d%n", y, mo, d, &n) != 3 || n < 8) return false;
    static const int days[] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (*y < 1 || *mo < 1 || *mo > 12 || *d < 1 || *d > days[*mo - 1]) return false;
    if (*mo == 2 && *d == 29 && !((*y % 4 == 0 && *y % 100 != 0) || *y % 400 == 0)) return false;
    const char* p = s + n;
    if ((*p == ' ' || *p == 'T' || *p == 't') && isdigit((unsigned char)p[1])) {
        int k = 0;
        if (sscanf(p + 1, "%d:%d%n", hh, mi, &k) != 2 || *hh < 0 || *hh > 23 || *mi < 0 || *mi > 59) return false;
        p += 1 + k;
        if (*p == ':') {
            int k2 = 0;
            if (sscanf(p + 1, "%d%n", ss, &k2) != 1 || *ss < 0 || *ss > 59) return false;
            p += 1 + k2;
            if (*p == '.') { p++; while (isdigit((unsigned char)*p)) p++; }   /* parts of a second are dropped */
        }
        *has_time = true;
    }
    while (*p == ' ') p++;
    if (*p) {
        int zm; bool zl;
        if (!q_parse_zone(p, &zm, &zl)) return false;
        *zone = p;
    }
    return true;
}

/* seconds since 1970-01-01 00:00 UTC of a written moment */
static bool q_parse_moment(const char* s, int64_t* out) {
    int y, mo, d, hh, mi, ss;
    bool has_time;
    const char* zone;
    if (!s || !q_moment_parts(s, &y, &mo, &d, &hh, &mi, &ss, &has_time, &zone)) return false;
    int64_t wall = (int64_t)q_days(y, mo, d) * 86400 + hh * 3600 + mi * 60 + ss;
    int zm = q_zone_min;
    bool zl = q_zone_local;
    if (zone) q_parse_zone(zone, &zm, &zl);
    if (zl) {
        /* the offset that holds at that wall time: guessed from the wall time, then checked once */
        int off = q_local_offset(wall);
        off = q_local_offset(wall - off * 60);
        zm = off;
    }
    *out = wall - (int64_t)zm * 60;
    return true;
}

/* a moment as text in a zone of 'minutes' from UTC; with_zone adds it (+05:30, or Z for UTC) */
static void q_fmt_moment(int64_t secs, int minutes, bool with_zone, char* buf, size_t n) {
    int64_t w = secs + (int64_t)minutes * 60;
    int64_t day = w >= 0 ? w / 86400 : -((-w + 86399) / 86400);
    int64_t rest = w - day * 86400;
    int y, m, d;
    q_civil((long)day, &y, &m, &d);
    int k = snprintf(buf, n, "%04d-%02d-%02d %02d:%02d:%02d", y, m, d, (int)(rest / 3600), (int)(rest % 3600 / 60), (int)(rest % 60));
    if (with_zone && k > 0 && (size_t)k < n) {
        if (minutes == 0) snprintf(buf + k, n - (size_t)k, "Z");
        else snprintf(buf + k, n - (size_t)k, "%c%02d:%02d", minutes < 0 ? '-' : '+', abs(minutes) / 60, abs(minutes) % 60);
    }
}

/* ---- JSON: checked by a small reader, and looked into by a path like a.b[2] ---- */
static const char* qj_ws(const char* p) { while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++; return p; }

/* the end of the JSON value at p, or NULL when it is not one */
static const char* qj_value(const char* p, int depth) {
    if (depth > 200) return NULL;
    p = qj_ws(p);
    if (*p == '{' || *p == '[') {
        char close = *p == '{' ? '}' : ']';
        bool obj = *p == '{';
        p = qj_ws(p + 1);
        if (*p == close) return p + 1;
        for (;;) {
            if (obj) {
                p = qj_ws(p);
                if (*p != '"') return NULL;
                p = qj_value(p, depth + 1);
                if (!p) return NULL;
                p = qj_ws(p);
                if (*p != ':') return NULL;
                p++;
            }
            p = qj_value(p, depth + 1);
            if (!p) return NULL;
            p = qj_ws(p);
            if (*p == ',') { p++; continue; }
            if (*p == close) return p + 1;
            return NULL;
        }
    }
    if (*p == '"') {
        p++;
        while (*p && *p != '"') {
            if ((unsigned char)*p < 0x20) return NULL;
            if (*p == '\\') {
                p++;
                if (*p == 'u') { for (int i = 1; i <= 4; i++) if (!isxdigit((unsigned char)p[i])) return NULL; p += 5; continue; }
                if (!strchr("\"\\/bfnrt", *p) || !*p) return NULL;
            }
            p++;
        }
        return *p == '"' ? p + 1 : NULL;
    }
    if (*p == '-' || isdigit((unsigned char)*p)) {
        if (*p == '-') p++;
        if (*p == '0') p++;
        else if (isdigit((unsigned char)*p)) while (isdigit((unsigned char)*p)) p++;
        else return NULL;
        if (*p == '.') { p++; if (!isdigit((unsigned char)*p)) return NULL; while (isdigit((unsigned char)*p)) p++; }
        if (*p == 'e' || *p == 'E') {
            p++;
            if (*p == '+' || *p == '-') p++;
            if (!isdigit((unsigned char)*p)) return NULL;
            while (isdigit((unsigned char)*p)) p++;
        }
        return p;
    }
    if (strncmp(p, "true", 4) == 0) return p + 4;
    if (strncmp(p, "false", 5) == 0) return p + 5;
    if (strncmp(p, "null", 4) == 0) return p + 4;
    return NULL;
}

static bool qj_valid(const char* s) {
    const char* e = qj_value(s, 0);
    return e && *qj_ws(e) == '\0';
}

/* the text of a JSON string (without its quotes, escapes read); free() it */
static char* qj_string(const char* p, const char* end) {
    char* out = (char*)malloc((size_t)(end - p) + 1);
    size_t k = 0;
    for (p++; p < end - 1; p++) {
        if (*p != '\\') { out[k++] = *p; continue; }
        p++;
        switch (*p) {
            case 'n': out[k++] = '\n'; break;
            case 't': out[k++] = '\t'; break;
            case 'r': out[k++] = '\r'; break;
            case 'b': out[k++] = '\b'; break;
            case 'f': out[k++] = '\f'; break;
            case 'u': {
                unsigned cp = 0;
                for (int i = 1; i <= 4; i++) { char c = p[i]; cp = cp * 16 + (unsigned)(isdigit((unsigned char)c) ? c - '0' : (tolower((unsigned char)c) - 'a' + 10)); }
                p += 4;
                /* a pair for a character past FFFF */
                if (cp >= 0xD800 && cp < 0xDC00 && p[1] == '\\' && p[2] == 'u') {
                    unsigned lo = 0;
                    bool ok = true;
                    for (int i = 3; i <= 6; i++) { char c = p[i]; if (!isxdigit((unsigned char)c)) { ok = false; break; } lo = lo * 16 + (unsigned)(isdigit((unsigned char)c) ? c - '0' : (tolower((unsigned char)c) - 'a' + 10)); }
                    if (ok && lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); p += 6; }
                }
                if (cp == 0) cp = '?';
                if (cp < 0x80) out[k++] = (char)cp;
                else if (cp < 0x800) { out[k++] = (char)(0xC0 | (cp >> 6)); out[k++] = (char)(0x80 | (cp & 0x3F)); }
                else if (cp < 0x10000) { out[k++] = (char)(0xE0 | (cp >> 12)); out[k++] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[k++] = (char)(0x80 | (cp & 0x3F)); }
                else { out[k++] = (char)(0xF0 | (cp >> 18)); out[k++] = (char)(0x80 | ((cp >> 12) & 0x3F)); out[k++] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[k++] = (char)(0x80 | (cp & 0x3F)); }
                break;
            }
            default: out[k++] = *p; break;
        }
    }
    out[k] = '\0';
    return out;
}

/* follows a path (a.b[2].c, or $.a.b; a key in quotes may hold dots) from the value at p; NULL if it is not there.
   *end is set to the end of the value found. */
static const char* qj_find(const char* p, const char* path, const char** end) {
    p = qj_ws(p);
    if (*path == '$') path++;
    while (*path) {
        if (*path == '.') { path++; continue; }
        if (*path == '[') {
            char* stop = NULL;
            long idx = strtol(path + 1, &stop, 10);
            if (!stop || *stop != ']' || idx < 0) return NULL;
            path = stop + 1;
            if (*p != '[') return NULL;
            p = qj_ws(p + 1);
            if (*p == ']') return NULL;
            for (long i = 0;; i++) {
                const char* e = qj_value(p, 0);
                if (!e) return NULL;
                if (i == idx) break;
                p = qj_ws(e);
                if (*p != ',') return NULL;
                p = qj_ws(p + 1);
            }
            continue;
        }
        char key[256];
        size_t kl = 0;
        if (*path == '"') {
            path++;
            while (*path && *path != '"' && kl + 1 < sizeof(key)) key[kl++] = *path++;
            if (*path == '"') path++;
        } else {
            while (*path && *path != '.' && *path != '[' && kl + 1 < sizeof(key)) key[kl++] = *path++;
        }
        key[kl] = '\0';
        if (*p != '{') return NULL;
        p = qj_ws(p + 1);
        bool found = false;
        while (*p == '"') {
            const char* ke = qj_value(p, 0);
            if (!ke) return NULL;
            char* name = qj_string(p, ke);
            bool same = strcmp(name, key) == 0;
            free(name);
            p = qj_ws(ke);
            if (*p != ':') return NULL;
            p = qj_ws(p + 1);
            if (same) { found = true; break; }
            const char* ve = qj_value(p, 0);
            if (!ve) return NULL;
            p = qj_ws(ve);
            if (*p == ',') p = qj_ws(p + 1);
        }
        if (!found) return NULL;
    }
    const char* e = qj_value(p, 0);
    if (!e) return NULL;
    *end = e;
    return p;
}

/* the JSON value from p to end as a value of the engine: a number, text, true/false, null, or JSON text */
static EnlngVal qj_to_val(const char* p, const char* end) {
    if (*p == '"') return q_str_take(qj_string(p, end));
    if (strncmp(p, "true", 4) == 0) return enlng_bool(true);
    if (strncmp(p, "false", 5) == 0) return enlng_bool(false);
    if (strncmp(p, "null", 4) == 0) return enlng_null();
    char* t = (char*)malloc((size_t)(end - p) + 1);
    memcpy(t, p, (size_t)(end - p));
    t[end - p] = '\0';
    if (*p == '-' || isdigit((unsigned char)*p)) {
        bool frac = strpbrk(t, ".eE") != NULL;
        EnlngVal v = frac ? enlng_double(strtod(t, NULL)) : enlng_int((int64_t)strtoll(t, NULL, 10));
        free(t);
        return v;
    }
    return q_str_take(t);
}

static const char* qj_type(const char* p) {
    p = qj_ws(p);
    if (*p == '{') return "object";
    if (*p == '[') return "array";
    if (*p == '"') return "string";
    if (*p == 't' || *p == 'f') return "boolean";
    if (*p == 'n') return "null";
    return "number";
}

/* ---- bytes: 0x and two hex digits a byte ---- */
static bool q_is_hex_bytes(const char* s) {
    if (!s || s[0] != '0' || (s[1] != 'x' && s[1] != 'X')) return false;
    size_t n = 0;
    for (const char* p = s + 2; *p; p++, n++) if (!isxdigit((unsigned char)*p)) return false;
    return n % 2 == 0;
}

/* bytes as 0x... text; free() it */
static char* q_bytes_hex(const unsigned char* b, size_t n) {
    static const char* hx = "0123456789ABCDEF";
    char* out = (char*)malloc(n * 2 + 3);
    out[0] = '0';
    out[1] = 'x';
    for (size_t i = 0; i < n; i++) { out[2 + i * 2] = hx[b[i] >> 4]; out[3 + i * 2] = hx[b[i] & 15]; }
    out[n * 2 + 2] = '\0';
    return out;
}

/* the bytes of 0x... text; free() them; *n is how many */
static unsigned char* q_hex_bytes(const char* s, size_t* n) {
    size_t l = strlen(s + 2) / 2;
    unsigned char* b = (unsigned char*)malloc(l + 1);
    for (size_t i = 0; i < l; i++) {
        char c1 = s[2 + i * 2], c2 = s[3 + i * 2];
        int h = isdigit((unsigned char)c1) ? c1 - '0' : tolower((unsigned char)c1) - 'a' + 10;
        int lo = isdigit((unsigned char)c2) ? c2 - '0' : tolower((unsigned char)c2) - 'a' + 10;
        b[i] = (unsigned char)(h * 16 + lo);
    }
    b[l] = 0;
    *n = l;
    return b;
}

static const char q_b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

/* the functions of this part; false when f is not one of them */
static bool q_func_more(QRun* R, const char* f, EnlngVal* a, int n, EnlngVal* out) {
    char buf[160];
    *out = enlng_null();
    if (strcmp(f, "utc_now") == 0) {
        q_fmt_moment((int64_t)time(NULL), 0, false, buf, sizeof(buf));
        *out = enlng_str(buf);
        return true;
    }
    if (strcmp(f, "json_valid") == 0) {
        if (n != 1) { q_run_error(R, "json_valid needs 1 value%s", "", ""); return true; }
        if (a[0].type == ENLNG_VAL_NULL) return true;
        char* t = q_text_dup(&a[0]);
        *out = enlng_bool(qj_valid(t));
        free(t);
        return true;
    }
    bool mine = strcmp(f, "in_zone") == 0 || strcmp(f, "hour") == 0 || strcmp(f, "minute") == 0 || strcmp(f, "second") == 0 ||
                strcmp(f, "date_add") == 0 || strcmp(f, "seconds_between") == 0 || strcmp(f, "json_get") == 0 ||
                strcmp(f, "json_type") == 0 || strcmp(f, "json_length") == 0 || strcmp(f, "hex") == 0 || strcmp(f, "unhex") == 0 ||
                strcmp(f, "to_base64") == 0 || strcmp(f, "from_base64") == 0 || strcmp(f, "octet_length") == 0;
    if (!mine) return false;
    for (int i = 0; i < n; i++) if (a[i].type == ENLNG_VAL_NULL) return true;
    if (strcmp(f, "in_zone") == 0) {
        if (n != 2) { q_run_error(R, "in_zone needs: in_zone(moment, '+05:30')%s", "", ""); return true; }
        char* m = q_text_dup(&a[0]);
        char* z = q_text_dup(&a[1]);
        int64_t secs;
        int zm;
        bool zl;
        if (!q_parse_moment(m, &secs)) q_run_error(R, "'%s' is not a moment; write it like 2024-03-15 10:30:00", m, "");
        else if (!q_parse_zone(z, &zm, &zl)) q_run_error(R, "'%s' is not a zone; write UTC, local, or an offset like +05:30 (names like Asia/Kolkata are not known)", z, "");
        else {
            if (zl) zm = q_local_offset(secs);
            q_fmt_moment(secs, zm, true, buf, sizeof(buf));
            *out = enlng_str(buf);
        }
        free(m);
        free(z);
        return true;
    }
    if (strcmp(f, "hour") == 0 || strcmp(f, "minute") == 0 || strcmp(f, "second") == 0) {
        if (n != 1) { q_run_error(R, "%s needs 1 value", f, ""); return true; }
        char* m = q_text_dup(&a[0]);
        int y, mo, d, hh, mi, ss;
        bool ht;
        const char* zone;
        if (!q_moment_parts(m, &y, &mo, &d, &hh, &mi, &ss, &ht, &zone)) q_run_error(R, "'%s' is not a moment; write it like 2024-03-15 10:30:00", m, "");
        else *out = enlng_int(f[0] == 'h' ? hh : f[0] == 'm' ? mi : ss);
        free(m);
        return true;
    }
    if (strcmp(f, "seconds_between") == 0) {
        if (n != 2) { q_run_error(R, "seconds_between needs 2 moments%s", "", ""); return true; }
        char* m1 = q_text_dup(&a[0]);
        char* m2 = q_text_dup(&a[1]);
        int64_t s1, s2;
        if (!q_parse_moment(m1, &s1) || !q_parse_moment(m2, &s2)) q_run_error(R, "seconds_between needs moments like 2024-03-15 10:30:00%s", "", "");
        else *out = enlng_int(s1 - s2);
        free(m1);
        free(m2);
        return true;
    }
    if (strcmp(f, "date_add") == 0) {
        if (n != 3) { q_run_error(R, "date_add needs: date_add(date, count, 'day')%s", "", ""); return true; }
        char* m = q_text_dup(&a[0]);
        char* unit = q_text_dup(&a[2]);
        double dd; bool ii; int64_t k;
        int y, mo, d, hh, mi, ss;
        bool ht;
        const char* zone;
        size_t ul = strlen(unit);
        if (ul > 1 && (unit[ul - 1] == 's' || unit[ul - 1] == 'S')) unit[ul - 1] = '\0';
        if (!q_num(&a[1], &dd, &ii, &k) || !ii) q_run_error(R, "date_add needs a whole number to add%s", "", "");
        else if (!q_moment_parts(m, &y, &mo, &d, &hh, &mi, &ss, &ht, &zone)) q_run_error(R, "'%s' is not a date; write it like 2024-03-15", m, "");
        else {
            int64_t step = 0;
            bool months = false;
            if (str_ci_cmp(unit, "second") == 0) step = 1;
            else if (str_ci_cmp(unit, "minute") == 0) step = 60;
            else if (str_ci_cmp(unit, "hour") == 0) step = 3600;
            else if (str_ci_cmp(unit, "day") == 0) step = 86400;
            else if (str_ci_cmp(unit, "week") == 0) step = 7 * 86400;
            else if (str_ci_cmp(unit, "month") == 0) { months = true; step = 1; }
            else if (str_ci_cmp(unit, "year") == 0) { months = true; step = 12; }
            if (!step) q_run_error(R, "'%s' is not a unit; use second, minute, hour, day, week, month or year", unit, "");
            else {
                if (months) {
                    int64_t total = (int64_t)y * 12 + (mo - 1) + k * step;
                    y = (int)(total / 12);
                    mo = (int)(total % 12) + 1;
                    static const int dim[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
                    int last = dim[mo - 1] + (mo == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0));
                    if (d > last) d = last;     /* January 31 and a month: the end of February */
                } else {
                    int64_t w = (int64_t)q_days(y, mo, d) * 86400 + hh * 3600 + mi * 60 + ss + k * step;
                    int64_t day = w >= 0 ? w / 86400 : -((-w + 86399) / 86400);
                    int64_t rest = w - day * 86400;
                    q_civil((long)day, &y, &mo, &d);
                    hh = (int)(rest / 3600);
                    mi = (int)(rest % 3600 / 60);
                    ss = (int)(rest % 60);
                    if (step < 86400) ht = true;
                }
                if (ht) snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d%s", y, mo, d, hh, mi, ss, zone ? zone : "");
                else snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, mo, d);
                *out = enlng_str(buf);
            }
        }
        free(m);
        free(unit);
        return true;
    }
    if (strcmp(f, "json_get") == 0 || strcmp(f, "json_type") == 0 || strcmp(f, "json_length") == 0) {
        if (n < 1 || n > 2 || (strcmp(f, "json_get") == 0 && n != 2)) { q_run_error(R, "%s needs: %s(json, 'a.b[0]')", f, f); return true; }
        char* j = q_text_dup(&a[0]);
        char* path = n == 2 ? q_text_dup(&a[1]) : strdup("");
        if (!qj_valid(j)) q_run_error(R, "%s needs JSON, and this is not JSON: %s", f, j);
        else {
            const char* end = NULL;
            const char* at = qj_find(j, path, &end);
            if (at) {
                if (f[5] == 'g') *out = qj_to_val(at, end);
                else if (f[5] == 't') *out = enlng_str(qj_type(at));
                else if (*at == '[' || *at == '{') {
                    int64_t count = 0;
                    const char* p = qj_ws(at + 1);
                    while (*p && *p != ']' && *p != '}') {
                        if (*at == '{') { p = qj_value(p, 0); p = qj_ws(p); p++; }
                        p = qj_value(p, 0);
                        count++;
                        p = qj_ws(p);
                        if (*p == ',') p = qj_ws(p + 1);
                    }
                    *out = enlng_int(count);
                }
            }
        }
        free(j);
        free(path);
        return true;
    }
    /* bytes */
    if (n != 1) { q_run_error(R, "%s needs 1 value", f, ""); return true; }
    char* t = q_text_dup(&a[0]);
    unsigned char* b;
    size_t bn;
    if (q_is_hex_bytes(t)) b = q_hex_bytes(t, &bn);
    else { bn = strlen(t); b = (unsigned char*)malloc(bn + 1); memcpy(b, t, bn + 1); }
    if (strcmp(f, "hex") == 0) *out = q_str_take(q_bytes_hex(b, bn));
    else if (strcmp(f, "octet_length") == 0) *out = enlng_int((int64_t)bn);
    else if (strcmp(f, "unhex") == 0) {
        if (!q_is_hex_bytes(t)) q_run_error(R, "unhex needs bytes written as 0x and hex digits, and '%s' is not%s", t, "");
        else if (memchr(b, 0, bn)) q_run_error(R, "these bytes hold a zero byte, and text cannot%s%s", "", "");
        else *out = enlng_str((const char*)b);
    } else if (strcmp(f, "to_base64") == 0) {
        char* o = (char*)malloc((bn + 2) / 3 * 4 + 1);
        size_t k = 0;
        for (size_t i = 0; i < bn; i += 3) {
            unsigned v = (unsigned)b[i] << 16 | (i + 1 < bn ? (unsigned)b[i + 1] << 8 : 0) | (i + 2 < bn ? b[i + 2] : 0);
            o[k++] = q_b64[v >> 18 & 63];
            o[k++] = q_b64[v >> 12 & 63];
            o[k++] = i + 1 < bn ? q_b64[v >> 6 & 63] : '=';
            o[k++] = i + 2 < bn ? q_b64[v & 63] : '=';
        }
        o[k] = '\0';
        *out = q_str_take(o);
    } else {
        /* from_base64 */
        unsigned char* o = (unsigned char*)malloc(strlen(t) * 3 / 4 + 3);
        size_t k = 0;
        unsigned acc = 0;
        int bits = 0;
        bool bad = false;
        for (const char* p = t; *p && *p != '='; p++) {
            if (isspace((unsigned char)*p)) continue;
            const char* at = strchr(q_b64, *p);
            if (!at || !*p) { bad = true; break; }
            acc = acc << 6 | (unsigned)(at - q_b64);
            bits += 6;
            if (bits >= 8) { bits -= 8; o[k++] = (unsigned char)(acc >> bits & 255); }
        }
        if (bad) q_run_error(R, "'%s' is not base64%s", t, "");
        else *out = q_str_take(q_bytes_hex(o, k));
        free(o);
    }
    free(b);
    free(t);
    return true;
}

static EnlngVal q_func(QRun* R, QExpr* e, EnlngVal* a, int n) {
    const char* f = e->text;
    char buf[1024];
    if (strcmp(f, "cast") == 0) {
        const char* type = e->text + 5;
        if (a[0].type == ENLNG_VAL_NULL) return enlng_null();
        double d; bool isint; int64_t iv;
        if (str_ci_cmp(type, "text") == 0 || str_ci_cmp(type, "string") == 0 || str_ci_cmp(type, "varchar") == 0) {
            return q_str_take(q_text_dup(&a[0]));
        }
        if (str_ci_cmp(type, "integer") == 0 || str_ci_cmp(type, "int") == 0) {
            if (!q_num(&a[0], &d, &isint, &iv)) { q_val_text(&a[0], buf, sizeof(buf)); q_run_error(R, "cannot turn '%s' into an integer%s", buf, ""); return enlng_null(); }
            return enlng_int(isint ? iv : (int64_t)d);
        }
        if (str_ci_cmp(type, "real") == 0 || str_ci_cmp(type, "float") == 0 || str_ci_cmp(type, "double") == 0 || str_ci_cmp(type, "decimal") == 0) {
            if (!q_num(&a[0], &d, &isint, &iv)) { q_val_text(&a[0], buf, sizeof(buf)); q_run_error(R, "cannot turn '%s' into a number%s", buf, ""); return enlng_null(); }
            return enlng_double(d);
        }
        if (str_ci_cmp(type, "boolean") == 0 || str_ci_cmp(type, "bool") == 0) return enlng_bool(q_truth(&a[0]));
        q_run_error(R, "cast to '%s' is not possible; use text, integer, real or boolean%s", type, "");
        return enlng_null();
    }
    if (strcmp(f, "coalesce") == 0 || strcmp(f, "ifnull") == 0) {
        for (int i = 0; i < n; i++) if (a[i].type != ENLNG_VAL_NULL) return enlng_copy_val(&a[i]);
        return enlng_null();
    }
    if (strcmp(f, "concat") == 0) {
        size_t total = 1;
        char** parts = (char**)calloc((size_t)(n ? n : 1), sizeof(char*));
        for (int i = 0; i < n; i++) {
            if (a[i].type == ENLNG_VAL_NULL) continue;
            parts[i] = q_text_dup(&a[i]);
            total += strlen(parts[i]);
        }
        char* z = (char*)malloc(total);
        size_t k = 0;
        for (int i = 0; i < n; i++) {
            if (!parts[i]) continue;
            size_t l = strlen(parts[i]);
            memcpy(z + k, parts[i], l);
            k += l;
            free(parts[i]);
        }
        z[k] = '\0';
        free(parts);
        return q_str_take(z);
    }
    if (strcmp(f, "least") == 0 || strcmp(f, "greatest") == 0) {
        const EnlngVal* best = NULL;
        for (int i = 0; i < n; i++) {
            if (a[i].type == ENLNG_VAL_NULL) return enlng_null();
            if (!best || (f[0] == 'l' ? enlng_compare_vals(&a[i], best) < 0 : enlng_compare_vals(&a[i], best) > 0)) best = &a[i];
        }
        return best ? enlng_copy_val(best) : enlng_null();
    }
    if (strcmp(f, "if") == 0 || strcmp(f, "iif") == 0) {
        if (n != 3) { q_run_error(R, "%s needs 3 values: if(condition, then, else)", f, ""); return enlng_null(); }
        return enlng_copy_val(q_truth(&a[0]) ? &a[1] : &a[2]);
    }
    if (strcmp(f, "now") == 0 || strcmp(f, "today") == 0 || strcmp(f, "current_date") == 0 || strcmp(f, "current_time") == 0) {
        time_t t = time(NULL);
        struct tm* tmv = localtime(&t);
        if (strcmp(f, "now") == 0) strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", tmv);
        else if (strcmp(f, "current_time") == 0) strftime(buf, sizeof(buf), "%H:%M:%S", tmv);
        else strftime(buf, sizeof(buf), "%Y-%m-%d", tmv);
        return enlng_str(buf);
    }
    {
        EnlngVal more;
        if (q_func_more(R, f, a, n, &more)) return more;
    }
    /* the rest return null when a value is null */
    for (int i = 0; i < n; i++) if (a[i].type == ENLNG_VAL_NULL && strcmp(f, "nullif") != 0) return enlng_null();

    if (strcmp(f, "nullif") == 0) {
        if (n != 2) { q_run_error(R, "nullif needs 2 values%s", "", ""); return enlng_null(); }
        return q_vals_equal(&a[0], &a[1]) ? enlng_null() : enlng_copy_val(&a[0]);
    }
    if (strcmp(f, "upper") == 0 || strcmp(f, "lower") == 0 || strcmp(f, "trim") == 0 || strcmp(f, "ltrim") == 0 ||
        strcmp(f, "rtrim") == 0 || strcmp(f, "reverse") == 0 || strcmp(f, "length") == 0 || strcmp(f, "len") == 0) {
        if (n != 1) { q_run_error(R, "%s needs 1 value", f, ""); return enlng_null(); }
        char* t = q_text_dup(&a[0]);
        if (!t) return enlng_null();
        if (f[0] == 'l' && (f[1] == 'e')) { int64_t l = (int64_t)strlen(t); free(t); return enlng_int(l); }
        if (strcmp(f, "upper") == 0) { for (char* c = t; *c; c++) *c = (char)toupper((unsigned char)*c); }
        else if (strcmp(f, "lower") == 0) { for (char* c = t; *c; c++) *c = (char)tolower((unsigned char)*c); }
        else if (strcmp(f, "reverse") == 0) { size_t l = strlen(t); for (size_t i = 0; i < l / 2; i++) { char x = t[i]; t[i] = t[l - 1 - i]; t[l - 1 - i] = x; } }
        else {
            char* s = t;
            if (f[0] != 'r') while (isspace((unsigned char)*s)) s++;
            if (f[0] != 'l') { size_t l = strlen(s); while (l > 0 && isspace((unsigned char)s[l - 1])) s[--l] = '\0'; }
            EnlngVal v = enlng_str(s);
            free(t);
            return v;
        }
        return q_str_take(t);
    }
    if (strcmp(f, "substr") == 0 || strcmp(f, "substring") == 0) {
        if (n < 2 || n > 3) { q_run_error(R, "%s needs: %s(text, start[, length])", f, f); return enlng_null(); }
        double d; bool ii; int64_t start, len = (int64_t)1 << 40;
        if (!q_num(&a[1], &d, &ii, &start) || (n == 3 && !q_num(&a[2], &d, &ii, &len))) { q_run_error(R, "%s needs numbers for the start and the length%s", f, ""); return enlng_null(); }
        char* s = q_text_dup(&a[0]);
        if (!s) return enlng_null();
        int64_t sl = (int64_t)strlen(s);
        if (start < 1) { len += start - 1; start = 1; }
        if (start > sl || len <= 0) { free(s); return enlng_str(""); }
        int64_t take = len > sl - (start - 1) ? sl - (start - 1) : len;
        memmove(s, s + start - 1, (size_t)take);
        s[take] = '\0';
        return q_str_take(s);
    }
    if (strcmp(f, "left") == 0 || strcmp(f, "right") == 0) {
        if (n != 2) { q_run_error(R, "%s needs: %s(text, count)", f, f); return enlng_null(); }
        double d; bool ii; int64_t k;
        if (!q_num(&a[1], &d, &ii, &k) || k < 0) { q_run_error(R, "%s needs a count of 0 or more", f, ""); return enlng_null(); }
        char* s = q_text_dup(&a[0]);
        if (!s) return enlng_null();
        int64_t sl = (int64_t)strlen(s);
        if (k > sl) k = sl;
        if (f[0] != 'l') memmove(s, s + sl - k, (size_t)k);
        s[k] = '\0';
        return q_str_take(s);
    }
    if (strcmp(f, "replace") == 0) {
        if (n != 3) { q_run_error(R, "replace needs: replace(text, old, new)%s", "", ""); return enlng_null(); }
        char* s = q_text_dup(&a[0]);
        char* from = q_text_dup(&a[1]);
        char* to = q_text_dup(&a[2]);
        size_t fl = strlen(from), tl = strlen(to), hits = 0;
        if (fl > 0) for (const char* p = strstr(s, from); p; p = strstr(p + fl, from)) hits++;
        size_t cap = strlen(s) + hits * tl + 1;
        char* out = (char*)malloc(cap);
        size_t k = 0;
        for (const char* p = s; *p;) {
            if (fl > 0 && strncmp(p, from, fl) == 0) { memcpy(out + k, to, tl); k += tl; p += fl; }
            else out[k++] = *p++;
        }
        out[k] = '\0';
        free(s); free(from); free(to);
        return q_str_take(out);
    }
    if (strcmp(f, "instr") == 0) {
        if (n != 2) { q_run_error(R, "instr needs: instr(text, part)%s", "", ""); return enlng_null(); }
        char* s = q_text_dup(&a[0]);
        char* p = q_text_dup(&a[1]);
        const char* at = strstr(s, p);
        int64_t place = at ? (int64_t)(at - s) + 1 : 0;
        free(s); free(p);
        return enlng_int(place);
    }
    if (strcmp(f, "year") == 0 || strcmp(f, "month") == 0 || strcmp(f, "day") == 0 || strcmp(f, "date") == 0) {
        q_val_text(&a[0], buf, sizeof(buf));
        int y, m, d;
        if (!q_parse_date(buf, &y, &m, &d)) { q_run_error(R, "'%s' is not a date; write it like 2024-03-15", buf, ""); return enlng_null(); }
        if (f[0] == 'y') return enlng_int(y);
        if (f[0] == 'm') return enlng_int(m);
        if (strcmp(f, "day") == 0) return enlng_int(d);
        snprintf(buf, sizeof(buf), "%04d-%02d-%02d", y, m, d);
        return enlng_str(buf);
    }
    if (strcmp(f, "datediff") == 0) {
        if (n != 2) { q_run_error(R, "datediff needs 2 dates%s", "", ""); return enlng_null(); }
        char s1[64], s2[64];
        q_val_text(&a[0], s1, sizeof(s1));
        q_val_text(&a[1], s2, sizeof(s2));
        int y1, m1, d1, y2, m2, d2;
        if (!q_parse_date(s1, &y1, &m1, &d1) || !q_parse_date(s2, &y2, &m2, &d2)) { q_run_error(R, "datediff needs dates like 2024-03-15%s", "", ""); return enlng_null(); }
        return enlng_int(q_days(y1, m1, d1) - q_days(y2, m2, d2));
    }
    /* numbers */
    double d0 = 0, d1 = 0;
    bool i0 = false, i1 = false;
    int64_t l0 = 0, l1 = 0;
    bool known = strcmp(f, "abs") == 0 || strcmp(f, "round") == 0 || strcmp(f, "floor") == 0 || strcmp(f, "ceil") == 0 ||
                 strcmp(f, "ceiling") == 0 || strcmp(f, "sqrt") == 0 || strcmp(f, "power") == 0 || strcmp(f, "pow") == 0 ||
                 strcmp(f, "mod") == 0 || strcmp(f, "sign") == 0;
    if (!known) {
        q_run_error(R, "I don't know a function called '%s'. Functions: upper lower length trim substr replace concat coalesce nullif abs round floor ceil sqrt power mod sign least greatest left right instr reverse year month day date datediff now today hour minute second date_add seconds_between utc_now in_zone json_get json_type json_length json_valid hex unhex to_base64 from_base64 octet_length cast if", f, "");
        return enlng_null();
    }
    if (n < 1 || !q_num(&a[0], &d0, &i0, &l0)) { q_run_error(R, "%s needs a number%s", f, ""); return enlng_null(); }
    if (n >= 2 && !q_num(&a[1], &d1, &i1, &l1)) { q_run_error(R, "%s needs a number as its second value%s", f, ""); return enlng_null(); }
    if (strcmp(f, "abs") == 0) return i0 ? enlng_int(l0 < 0 ? -l0 : l0) : enlng_double(fabs(d0));
    if (strcmp(f, "sign") == 0) return enlng_int(d0 > 0 ? 1 : d0 < 0 ? -1 : 0);
    if (strcmp(f, "floor") == 0) return enlng_int((int64_t)floor(d0));
    if (strcmp(f, "ceil") == 0 || strcmp(f, "ceiling") == 0) return enlng_int((int64_t)ceil(d0));
    if (strcmp(f, "sqrt") == 0) {
        if (d0 < 0) { q_run_error(R, "sqrt of a negative number%s", "", ""); return enlng_null(); }
        return enlng_double(sqrt(d0));
    }
    if (strcmp(f, "power") == 0 || strcmp(f, "pow") == 0) return enlng_double(pow(d0, n >= 2 ? d1 : 2));
    if (strcmp(f, "mod") == 0) {
        if (n < 2 || d1 == 0) { q_run_error(R, "mod needs two numbers and the second cannot be 0%s", "", ""); return enlng_null(); }
        return (i0 && i1) ? enlng_int(l0 % l1) : enlng_double(fmod(d0, d1));
    }
    /* round(x[, digits]) */
    int digits = n >= 2 ? (int)l1 : 0;
    double scale = pow(10, digits);
    double r = floor(d0 * scale + 0.5) / scale;
    if (n < 2) return enlng_int((int64_t)r);
    return enlng_double(r);
}

/* ---- aggregates ---- */
static EnlngVal q_fold(QAgg agg, EnlngVal* vals, size_t n, bool star, bool distinct, const char* sep) {
    if (agg == QA_COUNT && star) return enlng_int((int64_t)n);
    /* distinct: keep the first of each value */
    bool* skip = NULL;
    if (distinct) {
        skip = (bool*)calloc(n + 1, sizeof(bool));
        for (size_t i = 0; i < n; i++) {
            if (vals[i].type == ENLNG_VAL_NULL) { skip[i] = true; continue; }
            for (size_t j = 0; j < i && !skip[i]; j++) if (!skip[j] && q_vals_equal(&vals[j], &vals[i])) skip[i] = true;
        }
    }
    EnlngVal result = enlng_null();
    if (agg == QA_COUNT) {
        int64_t k = 0;
        for (size_t i = 0; i < n; i++) if (vals[i].type != ENLNG_VAL_NULL && !(skip && skip[i])) k++;
        result = enlng_int(k);
    } else if (agg == QA_MIN || agg == QA_MAX) {
        const EnlngVal* best = NULL;
        for (size_t i = 0; i < n; i++) {
            if (vals[i].type == ENLNG_VAL_NULL) continue;
            int cmp = best ? enlng_compare_vals(&vals[i], best) : 0;
            if (!best || (agg == QA_MIN ? cmp < 0 : cmp > 0)) best = &vals[i];
        }
        if (best) result = enlng_copy_val(best);
    } else if (agg == QA_CONCAT) {
        size_t cap = 256, k = 0;
        char* out = (char*)malloc(cap);
        out[0] = '\0';
        bool first = true;
        for (size_t i = 0; i < n; i++) {
            if (vals[i].type == ENLNG_VAL_NULL || (skip && skip[i])) continue;
            char* t = q_text_dup(&vals[i]);
            size_t need = k + strlen(t) + strlen(sep) + 2;
            if (need > cap) { cap = need * 2; out = (char*)realloc(out, cap); }
            if (!first) k += (size_t)snprintf(out + k, cap - k, "%s", sep);
            k += (size_t)snprintf(out + k, cap - k, "%s", t);
            free(t);
            first = false;
        }
        result = first ? enlng_null() : enlng_str(out);
        free(out);
    } else {
        /* sum / average of the numbers */
        int64_t isum = 0;
        double dsum = 0;
        bool any_double = false;
        size_t k = 0;
        for (size_t i = 0; i < n; i++) {
            if (skip && skip[i]) continue;
            const EnlngVal* v = &vals[i];
            if (v->type == ENLNG_VAL_INT) { isum += v->int_val; dsum += (double)v->int_val; k++; }
            else if (v->type == ENLNG_VAL_DOUBLE) { dsum += v->double_val; any_double = true; k++; }
        }
        if (k > 0) {
            if (agg == QA_AVG) result = enlng_double(dsum / (double)k);
            else result = any_double ? enlng_double(dsum) : enlng_int(isum);
        }
    }
    free(skip);
    return result;
}

static EnlngVal q_eval_agg(const QEnv* E, QExpr* e) {
    if (!E->has_grp) {
        q_run_error(E->R, "%s() can only be used where rows are totalled: in the select list, 'having' or 'order by' (not in 'where')", e->text, "");
        return enlng_null();
    }
    size_t n = E->ngrp;
    EnlngVal* vals = (EnlngVal*)malloc((n ? n : 1) * sizeof(EnlngVal));
    char sep[64] = ",";
    for (size_t i = 0; i < n; i++) {
        vals[i] = enlng_null();
        if (e->star || e->nargs == 0) continue;
        QEnv m = *E;
        m.row = E->grp[i];
        m.has_grp = false;
        vals[i] = q_eval(&m, e->args[0]);
    }
    if (e->agg == QA_CONCAT && e->nargs >= 2) {
        QEnv m = *E;
        m.has_grp = false;
        EnlngVal sv = q_eval(&m, e->args[1]);
        q_val_text(&sv, sep, sizeof(sep));
        enlng_free_val(&sv);
    }
    if (!e->star && e->nargs == 0) {
        q_run_error(E->R, "%s( ) needs a column name, like %s(marks)", e->text, e->text);
        free(vals);
        return enlng_null();
    }
    EnlngVal r = q_fold(e->agg, vals, n, e->star, e->distinct, sep);
    for (size_t i = 0; i < n; i++) enlng_free_val(&vals[i]);
    free(vals);
    return r;
}

/* a subquery, run for the row it is in. One that never looks at that row runs once. */
static QSet* q_run_sub(const QEnv* E, QExpr* e) {
    if (e->cache) return e->cache;
    QSet* out = qs_new();
    int hits = E->R->outer_hits;
    if (!q_exec(E->R, e->sub, E, out)) {
        q_set_free(out);
        if (!E->R->err[0]) snprintf(E->R->err, sizeof(E->R->err), "the subquery failed");
        return NULL;
    }
    if (E->R->outer_hits == hits) {
        e->cache = out;         /* it did not use the outer row: the answer is the same for every row */
    }
    return out;
}

static void q_done_sub(QExpr* e, QSet* s) {
    if (s && s != e->cache) q_set_free(s);
}

static EnlngVal q_eval(const QEnv* E, QExpr* e) {
    QRun* R = E->R;
    if (R->err[0]) return enlng_null();
    switch (e->kind) {
        case EK_LIT:
            return enlng_copy_val(&e->val);
        case EK_NAME: {
            int status = -1;
            const EnlngVal* v = (e->mode == NM_SOFT_LIT && !strchr(e->text, '.')) ? NULL : q_lookup(E, e->text, &status);
            if (v) return enlng_copy_val(v);
            if (e->mode == NM_COL) {
                if (status == -2) q_run_error(R, "more than one table has a column '%s'; write it as table.%s", e->text, e->text);
                else if (E->set) { char m[300]; q_col_error(E->set, e->text, status, m, sizeof(m)); q_run_error(R, "%s%s", m, ""); }
                else q_run_error(R, "there is no column '%s' here", e->text, "");
                return enlng_null();
            }
            return enlng_copy_val(&e->val);
        }
        case EK_NEG: {
            EnlngVal v = q_eval(E, e->a);
            double d; bool ii; int64_t l;
            if (v.type == ENLNG_VAL_NULL) return v;
            if (!q_num(&v, &d, &ii, &l)) { enlng_free_val(&v); q_run_error(R, "a minus sign needs a number%s", "", ""); return enlng_null(); }
            enlng_free_val(&v);
            return ii ? enlng_int(-l) : enlng_double(-d);
        }
        case EK_NOT: {
            EnlngVal v = q_eval(E, e->a);
            bool null = v.type == ENLNG_VAL_NULL;
            bool t = q_truth(&v);
            enlng_free_val(&v);
            return null ? enlng_bool(false) : enlng_bool(!t);
        }
        case EK_BIN: {
            EnlngVal a = q_eval(E, e->a), b = q_eval(E, e->b);
            EnlngVal r = q_arith(R, e->op, &a, &b);
            enlng_free_val(&a);
            enlng_free_val(&b);
            return r;
        }
        case EK_CMP: {
            EnlngVal a = q_eval(E, e->a), b = q_eval(E, e->b);
            bool unknown = a.type == ENLNG_VAL_NULL || b.type == ENLNG_VAL_NULL;
            bool r = !unknown && enlng_eval_condition(&a, (EnlngOp)e->op, &b);
            enlng_free_val(&a);
            enlng_free_val(&b);
            return unknown ? enlng_null() : enlng_bool(r);
        }
        case EK_AND: {
            EnlngVal a = q_eval(E, e->a);
            bool t = q_truth(&a);
            enlng_free_val(&a);
            if (!t) return enlng_bool(false);
            EnlngVal b = q_eval(E, e->b);
            t = q_truth(&b);
            enlng_free_val(&b);
            return enlng_bool(t);
        }
        case EK_OR: {
            EnlngVal a = q_eval(E, e->a);
            bool t = q_truth(&a);
            enlng_free_val(&a);
            if (t) return enlng_bool(true);
            EnlngVal b = q_eval(E, e->b);
            t = q_truth(&b);
            enlng_free_val(&b);
            return enlng_bool(t);
        }
        case EK_ISNULL: {
            EnlngVal a = q_eval(E, e->a);
            bool null = a.type == ENLNG_VAL_NULL;
            enlng_free_val(&a);
            return enlng_bool(e->neg ? !null : null);
        }
        case EK_BETWEEN: {
            EnlngVal a = q_eval(E, e->a), lo = q_eval(E, e->b), hi = q_eval(E, e->c);
            bool r = false;
            bool unknown = a.type == ENLNG_VAL_NULL || lo.type == ENLNG_VAL_NULL || hi.type == ENLNG_VAL_NULL;
            if (!unknown) {
                r = enlng_compare_vals(&a, &lo) >= 0 && enlng_compare_vals(&a, &hi) <= 0;
                if (e->neg) r = !r;
            }
            enlng_free_val(&a);
            enlng_free_val(&lo);
            enlng_free_val(&hi);
            return unknown ? enlng_null() : enlng_bool(r);
        }
        case EK_LIKE: {
            EnlngVal a = q_eval(E, e->a), p = q_eval(E, e->b);
            bool r = false;
            bool unknown = a.type == ENLNG_VAL_NULL || p.type == ENLNG_VAL_NULL;
            if (!unknown) {
                EnlngVal as = q_str_take(q_text_dup(&a)), ps = q_str_take(q_text_dup(&p));
                r = enlng_eval_condition(&as, OP_LIKE, &ps);
                enlng_free_val(&as);
                enlng_free_val(&ps);
                if (e->neg) r = !r;
            }
            enlng_free_val(&a);
            enlng_free_val(&p);
            return unknown ? enlng_null() : enlng_bool(r);
        }
        case EK_INLIST: {
            EnlngVal a = q_eval(E, e->a);
            bool found = false;
            if (a.type != ENLNG_VAL_NULL) {
                for (int i = 0; i < e->nargs && !found; i++) {
                    EnlngVal v = q_eval(E, e->args[i]);
                    if (v.type != ENLNG_VAL_NULL && enlng_eval_condition(&a, OP_EQ, &v)) found = true;
                    enlng_free_val(&v);
                }
            }
            bool null = a.type == ENLNG_VAL_NULL;
            enlng_free_val(&a);
            return null ? enlng_null() : enlng_bool(e->neg ? !found : found);
        }
        case EK_INSUB: {
            EnlngVal a = q_eval(E, e->a);
            bool found = false;
            QSet* s = a.type == ENLNG_VAL_NULL ? NULL : q_run_sub(E, e);
            if (s) {
                if (s->ncols != 1) q_run_error(R, "a subquery after 'in' must give one column, not %s", s->ncols ? "several" : "none", "");
                uint64_t h;
                if (s->ncols == 1 && s == e->cache && s->nrows > 8 && !s->hash1) {
                    /* the same rows for every row outside: look them up by value */
                    s->hash1 = qh_new(s->nrows);
                    for (size_t r = 0; r < s->nrows; r++) {
                        if (s->rows[r][0].type == ENLNG_VAL_NULL) continue;
                        if (q_val_hash(&s->rows[r][0], &h)) qh_add(s->hash1, (int64_t)r, h);
                        else s->hash1->usable = false;
                    }
                }
                if (s->ncols == 1 && s->hash1 && s->hash1->usable && s == e->cache && q_val_hash(&a, &h)) {
                    for (int64_t x = qh_first(s->hash1, h); x >= 0 && !found; x = qh_next(s->hash1, x, h)) {
                        if (enlng_eval_condition(&a, OP_EQ, &s->rows[s->hash1->item[x]][0])) found = true;
                    }
                } else {
                    for (size_t r = 0; r < s->nrows && s->ncols == 1 && !found; r++) {
                        if (s->rows[r][0].type != ENLNG_VAL_NULL && enlng_eval_condition(&a, OP_EQ, &s->rows[r][0])) found = true;
                    }
                }
                q_done_sub(e, s);
            }
            bool null = a.type == ENLNG_VAL_NULL;
            enlng_free_val(&a);
            return null ? enlng_null() : enlng_bool(e->neg ? !found : found);
        }
        case EK_EXISTS: {
            QSet* s = q_run_sub(E, e);
            bool any = s && s->nrows > 0;
            q_done_sub(e, s);
            return enlng_bool(any);
        }
        case EK_SCALAR: {
            QSet* s = q_run_sub(E, e);
            EnlngVal r = enlng_null();
            if (s) {
                if (s->ncols != 1) q_run_error(R, "a subquery used as a value must give one column, not %s", s->ncols ? "several" : "none", "");
                else if (s->nrows > 1) q_run_error(R, "a subquery used as a value gave more than one row (%s); add 'limit 1' or use 'in'", s->nrows > 9 ? "many" : "2 or more", "");
                else if (s->nrows == 1) r = enlng_copy_val(&s->rows[0][0]);
                q_done_sub(e, s);
            }
            return r;
        }
        case EK_CASE: {
            EnlngVal base = enlng_null();
            if (e->a) base = q_eval(E, e->a);
            for (int i = 0; i + 1 < e->nargs; i += 2) {
                EnlngVal w = q_eval(E, e->args[i]);
                bool hit = e->a ? (base.type != ENLNG_VAL_NULL && w.type != ENLNG_VAL_NULL && enlng_eval_condition(&base, OP_EQ, &w)) : q_truth(&w);
                enlng_free_val(&w);
                if (hit) {
                    enlng_free_val(&base);
                    return q_eval(E, e->args[i + 1]);
                }
            }
            enlng_free_val(&base);
            return e->b ? q_eval(E, e->b) : enlng_null();
        }
        case EK_AGG:
            return q_eval_agg(E, e);
        case EK_WIN:
            if (!e->wval || E->unit >= e->wn) {
                q_run_error(R, "%s(...) over (...) can only be used in the select list or 'order by'", e->text, "");
                return enlng_null();
            }
            return enlng_copy_val(&e->wval[E->unit]);
        case EK_FUNC: {
            EnlngVal args[Q_MAX_ARGS];
            for (int i = 0; i < e->nargs; i++) args[i] = q_eval(E, e->args[i]);
            EnlngVal r = R->err[0] ? enlng_null() : q_func(R, e, args, e->nargs);
            for (int i = 0; i < e->nargs; i++) enlng_free_val(&args[i]);
            return r;
        }
    }
    return enlng_null();
}

/* does the expression hold an aggregate (outside a window function)? */
static bool q_has_agg(const QExpr* e) {
    if (!e) return false;
    if (e->kind == EK_AGG) return true;
    if (e->kind == EK_WIN) return false;
    if (q_has_agg(e->a) || q_has_agg(e->b) || q_has_agg(e->c)) return true;
    for (int i = 0; i < e->nargs; i++) if (q_has_agg(e->args[i])) return true;
    return false;
}

/* check the names in an expression against the columns, before any row is read */
static bool q_check(QRun* R, QExpr* e, const QSet* set, const QEnv* outer, bool allow_agg, bool allow_win, char* err, size_t en) {
    if (!e) return true;
    if (e->kind == EK_NAME && e->mode == NM_COL) {
        int ci = q_find_col(set, e->text);
        if (ci >= 0) return true;
        if (ci == -1) {
            for (const QEnv* o = outer; o; o = o->outer) {
                if (o->set && q_find_col(o->set, e->text) >= 0) return true;
            }
        }
        q_col_error(set, e->text, ci, err, en);
        return false;
    }
    if (e->kind == EK_AGG) {
        if (!allow_agg) {
            snprintf(err, en, "%s() can only be used where rows are totalled: in the select list, 'having' or 'order by' (not in 'where')", e->text);
            return false;
        }
        for (int i = 0; i < e->nargs; i++) {
            if (q_has_agg(e->args[i])) { snprintf(err, en, "%s() cannot hold another aggregate", e->text); return false; }
            if (!q_check(R, e->args[i], set, outer, false, false, err, en)) return false;
        }
        return true;
    }
    if (e->kind == EK_WIN) {
        if (!allow_win) {
            snprintf(err, en, "%s(...) over (...) can only be used in the select list or 'order by'", e->text);
            return false;
        }
        for (int i = 0; i < e->nargs; i++) if (!q_check(R, e->args[i], set, outer, allow_agg, false, err, en)) return false;
        for (int i = 0; i < e->npart; i++) if (!q_check(R, e->part[i], set, outer, allow_agg, false, err, en)) return false;
        for (int i = 0; i < e->nord; i++) if (!q_check(R, e->ord[i], set, outer, allow_agg, false, err, en)) return false;
        return true;
    }
    if (!q_check(R, e->a, set, outer, allow_agg, allow_win, err, en)) return false;
    if (!q_check(R, e->b, set, outer, allow_agg, allow_win, err, en)) return false;
    if (!q_check(R, e->c, set, outer, allow_agg, allow_win, err, en)) return false;
    for (int i = 0; i < e->nargs; i++) if (!q_check(R, e->args[i], set, outer, allow_agg, allow_win, err, en)) return false;
    return true;
}

/* ---- Running a query ---- */

static bool q_missing(QRun* R, const char* name) {
    if (R->print) print_missing_table(R->db, name);
    R->err_printed = true;
    snprintf(R->err, sizeof(R->err), "Table '%s' does not exist", name);
    snprintf(q_last_error, sizeof(q_last_error), "%s", R->err);
    return false;
}

/* while an import adds batches of whole rows to this table, it need not be looked over again for each batch */
static EnlngTable* q_rows_whole;

static void q_normalize_rows(EnlngTable* tbl) {
    if (tbl == q_rows_whole) return;
    /* a row still in its file is made whole when it is read */
    for (size_t r = 0; r < tbl->row_count; r++) {
        EnlngRow* row = &tbl->rowv[r];
        if (row->cell_count < 0) continue;
        if (row->cell_count >= tbl->col_count) continue;
        row->cells = (EnlngVal*)realloc(row->cells, (size_t)tbl->col_count * sizeof(EnlngVal));
        for (int c = row->cell_count; c < tbl->col_count; c++) row->cells[c] = enlng_null();
        row->cell_count = tbl->col_count;
    }
}

static bool q_load_table(QSet* S, EnlngTable* tbl, const char* alias) {
    if (S->ncols + tbl->col_count > Q_MAX_COLS) return false;
    q_normalize_rows(tbl);
    for (int c = 0; c < tbl->col_count; c++) snprintf(S->names[S->ncols + c], sizeof(S->names[0]), "%s.%s", alias, tbl->columns[c].name);
    S->ncols += tbl->col_count;
    for (size_t r = 0; r < tbl->row_count; r++) {
        EnlngVal* row = q_row_new(S->ncols);
        for (int c = 0; c < tbl->col_count; c++) row[c] = enlng_copy_val(&(*enlngdb_row(tbl, r)).cells[c]);
        q_set_add(S, row);
    }
    return true;
}

/* the column named by a result title: student.name is name, sum(x) stays */
static void q_title_name(const char* title, char* out, size_t n) {
    const char* dot = strchr(title, '.');
    bool plain = dot != NULL;
    for (const char* c = title; *c && plain; c++) if (!(isalnum((unsigned char)*c) || *c == '_' || *c == '.')) plain = false;
    snprintf(out, n, "%s", plain ? dot + 1 : title);
}

/* take the rows of a finished query, as a source called alias */
static void q_adopt(QSet* dst, QSet* res, const char* alias) {
    dst->ncols = res->ncols;
    for (int c = 0; c < res->ncols; c++) {
        char nm[130];
        q_title_name(res->names[c], nm, sizeof(nm));
        snprintf(dst->names[c], sizeof(dst->names[0]), "%s.%s", alias, nm);
    }
    dst->rows = res->rows;
    dst->nrows = res->nrows;
    dst->cap = res->cap;
    res->rows = NULL;
    res->nrows = res->cap = 0;
}

static bool q_exec_text(QRun* R, const char* sql, const QEnv* outer, QSet* out);

/* in 'on': an equality of a column of the rows so far (place < nleft) and one of the new table; with 'and'
   one such equality is enough, and the whole 'on' is still checked for each pair */
static bool q_join_eq_cols(const QExpr* on, const QSet* J, int nleft, int* lc, int* rc) {
    if (!on) return false;
    if (on->kind == EK_AND) return q_join_eq_cols(on->a, J, nleft, lc, rc) || q_join_eq_cols(on->b, J, nleft, lc, rc);
    if (on->kind != EK_CMP || on->op != OP_EQ || !on->a || !on->b) return false;
    if (on->a->kind != EK_NAME || on->b->kind != EK_NAME) return false;
    const QExpr* side[2] = {on->a, on->b};
    int place[2];
    for (int i = 0; i < 2; i++) {
        if (side[i]->mode == NM_SOFT_LIT && !strchr(side[i]->text, '.')) return false;
        place[i] = q_find_col(J, side[i]->text);
        if (place[i] < 0) return false;
    }
    if (place[0] < nleft && place[1] >= nleft) { *lc = place[0]; *rc = place[1] - nleft; return true; }
    if (place[1] < nleft && place[0] >= nleft) { *lc = place[1]; *rc = place[0] - nleft; return true; }
    return false;
}

/* a table, a view, a common table from 'with', or a bracketed query, as the rows of one source */
static bool q_load_source(QRun* R, QSrc* s, const QEnv* outer, QSet* dst) {
    if (s->sub) {
        QSet* res = qs_new();
        if (!q_exec(R, s->sub, outer, res)) { q_set_free(res); return false; }
        q_adopt(dst, res, s->alias);
        q_set_free(res);
        return true;
    }
    for (int i = R->nctes - 1; i >= 0; i--) {
        if (str_ci_cmp(R->ctes[i].name, s->table) != 0) continue;
        if (R->ctes[i].rows) {
            /* a recursive common table: its rows so far */
            const QSet* src = R->ctes[i].rows;
            dst->ncols = src->ncols;
            for (int c = 0; c < src->ncols; c++) {
                char nm[130];
                q_title_name(src->names[c], nm, sizeof(nm));
                snprintf(dst->names[c], sizeof(dst->names[0]), "%s.%s", s->alias, nm);
            }
            for (size_t r = 0; r < src->nrows; r++) {
                EnlngVal* row = q_row_new(src->ncols);
                for (int c = 0; c < src->ncols; c++) row[c] = enlng_copy_val(&src->rows[r][c]);
                q_set_add(dst, row);
            }
            return true;
        }
        int saved = R->nctes;
        R->nctes = i;           /* a common table sees only the ones before it */
        QSet* res = qs_new();
        bool ok = q_exec(R, R->ctes[i].q, outer, res);
        R->nctes = saved;
        if (ok) q_adopt(dst, res, s->alias);
        q_set_free(res);
        return ok;
    }
    EnlngTable* tbl = enlngdb_get_table(R->db, s->table);
    if (!tbl) return q_missing(R, s->table);
    if (tbl->view_sql[0]) {
        if (R->depth > 8) { snprintf(R->err, sizeof(R->err), "views refer to each other in a circle (at '%s')", s->table); return false; }
        QSet* res = qs_new();
        R->depth++;
        int saved = R->nctes;
        R->nctes = 0;
        bool ok = q_exec_text(R, tbl->view_sql, NULL, res);
        R->nctes = saved;
        R->depth--;
        if (ok) q_adopt(dst, res, s->alias);
        q_set_free(res);
        return ok;
    }
    if (!q_load_table(dst, tbl, s->alias)) {
        snprintf(R->err, sizeof(R->err), "the joined tables have more than %d columns", Q_MAX_COLS);
        return false;
    }
    return true;
}

/* col is "<table>_id" (a table called students also has student_id) */
static bool q_key_for(const char* table, const char* col) {
    char want[140];
    snprintf(want, sizeof(want), "%s_id", table);
    if (str_ci_cmp(col, want) == 0) return true;
    size_t n = strlen(table);
    if (n > 1 && tolower((unsigned char)table[n - 1]) == 's') {
        snprintf(want, sizeof(want), "%.*s_id", (int)(n - 1), table);
        return str_ci_cmp(col, want) == 0;
    }
    return false;
}

/* a name that is a key: roll_no, user_id, zip_code, api_key. 'name' and 'title' are not */
static bool q_key_like(const char* col) {
    static const char* ends[] = {"_id", "_no", "_code", "_key", NULL};
    size_t n = strlen(col);
    for (int i = 0; ends[i]; i++) {
        size_t e = strlen(ends[i]);
        if (n > e && str_ci_cmp(col + n - e, ends[i]) == 0) return true;
    }
    return false;
}

typedef struct { char l[130], r[130]; } QPair;

/* The columns that can be matched when a join has no 'on': a table's id with the other's <table>_id,
 * or the same key-like name in both. Returns how many ways there are. */
static int q_guess_on(const QSet* S, const char reals[][64], const char aliases[][64], int nprev,
                      const QSet* B, const char* b_alias, const char* b_real, QPair* out, int max) {
    int n = 0;
    for (int c = 0; c < S->ncols; c++) {
        const char* full = S->names[c];
        const char* dot = strchr(full, '.');
        char tbl[64];
        snprintf(tbl, sizeof(tbl), "%.*s", dot ? (int)(dot - full) : 0, full);
        const char* col = dot ? dot + 1 : full;
        const char* real = tbl;
        for (int i = 0; i < nprev; i++) if (str_ci_cmp(aliases[i], tbl) == 0) real = reals[i];
        for (int d = 0; d < B->ncols; d++) {
            const char* col2 = q_short(B->names[d]);
            bool hit = (str_ci_cmp(col, "id") == 0 && q_key_for(real, col2)) ||
                       (str_ci_cmp(col2, "id") == 0 && q_key_for(b_real, col)) ||
                       (str_ci_cmp(col, col2) == 0 && q_key_like(col));
            if (!hit) continue;
            if (n < max) {
                snprintf(out[n].l, sizeof(out[n].l), "%s", full);
                snprintf(out[n].r, sizeof(out[n].r), "%s.%s", b_alias, col2);
            }
            n++;
        }
    }
    return n;
}

static void q_guess_error(char* err, size_t n, const QSet* S, const char* b_name, const QPair* pairs, int count) {
    if (count == 0) {
        snprintf(err, n, "I can't tell which columns of %s match the tables before it, so I will not guess. "
                         "Write it with 'on', like: on %s is %s.column",
                 b_name, S->ncols ? S->names[0] : "a_column", b_name);
        return;
    }
    size_t k = (size_t)snprintf(err, n, "there is more than one way to match %s, so I will not guess:", b_name);
    for (int i = 0; i < count && i < 3 && k < n; i++) k += (size_t)snprintf(err + k, n - k, " %s is %s;", pairs[i].l, pairs[i].r);
    if (k < n) snprintf(err + k, n - k, " pick one with 'on', like: on %s is %s", pairs[0].l, pairs[0].r);
}

static QExpr* q_eq_names(const char* l, const char* r) {
    QExpr* e = qe_new(EK_CMP);
    e->op = OP_EQ;
    e->a = qe_new(EK_NAME);
    snprintf(e->a->text, sizeof(e->a->text), "%s", l);
    e->b = qe_new(EK_NAME);
    snprintf(e->b->text, sizeof(e->b->text), "%s", r);
    return e;
}

typedef struct {
    QExpr* e;
    char title[130];
    bool owned;
} QItem;

typedef struct {
    EnlngVal* row;
    EnlngVal** mem;
    size_t nmem;
} QUnit;

typedef struct {
    int n;
    bool desc[Q_MAX_ORD];
    EnlngVal* keys;             /* keys[row * n + k] */
} QSortCtx;

static int q_cmp_rows(const QSortCtx* c, size_t a, size_t b) {
    for (int k = 0; k < c->n; k++) {
        int cmp = enlng_compare_vals(&c->keys[a * c->n + k], &c->keys[b * c->n + k]);
        if (cmp != 0) return c->desc[k] ? -cmp : cmp;
    }
    return 0;
}

/* a stable merge sort of the row numbers */
static void q_sort_idx(size_t* idx, size_t n, const QSortCtx* c) {
    if (n < 2) return;
    size_t* tmp = (size_t*)malloc(n * sizeof(size_t));
    for (size_t width = 1; width < n; width *= 2) {
        for (size_t lo = 0; lo < n; lo += 2 * width) {
            size_t mid = lo + width < n ? lo + width : n, hi = lo + 2 * width < n ? lo + 2 * width : n;
            size_t i = lo, j = mid, k = lo;
            while (i < mid && j < hi) tmp[k++] = q_cmp_rows(c, idx[i], idx[j]) <= 0 ? idx[i++] : idx[j++];
            while (i < mid) tmp[k++] = idx[i++];
            while (j < hi) tmp[k++] = idx[j++];
        }
        memcpy(idx, tmp, n * sizeof(size_t));
    }
    free(tmp);
}

static bool q_rows_same(const EnlngVal* a, const EnlngVal* b, int n) {
    for (int c = 0; c < n; c++) {
        if (a[c].type != b[c].type || enlng_compare_vals(&a[c], &b[c]) != 0) return false;
        if (a[c].type == ENLNG_VAL_STRING && strcmp(a[c].str_val ? a[c].str_val : "", b[c].str_val ? b[c].str_val : "") != 0) return false;
    }
    return true;
}

/* a whole row as one hash (null counts as a value here); false if a value cannot be hashed */
static bool q_row_hash(const EnlngVal* row, int n, uint64_t* out) {
    uint64_t h = 0xcbf29ce484222325ULL;
    for (int c = 0; c < n; c++) {
        uint64_t one = 0x51ed27ULL;
        if (row[c].type != ENLNG_VAL_NULL && !q_val_hash(&row[c], &one)) return false;
        h = (h ^ one ^ (uint64_t)row[c].type) * 0x100000001b3ULL;
        h ^= h >> 29;
    }
    *out = h;
    return true;
}

/* the rows of S that are the same as row: by hash, and the rows that could not be hashed one by one.
   S->hash1 holds the hashable rows, slow[] the others. */
typedef struct {
    QHash* H;
    size_t* slow;
    size_t nslow, cap;
} QRowSet;

static void qrs_init(QRowSet* X, size_t expect) {
    X->H = qh_new(expect);
    X->slow = NULL;
    X->nslow = X->cap = 0;
}

static void qrs_free(QRowSet* X) {
    qh_free(X->H);
    free(X->slow);
}

static void qrs_add(QRowSet* X, const EnlngVal* row, int n, size_t place) {
    uint64_t h;
    if (q_row_hash(row, n, &h)) { qh_add(X->H, (int64_t)place, h); return; }
    if (X->nslow >= X->cap) { X->cap = X->cap ? X->cap * 2 : 16; X->slow = (size_t*)realloc(X->slow, X->cap * sizeof(size_t)); }
    X->slow[X->nslow++] = place;
}

/* is a row like this one among rows[]? (the places given to qrs_add) */
static bool qrs_has(const QRowSet* X, EnlngVal** rows, const EnlngVal* row, int n) {
    uint64_t h;
    bool hashable = q_row_hash(row, n, &h);
    if (hashable) {
        for (int64_t e = qh_first(X->H, h); e >= 0; e = qh_next(X->H, e, h)) if (q_rows_same(rows[X->H->item[e]], row, n)) return true;
        for (size_t i = 0; i < X->nslow; i++) if (q_rows_same(rows[X->slow[i]], row, n)) return true;
        return false;
    }
    /* a value with a fraction can equal a whole number within 1e-9: look at every row */
    for (size_t e = 0; e < X->H->n; e++) if (q_rows_same(rows[X->H->item[e]], row, n)) return true;
    for (size_t i = 0; i < X->nslow; i++) if (q_rows_same(rows[X->slow[i]], row, n)) return true;
    return false;
}

static void q_dedupe(QSet* O) {
    size_t keep = 0;
    QRowSet X;
    qrs_init(&X, O->nrows);
    for (size_t r = 0; r < O->nrows; r++) {
        bool seen = qrs_has(&X, O->rows, O->rows[r], O->ncols);
        if (!seen) qrs_add(&X, O->rows[r], O->ncols, keep);
        if (seen) {
            for (int c = 0; c < O->ncols; c++) enlng_free_val(&O->rows[r][c]);
            free(O->rows[r]);
        } else {
            O->rows[keep++] = O->rows[r];
        }
    }
    O->nrows = keep;
    qrs_free(&X);
}

/* ---- window functions ---- */
static void q_collect_wins(QExpr* e, QExpr** wins, int* n, int max) {
    if (!e) return;
    if (e->kind == EK_WIN) {
        if (*n < max) wins[(*n)++] = e;
        return;
    }
    q_collect_wins(e->a, wins, n, max);
    q_collect_wins(e->b, wins, n, max);
    q_collect_wins(e->c, wins, n, max);
    for (int i = 0; i < e->nargs; i++) q_collect_wins(e->args[i], wins, n, max);
}

static bool q_compute_window(QRun* R, QExpr* w, const QSet* S, QUnit* units, size_t U, bool grouped, const QEnv* outer) {
    int np = w->npart, no = w->nord;
    EnlngVal* pk = (EnlngVal*)calloc(U * (np ? np : 1) + 1, sizeof(EnlngVal));
    QSortCtx ctx;
    ctx.n = no;
    ctx.keys = (EnlngVal*)calloc(U * (no ? no : 1) + 1, sizeof(EnlngVal));
    for (int k = 0; k < no; k++) ctx.desc[k] = w->ord_desc[k];
    EnlngVal* arg = (EnlngVal*)calloc(U + 1, sizeof(EnlngVal));
    for (size_t i = 0; i < U; i++) {
        QEnv E = {S, units[i].row, units[i].mem, units[i].nmem, grouped, i, outer, R};
        for (int k = 0; k < np; k++) pk[i * np + k] = q_eval(&E, w->part[k]);
        for (int k = 0; k < no; k++) ctx.keys[i * no + k] = q_eval(&E, w->ord[k]);
        arg[i] = enlng_null();
        if (w->nargs > 0 && !w->star) arg[i] = q_eval(&E, w->args[0]);
    }
    if (w->wval) { for (size_t i = 0; i < w->wn; i++) enlng_free_val(&w->wval[i]); free(w->wval); }
    w->wval = (EnlngVal*)calloc(U + 1, sizeof(EnlngVal));
    w->wn = U;
    size_t* rn = (size_t*)calloc(U + 1, sizeof(size_t));

#define SAME_PART(i, j) q_rows_same(&pk[(i) * np], &pk[(j) * np], np)
    /* the row number inside the partition, in the order asked for */
    for (size_t i = 0; i < U; i++) {
        size_t before = 0;
        for (size_t j = 0; j < U; j++) {
            if (np && !SAME_PART(i, j)) continue;
            int c = no ? q_cmp_rows(&ctx, j, i) : (j < i ? -1 : j > i ? 1 : 0);
            if (c < 0 || (c == 0 && j < i)) before++;
        }
        rn[i] = before + 1;
    }
    for (size_t i = 0; i < U && !R->err[0]; i++) {
        EnlngVal r = enlng_null();
        if (w->win == QW_ROW_NUMBER) {
            r = enlng_int((int64_t)rn[i]);
        } else if (w->win == QW_RANK || w->win == QW_DENSE_RANK) {
            int64_t rank = 1;
            for (size_t j = 0; j < U; j++) {
                if (np && !SAME_PART(i, j)) continue;
                if (q_cmp_rows(&ctx, j, i) >= 0) continue;
                if (w->win == QW_RANK) { rank++; continue; }
                bool first_of_group = true;
                for (size_t k = 0; k < j && first_of_group; k++) {
                    if ((!np || SAME_PART(i, k)) && q_cmp_rows(&ctx, k, j) == 0) first_of_group = false;
                }
                if (first_of_group) rank++;
            }
            r = enlng_int(rank);
        } else if (w->win == QW_LAG || w->win == QW_LEAD) {
            int64_t off = 1;
            QEnv E = {S, units[i].row, units[i].mem, units[i].nmem, grouped, i, outer, R};
            if (w->nargs >= 2) {
                EnlngVal o = q_eval(&E, w->args[1]);
                double d; bool ii;
                if (!q_num(&o, &d, &ii, &off)) q_run_error(R, "%s needs a number of rows as its second value", w->text, "");
                enlng_free_val(&o);
            }
            int64_t target = (int64_t)rn[i] + (w->win == QW_LAG ? -off : off);
            bool found = false;
            for (size_t j = 0; j < U && !found; j++) {
                if ((!np || SAME_PART(i, j)) && (int64_t)rn[j] == target) { r = enlng_copy_val(&arg[j]); found = true; }
            }
            if (!found && w->nargs >= 3) r = q_eval(&E, w->args[2]);
        } else {
            /* an aggregate over the rows of the partition (up to this row, when there is an order) */
            size_t m = 0;
            EnlngVal* vals = (EnlngVal*)malloc((U + 1) * sizeof(EnlngVal));
            for (size_t j = 0; j < U; j++) {
                if (np && !SAME_PART(i, j)) continue;
                if (no && q_cmp_rows(&ctx, j, i) > 0) continue;
                vals[m++] = arg[j];
            }
            r = q_fold(w->agg, vals, m, w->star, w->distinct, ",");
            free(vals);
        }
        w->wval[i] = r;
    }
#undef SAME_PART
    for (size_t i = 0; i < U * (size_t)np; i++) enlng_free_val(&pk[i]);
    for (size_t i = 0; i < U * (size_t)no; i++) enlng_free_val(&ctx.keys[i]);
    for (size_t i = 0; i < U; i++) enlng_free_val(&arg[i]);
    free(pk);
    free(ctx.keys);
    free(arg);
    free(rn);
    return !R->err[0];
}

/* a group by / order by item that is a number or a name from the select list means that select item */
static QExpr* q_resolve_item(QExpr* e, QItem* items, int nitems, const QSet* S, bool prefer_alias, int* ordinal_err) {
    if (e->kind == EK_LIT && e->val.type == ENLNG_VAL_INT) {
        int64_t k = e->val.int_val;
        if (k < 1 || k > nitems) { *ordinal_err = (int)k; return NULL; }
        return items[k - 1].e;
    }
    if (e->kind == EK_NAME && e->mode == NM_COL && !strchr(e->text, '.')) {
        bool is_column = S && q_find_col(S, e->text) != -1;
        if (prefer_alias || !is_column) {
            for (int i = 0; i < nitems; i++) {
                if (str_ci_cmp(items[i].title, e->text) == 0 && items[i].e != e) {
                    /* a plain column with the same name resolves the same either way */
                    return items[i].e;
                }
            }
        }
    }
    return e;
}

/* ---- Lookup indexes made on demand ----
 * 'where col is value' on a table of some size asks for a hash of that column. It is made once (one pass),
 * kept while nothing in any table changes (enlngdb_mutations), and then each lookup reads only the rows
 * with that value. Rows whose value cannot be hashed (a fraction, null) are always tested too, and the whole
 * 'where' is still run on every candidate, so the answer is the same as reading every row. */
typedef struct {
    const EnlngTable* t;
    size_t rows;
    int col;
    unsigned long long mut;
    QHash* H;
    size_t* spill;
    size_t nspill;
} QIdx;
#define Q_IDX_KEEP 8
#define Q_IDX_MIN_ROWS 48
static QIdx q_idx_cache[Q_IDX_KEEP];
static int q_idx_next = 0;

static void q_idx_drop(QIdx* x) {
    qh_free(x->H);
    free(x->spill);
    memset(x, 0, sizeof(*x));
}

static bool q_idx_kept = false;      /* set by an update or insert that has already told the indexes what it did */

/* a row was appended to t (the counter went up by one for it): an index that was good just before it takes the new row in */
static void q_idx_append_note(const EnlngTable* t) {
    size_t r = t->row_count - 1;
    for (int i = 0; i < Q_IDX_KEEP; i++) {
        QIdx* c = &q_idx_cache[i];
        if (!c->H || c->t != t || c->rows != r || c->mut + 1 != enlngdb_mutations) continue;
        uint64_t hv;
        const EnlngVal* v = (size_t)c->col < (*enlngdb_row(t, r)).cell_count ? &(*enlngdb_row(t, r)).cells[c->col] : NULL;
        if (v && q_val_hash(v, &hv)) {
            qh_add(c->H, (int64_t)r, hv);
        } else {
            /* the spill list is kept from the last row up, and this is the last row */
            size_t* grown = (size_t*)realloc(c->spill, (c->nspill + 1) * sizeof(size_t));
            if (!grown) { q_idx_drop(c); continue; }
            c->spill = grown;
            memmove(c->spill + 1, c->spill, c->nspill * sizeof(size_t));
            c->spill[0] = r;
            c->nspill++;
        }
        c->rows = t->row_count;
        c->mut = enlngdb_mutations;
        q_idx_kept = true;
    }
}

/* the largest whole number in column col of t, kept between statements while nothing else changes the table */
typedef struct { const EnlngTable* t; int col; size_t rows; unsigned long long mut; int64_t max; bool seen; } QMaxCache;
static QMaxCache q_max_cache[8];
static int q_max_next = 0;

static QMaxCache* q_max_find(const EnlngTable* t, int col, bool valid_only) {
    for (int i = 0; i < 8; i++) {
        QMaxCache* m = &q_max_cache[i];
        if (m->t == t && m->col == col && (!valid_only || (m->rows == t->row_count && m->mut == enlngdb_mutations))) return m;
    }
    return NULL;
}

static void q_max_put(const EnlngTable* t, int col, int64_t max, bool seen) {
    QMaxCache* m = q_max_find(t, col, false);
    if (!m) { m = &q_max_cache[q_max_next]; q_max_next = (q_max_next + 1) % 8; }
    m->t = t; m->col = col; m->rows = t->row_count; m->mut = enlngdb_mutations; m->max = max; m->seen = seen;
    q_idx_kept = true;
}

/* an update wrote rows without moving them: an index made just before it (when the counter was 'before') stays
   good for each column the update did not change */
static void q_idx_keep(const EnlngTable* t, unsigned long long before, unsigned long long changed) {
    bool any = false;
    for (int i = 0; i < Q_IDX_KEEP; i++) {
        QIdx* c = &q_idx_cache[i];
        if (!c->H) continue;
        if (c->t == t && c->rows == t->row_count && c->mut == before && c->col < 64 && !((changed >> c->col) & 1ULL)) {
            c->mut = enlngdb_mutations;          /* the statement ends without another bump, see enlngdb_execute_statement */
            any = true;
        }
    }
    if (any) q_idx_kept = true;
}

/* a conjunct 'column = literal' of the where: the column place in S and the literal; false if none */
/* the value an expression always has, when it is one: a literal, or a bare word that stands for itself ('is Ravi') */
static const EnlngVal* q_lit_of(const QExpr* e) {
    if (!e) return NULL;
    if (e->kind == EK_LIT) return &e->val;
    if (e->kind == EK_NAME && e->mode == NM_SOFT_LIT && !strchr(e->text, '.')) return &e->val;
    return NULL;
}

/* a name that is read as a column */
static bool q_is_colname(const QExpr* e) {
    return e && e->kind == EK_NAME && !(e->mode == NM_SOFT_LIT && !strchr(e->text, '.'));
}

static bool q_where_key(const QExpr* w, const QSet* S, int* col, const EnlngVal** key) {
    if (!w) return false;
    if (w->kind == EK_AND) return q_where_key(w->a, S, col, key) || q_where_key(w->b, S, col, key);
    if (w->kind != EK_CMP || w->op != OP_EQ || !w->a || !w->b) return false;
    const QExpr* n = w->a;
    const QExpr* l = w->b;
    if (!(q_is_colname(n) && q_lit_of(l))) { n = w->b; l = w->a; }
    if (!(q_is_colname(n) && q_lit_of(l))) return false;
    int c = q_find_col(S, n->text);
    if (c < 0) return false;
    uint64_t h;
    if (!q_val_hash(q_lit_of(l), &h)) return false;
    *col = c;
    *key = q_lit_of(l);
    return true;
}

static int q_size_cmp(const void* a, const void* b) {
    size_t x = *(const size_t*)a, y = *(const size_t*)b;
    return x < y ? -1 : x > y ? 1 : 0;
}

/* Rows found in an index of the file are rows of the file. When a log was applied on it, rows were deleted, changed
   and added since: the deleted ones go, the others move up, and the changed and added rows are looked at too (the
   'where' is tested on each). out has room for q_stored_extra(t) more rows. */
static size_t q_stored_extra(const EnlngTable* t) {
    return t->wal_applied ? t->nwal_set + (t->row_count - t->wal_app_from) : 0;
}
/* an index of a damaged file can name rows the file does not have: then it is not used, and every row is read */
static bool q_stored_valid(const EnlngTable* t, const size_t* out, size_t c) {
    size_t rows = t->wal_applied && t->base_rows >= 0 ? (size_t)t->base_rows : t->row_count;
    for (size_t i = 0; i < c; i++) if (out[i] >= rows) return false;
    return true;
}
static size_t q_stored_fix(const EnlngTable* t, size_t* out, size_t c) {
    if (!t->wal_applied) return c;
    size_t w = 0;
    for (size_t i = 0; i < c; i++) {
        uint32_t b = (uint32_t)out[i];
        size_t lo2 = 0, hi2 = t->nwal_del;
        while (lo2 < hi2) { size_t m = (lo2 + hi2) / 2; uint32_t d; memcpy(&d, t->wal_del + m * 4, 4); if (d < b) lo2 = m + 1; else hi2 = m; }
        uint32_t d = 0;
        if (lo2 < t->nwal_del) memcpy(&d, t->wal_del + lo2 * 4, 4);
        if (lo2 < t->nwal_del && d == b) continue;                      /* deleted */
        size_t l3 = 0, h3 = t->nwal_set;
        while (l3 < h3) { size_t m = (l3 + h3) / 2; if (t->wal_set[m] < b) l3 = m + 1; else h3 = m; }
        if (l3 < t->nwal_set && t->wal_set[l3] == b) continue;          /* changed: added below */
        out[w++] = b - lo2;
    }
    c = w;
    for (uint32_t i = 0; i < t->nwal_set; i++) {
        uint32_t b = t->wal_set[i];
        size_t lo2 = 0, hi2 = t->nwal_del;
        while (lo2 < hi2) { size_t m = (lo2 + hi2) / 2; uint32_t d; memcpy(&d, t->wal_del + m * 4, 4); if (d < b) lo2 = m + 1; else hi2 = m; }
        out[c++] = b - lo2;
    }
    for (size_t r = t->wal_app_from; r < t->row_count; r++) out[c++] = r;
    return c;
}

/* the rows of t that can have this value in column col, in row order; NULL if no index could be used */
/* the rows of a lookup index kept in the file whose hash is h, and the rows it has no hash for, in row order */
static size_t* q_stored_lookup(const EnlngTable* t, int col, uint64_t h, size_t* n_out) {
    if (!t->lazy || enlngdb_mutations != enlngdb_loaded_at || !enlngdb_stored_check(t)) return NULL;
    for (int k = 0; k < t->nstored; k++) {
        if (t->stored[k].col != col) continue;
        const unsigned char* at = t->stored[k].at;
        uint32_t n = t->stored[k].n, ns = t->stored[k].nspill;
        size_t lo = 0, hi = n;
        while (lo < hi) {
            size_t m = lo + (hi - lo) / 2;
            uint64_t mh;
            memcpy(&mh, at + m * 12, 8);
            if (mh < h) lo = m + 1; else hi = m;
        }
        size_t e = lo;
        while (e < n) { uint64_t mh; memcpy(&mh, at + e * 12, 8); if (mh != h) break; e++; }
        size_t extra = t->wal_applied ? t->nwal_set + (t->row_count - t->wal_app_from) : 0;
        size_t* out = (size_t*)malloc((e - lo + ns + extra + 1) * sizeof(size_t));
        if (!out) return NULL;
        size_t c = 0;
        for (size_t i = lo; i < e; i++) { uint32_t r; memcpy(&r, at + i * 12 + 8, 4); out[c++] = r; }
        for (uint32_t i = 0; i < ns; i++) { uint32_t r; memcpy(&r, t->stored[k].spill + (size_t)i * 4, 4); out[c++] = r; }
        if (!q_stored_valid(t, out, c)) { free(out); return NULL; }
        c = q_stored_fix(t, out, c);
        if (c > 1) qsort(out, c, sizeof(size_t), q_size_cmp);
        *n_out = c;
        return out;
    }
    return NULL;
}

static size_t* q_idx_lookup(const EnlngTable* t, int col, const EnlngVal* key, size_t* n_out) {
    uint64_t h;
    if (t->lazy && q_val_hash(key, &h)) {
        size_t* got = q_stored_lookup(t, col, h, n_out);
        if (got) return got;
    }
    if (t->row_count < Q_IDX_MIN_ROWS) return NULL;
    if (!q_val_hash(key, &h)) return NULL;
    QIdx* x = NULL;
    for (int i = 0; i < Q_IDX_KEEP; i++) {
        QIdx* c = &q_idx_cache[i];
        if (c->H && c->t == t && c->col == col && c->rows == t->row_count && c->mut == enlngdb_mutations) { x = c; break; }
    }
    if (!x) {
        for (int i = 0; i < Q_IDX_KEEP; i++) {
            QIdx* c = &q_idx_cache[i];
            if (c->H && c->t == t && c->col == col) { x = c; break; }     /* the same one, now out of date */
        }
        if (!x) { x = &q_idx_cache[q_idx_next]; q_idx_next = (q_idx_next + 1) % Q_IDX_KEEP; }
        q_idx_drop(x);
        x->t = t; x->rows = t->row_count; x->col = col; x->mut = enlngdb_mutations;
        x->H = qh_new(t->row_count);
        x->spill = (size_t*)malloc((t->row_count + 1) * sizeof(size_t));
        for (size_t r = t->row_count; r-- > 0;) {
            uint64_t hv;
            const EnlngVal* v = (size_t)col < (*enlngdb_row(t, r)).cell_count ? &(*enlngdb_row(t, r)).cells[col] : NULL;
            if (v && q_val_hash(v, &hv)) qh_add(x->H, (int64_t)r, hv);
            else x->spill[x->nspill++] = r;                               /* filled from the last row up */
        }
    }
    size_t* out = (size_t*)malloc((t->row_count + 1) * sizeof(size_t));
    size_t n = 0;
    for (int64_t e = qh_first(x->H, h); e >= 0; e = qh_next(x->H, e, h)) out[n++] = (size_t)x->H->item[e];
    for (size_t i = 0; i < x->nspill; i++) out[n++] = x->spill[i];
    /* rows added after the index was made were put in front of the others, so they are sorted into row order here */
    if (n > 1) qsort(out, n, sizeof(size_t), q_size_cmp);
    *n_out = n;
    return out;
}


/* ---- A range index: 'where col > 5', '<', '>=', '<=', 'between a and b' ----
 * Numbers and texts do not sort together ("10" and "9" compare as text with each other, as numbers with a
 * number), so a range index keeps the numbers of a column in one sorted list and its texts in another. A
 * bound that is a number looks only at the numbers in its range and at every text (a text can still pass,
 * like "90" > 5); a bound that is a text looks at the texts in its range and at every number. Other values
 * (true/false) are always looked at, nulls never pass. The whole 'where' is still tested on each candidate,
 * so the answer is the same as reading every row. Kept like the lookup index above. */
typedef struct {
    const EnlngTable* t;
    size_t rows;
    int col;
    unsigned long long mut;
    double* nv;                 /* the numbers, ascending */
    size_t* nr;                 /* ... and their rows */
    size_t nn;
    size_t* sr;                 /* rows with a text, in the order of the texts */
    size_t ns;
    size_t* other;              /* rows with any other kind of value */
    size_t no;
} QRIdx;

#define Q_RIDX_KEEP 4
static QRIdx q_ridx_cache[Q_RIDX_KEEP];
static int q_ridx_next = 0;

static void q_ridx_drop(QRIdx* x) {
    free(x->nv); free(x->nr); free(x->sr); free(x->other);
    memset(x, 0, sizeof(*x));
}

typedef struct { double v; size_t r; } QNumRow;
static int q_numrow_cmp(const void* a, const void* b) {
    const QNumRow* x = (const QNumRow*)a;
    const QNumRow* y = (const QNumRow*)b;
    if (x->v < y->v) return -1;
    if (x->v > y->v) return 1;
    return x->r < y->r ? -1 : x->r > y->r ? 1 : 0;
}
static const EnlngTable* q_rs_t = NULL;
static int q_rs_col = 0;
static const char* q_rs_text(size_t r) {
    const EnlngVal* v = &(*enlngdb_row(q_rs_t, r)).cells[q_rs_col];
    return v->str_val ? v->str_val : "";
}
static int q_textrow_cmp(const void* a, const void* b) {
    size_t x = *(const size_t*)a, y = *(const size_t*)b;
    int c = str_ci_cmp(q_rs_text(x), q_rs_text(y));
    if (c) return c;
    return x < y ? -1 : x > y ? 1 : 0;
}

/* where a value goes in a range index: 1 number, 2 text, 3 other, 0 null (left out) */
static int q_range_class(const EnlngVal* v, double* d) {
    if (!v || v->type == ENLNG_VAL_NULL) return 0;
    if (v->type == ENLNG_VAL_INT) { *d = (double)v->int_val; return 1; }
    if (v->type == ENLNG_VAL_DOUBLE) { *d = v->double_val; return 1; }
    if (v->type == ENLNG_VAL_STRING) return 2;
    return 3;
}

static QRIdx* q_ridx_get(const EnlngTable* t, int col) {
    for (int i = 0; i < Q_RIDX_KEEP; i++) {
        QRIdx* c = &q_ridx_cache[i];
        if (c->t == t && c->col == col && c->rows == t->row_count && c->mut == enlngdb_mutations && c->nv) return c;
    }
    QRIdx* x = NULL;
    for (int i = 0; i < Q_RIDX_KEEP && !x; i++) if (q_ridx_cache[i].t == t && q_ridx_cache[i].col == col) x = &q_ridx_cache[i];
    if (!x) { x = &q_ridx_cache[q_ridx_next]; q_ridx_next = (q_ridx_next + 1) % Q_RIDX_KEEP; }
    q_ridx_drop(x);
    size_t n = t->row_count;
    QNumRow* nums = (QNumRow*)malloc((n + 1) * sizeof(QNumRow));
    x->sr = (size_t*)malloc((n + 1) * sizeof(size_t));
    x->other = (size_t*)malloc((n + 1) * sizeof(size_t));
    if (!nums || !x->sr || !x->other) { free(nums); q_ridx_drop(x); return NULL; }
    for (size_t r = 0; r < n; r++) {
        const EnlngVal* v = (size_t)col < (*enlngdb_row(t, r)).cell_count ? &(*enlngdb_row(t, r)).cells[col] : NULL;
        double d = 0;
        int k = q_range_class(v, &d);
        if (k == 1) { nums[x->nn].v = d; nums[x->nn].r = r; x->nn++; }
        else if (k == 2) x->sr[x->ns++] = r;
        else if (k == 3) x->other[x->no++] = r;
    }
    qsort(nums, x->nn, sizeof(QNumRow), q_numrow_cmp);
    q_rs_t = t;
    q_rs_col = col;
    qsort(x->sr, x->ns, sizeof(size_t), q_textrow_cmp);
    x->nv = (double*)malloc((x->nn + 1) * sizeof(double));
    x->nr = (size_t*)malloc((x->nn + 1) * sizeof(size_t));
    if (!x->nv || !x->nr) { free(nums); q_ridx_drop(x); return NULL; }
    for (size_t i = 0; i < x->nn; i++) { x->nv[i] = nums[i].v; x->nr[i] = nums[i].r; }
    free(nums);
    x->t = t;
    x->col = col;
    x->rows = n;
    x->mut = enlngdb_mutations;
    return x;
}

/* a text of the file (len letters, no zero byte at its end) against a bound, as str_ci_cmp does */
static int q_filetext_cmp(const char* s, size_t len, const char* b) {
    for (size_t i = 0; i < len; i++) {
        int d = tolower((unsigned char)s[i]) - tolower((unsigned char)b[i]);
        if (d) return d;
        if (!b[i]) return 1;
    }
    return b[len] ? -1 : 0;
}
/* ... and its first plen letters against a start */
static int q_filetext_prefix(const char* s, size_t len, const char* p, size_t plen) {
    for (size_t i = 0; i < plen; i++) {
        if (i >= len) return -1;
        int d = tolower((unsigned char)s[i]) - tolower((unsigned char)p[i]);
        if (d) return d;
    }
    return 0;
}

/* The column in order, as the file keeps it (for its key, unique columns and one-column indexes): a range or the
   start of a text is found by halving, reading only the texts it compares, so a script that opens a file for one
   range reads the rows of the range and no others. kind 1: numbers from dlo to dhi; kind 2: texts from slo to shi,
   or that start with prefix. *decided says the file has the column in order: then the answer is the rows, or NULL
   for 'read every row' (most rows are in the range), and no index is made in memory. */
static size_t* q_stored_range(const EnlngTable* t, int col, int kind, bool has_lo, double dlo, const char* slo, bool has_hi, double dhi,
                              const char* shi, const char* prefix, size_t plen, size_t* n_out, bool* decided) {
    *decided = false;
    if (!t->lazy || enlngdb_mutations != enlngdb_loaded_at || !enlngdb_stored_check(t)) return NULL;
    for (int k = 0; k < t->nstored; k++) {
        if (t->stored[k].col != col || !t->stored[k].has_range) continue;
        const unsigned char* nums = t->stored[k].nums;
        const unsigned char* texts = t->stored[k].texts;
        const unsigned char* others = t->stored[k].others;
        size_t nn = t->stored[k].nn, ns = t->stored[k].ns, no = t->stored[k].no;
        size_t from = 0, to = 0;
        if (kind == 1) {
            const double eps = 1e-9;
            size_t a = 0, b = nn;
            if (has_lo) { size_t l = 0, h = nn; while (l < h) { size_t m = l + (h - l) / 2; double v; memcpy(&v, nums + m * 12, 8); if (v < dlo - eps) l = m + 1; else h = m; } a = l; }
            if (has_hi) { size_t l = a, h = nn; while (l < h) { size_t m = l + (h - l) / 2; double v; memcpy(&v, nums + m * 12, 8); if (v <= dhi + eps) l = m + 1; else h = m; } b = l; }
            from = a; to = b < a ? a : b;
        } else {
            size_t a = 0, b = ns;
            for (int side = 0; side < 2; side++) {
                const char* bound = prefix ? prefix : side == 0 ? slo : shi;
                if (!bound) continue;
                size_t l = side == 0 ? 0 : a, h = ns;
                while (l < h) {
                    size_t m = l + (h - l) / 2;
                    uint32_t r;
                    memcpy(&r, texts + m * 4, 4);
                    size_t len = 0;
                    const char* s = enlngdb_base_text(t, r, col, &len);
                    if (!s) return NULL;                    /* not what the index says: read the rows */
                    int c = prefix ? q_filetext_prefix(s, len, prefix, plen) : q_filetext_cmp(s, len, bound);
                    if (side == 0 ? c < 0 : c <= 0) l = m + 1; else h = m;
                }
                if (side == 0) a = l; else b = l;
            }
            from = a; to = b < a ? a : b;
        }
        *decided = true;
        size_t n = (to - from) + (kind == 1 ? ns : nn) + no;
        size_t extra = q_stored_extra(t);
        if ((n + extra) * 2 > t->row_count) return NULL;
        size_t* out = (size_t*)malloc((n + extra + 1) * sizeof(size_t));
        if (!out) return NULL;
        size_t c = 0;
        uint32_t r;
        if (kind == 1) {
            for (size_t i = from; i < to; i++) { memcpy(&r, nums + i * 12 + 8, 4); out[c++] = r; }
            for (size_t i = 0; i < ns; i++) { memcpy(&r, texts + i * 4, 4); out[c++] = r; }
        } else {
            for (size_t i = from; i < to; i++) { memcpy(&r, texts + i * 4, 4); out[c++] = r; }
            for (size_t i = 0; i < nn; i++) { memcpy(&r, nums + i * 12 + 8, 4); out[c++] = r; }
        }
        for (size_t i = 0; i < no; i++) { memcpy(&r, others + i * 4, 4); out[c++] = r; }
        if (!q_stored_valid(t, out, c)) { free(out); *decided = false; return NULL; }
        c = q_stored_fix(t, out, c);
        if (c > 1) qsort(out, c, sizeof(size_t), q_size_cmp);
        *n_out = c;
        return out;
    }
    return NULL;
}

/* a bound of a range: lo/hi may be NULL (open); returns the candidate rows in row order, or NULL to read every row */
static size_t* q_ridx_lookup(const EnlngTable* t, int col, const EnlngVal* lo, const EnlngVal* hi, size_t* n_out) {
    if (t->row_count < Q_IDX_MIN_ROWS || (!lo && !hi)) return NULL;
    double dlo = 0, dhi = 0;
    int klo = lo ? q_range_class(lo, &dlo) : 0, khi = hi ? q_range_class(hi, &dhi) : 0;
    if ((lo && (klo == 0 || klo == 3)) || (hi && (khi == 0 || khi == 3))) return NULL;
    if (lo && hi && klo != khi) hi = NULL;          /* a number and a text: one bound is enough */
    int kind = lo ? klo : khi;
    {
        bool decided = false;
        size_t* got = q_stored_range(t, col, kind, lo != NULL, dlo, lo && kind == 2 ? (lo->str_val ? lo->str_val : "") : NULL, hi != NULL, dhi,
                                     hi && kind == 2 ? (hi->str_val ? hi->str_val : "") : NULL, NULL, 0, n_out, &decided);
        if (decided) return got;
    }
    QRIdx* x = q_ridx_get(t, col);
    if (!x) return NULL;
    size_t from = 0, to = 0, nmore = 0;
    if (kind == 1) {
        const double eps = 1e-9;
        size_t a = 0, b = x->nn;
        if (lo) { size_t l = 0, h = x->nn; while (l < h) { size_t m = l + (h - l) / 2; if (x->nv[m] < dlo - eps) l = m + 1; else h = m; } a = l; }
        if (hi) { size_t l = a, h = x->nn; while (l < h) { size_t m = l + (h - l) / 2; if (x->nv[m] <= dhi + eps) l = m + 1; else h = m; } b = l; }
        from = a; to = b < a ? a : b;
        nmore = x->ns + x->no;
    } else {
        q_rs_t = t;
        q_rs_col = col;
        const char* slo = lo ? (lo->str_val ? lo->str_val : "") : NULL;
        const char* shi = hi ? (hi->str_val ? hi->str_val : "") : NULL;
        size_t a = 0, b = x->ns;
        if (slo) { size_t l = 0, h = x->ns; while (l < h) { size_t m = l + (h - l) / 2; if (str_ci_cmp(q_rs_text(x->sr[m]), slo) < 0) l = m + 1; else h = m; } a = l; }
        if (shi) { size_t l = a, h = x->ns; while (l < h) { size_t m = l + (h - l) / 2; if (str_ci_cmp(q_rs_text(x->sr[m]), shi) <= 0) l = m + 1; else h = m; } b = l; }
        from = a; to = b < a ? a : b;
        nmore = x->nn + x->no;
    }
    size_t n = (to - from) + nmore;
    if (n * 2 > t->row_count) return NULL;        /* most rows: reading them in order is quicker */
    size_t* out = (size_t*)malloc((n + 1) * sizeof(size_t));
    if (!out) return NULL;
    size_t k = 0;
    if (kind == 1) {
        for (size_t i = from; i < to; i++) out[k++] = x->nr[i];
        for (size_t i = 0; i < x->ns; i++) out[k++] = x->sr[i];
    } else {
        for (size_t i = from; i < to; i++) out[k++] = x->sr[i];
        for (size_t i = 0; i < x->nn; i++) out[k++] = x->nr[i];
    }
    for (size_t i = 0; i < x->no; i++) out[k++] = x->other[i];
    if (k > 1) qsort(out, k, sizeof(size_t), q_size_cmp);
    *n_out = k;
    return out;
}

/* a conjunct 'col > literal' (or <, >=, <=, between): the column and its bounds; false if none */
static void q_where_range_walk(const QExpr* w, const QSet* S, int* col, const EnlngVal** lo, const EnlngVal** hi) {
    if (!w) return;
    if (w->kind == EK_AND) { q_where_range_walk(w->a, S, col, lo, hi); q_where_range_walk(w->b, S, col, lo, hi); return; }
    if (w->kind == EK_BETWEEN && !w->neg && q_is_colname(w->a) && q_lit_of(w->b) && q_lit_of(w->c)) {
        int c = q_find_col(S, w->a->text);
        if (c < 0 || (*col >= 0 && c != *col)) return;
        *col = c;
        if (!*lo) *lo = q_lit_of(w->b);
        if (!*hi) *hi = q_lit_of(w->c);
        return;
    }
    if (w->kind != EK_CMP || !w->a || !w->b) return;
    int op = w->op;
    if (op != OP_GT && op != OP_GTE && op != OP_LT && op != OP_LTE) return;
    const QExpr* n = w->a;
    const QExpr* l = w->b;
    if (!(q_is_colname(n) && q_lit_of(l))) {
        n = w->b; l = w->a;
        op = op == OP_GT ? OP_LT : op == OP_GTE ? OP_LTE : op == OP_LT ? OP_GT : OP_GTE;    /* 5 < col is col > 5 */
    }
    if (!(q_is_colname(n) && q_lit_of(l))) return;      /* a bare word on the right is a text, not a column */
    int c = q_find_col(S, n->text);
    if (c < 0 || (*col >= 0 && c != *col)) return;
    *col = c;
    if ((op == OP_GT || op == OP_GTE) && !*lo) *lo = q_lit_of(l);
    if ((op == OP_LT || op == OP_LTE) && !*hi) *hi = q_lit_of(l);
}

static bool q_where_range(const QExpr* w, const QSet* S, int* col, const EnlngVal** lo, const EnlngVal** hi) {
    *col = -1;
    *lo = *hi = NULL;
    q_where_range_walk(w, S, col, lo, hi);
    return *col >= 0 && (*lo || *hi);
}

/* rows at[0..n) (ascending) went away: the range index learns the new places of the others */
static size_t q_shift_list(size_t* list, size_t cnt, const size_t* at, size_t n, double* vals) {
    size_t w = 0;
    for (size_t i = 0; i < cnt; i++) {
        size_t r = list[i];
        size_t lo = 0, hi = n;
        while (lo < hi) { size_t m = lo + (hi - lo) / 2; if (at[m] < r) lo = m + 1; else hi = m; }
        if (lo < n && at[lo] == r) continue;
        if (vals) vals[w] = vals[i];
        list[w++] = r - lo;
    }
    return w;
}

static void q_ridx_remap(QRIdx* c, const size_t* at, size_t n) {
    c->nn = q_shift_list(c->nr, c->nn, at, n, c->nv);
    c->ns = q_shift_list(c->sr, c->ns, at, n, NULL);
    c->no = q_shift_list(c->other, c->no, at, n, NULL);
    c->rows -= n;
}

/* a row was appended to t (the counter went up by one for it): a range index good just before takes it in */
static void q_ridx_append_note(const EnlngTable* t) {
    size_t r = t->row_count - 1;
    for (int i = 0; i < Q_RIDX_KEEP; i++) {
        QRIdx* c = &q_ridx_cache[i];
        if (!c->t || c->t != t || c->rows != r || c->mut + 1 != enlngdb_mutations) continue;
        const EnlngVal* v = (size_t)c->col < (*enlngdb_row(t, r)).cell_count ? &(*enlngdb_row(t, r)).cells[c->col] : NULL;
        double d = 0;
        int k = q_range_class(v, &d);
        bool good = true;
        if (k == 1) {
            double* nv = (double*)realloc(c->nv, (c->nn + 1) * sizeof(double));
            if (nv) c->nv = nv;
            size_t* nr = nv ? (size_t*)realloc(c->nr, (c->nn + 1) * sizeof(size_t)) : NULL;
            if (nr) c->nr = nr;
            if (!nv || !nr) good = false;
            else {
                size_t l = 0, h = c->nn;
                while (l < h) { size_t m = l + (h - l) / 2; if (c->nv[m] <= d) l = m + 1; else h = m; }
                memmove(c->nv + l + 1, c->nv + l, (c->nn - l) * sizeof(double));
                memmove(c->nr + l + 1, c->nr + l, (c->nn - l) * sizeof(size_t));
                c->nv[l] = d;
                c->nr[l] = r;
                c->nn++;
            }
        } else if (k == 2) {
            size_t* sr = (size_t*)realloc(c->sr, (c->ns + 1) * sizeof(size_t));
            if (!sr) good = false;
            else {
                c->sr = sr;
                q_rs_t = t;
                q_rs_col = c->col;
                const char* s = q_rs_text(r);
                size_t l = 0, h = c->ns;
                while (l < h) { size_t m = l + (h - l) / 2; if (str_ci_cmp(q_rs_text(c->sr[m]), s) <= 0) l = m + 1; else h = m; }
                memmove(c->sr + l + 1, c->sr + l, (c->ns - l) * sizeof(size_t));
                c->sr[l] = r;
                c->ns++;
            }
        } else if (k == 3) {
            size_t* o = (size_t*)realloc(c->other, (c->no + 1) * sizeof(size_t));
            if (!o) good = false;
            else { c->other = o; c->other[c->no++] = r; }
        }
        if (!good) { q_ridx_drop(c); continue; }
        c->rows = t->row_count;
        c->mut = enlngdb_mutations;
        q_idx_kept = true;
    }
}

/* an update that changed only some columns: range indexes of the others stay good */
static void q_ridx_keep(const EnlngTable* t, unsigned long long before, unsigned long long changed) {
    for (int i = 0; i < Q_RIDX_KEEP; i++) {
        QRIdx* c = &q_ridx_cache[i];
        if (!c->nv) continue;
        if (c->t == t && c->rows == t->row_count && c->mut == before && c->col < 64 && !((changed >> c->col) & 1ULL)) {
            c->mut = enlngdb_mutations;
            q_idx_kept = true;
        }
    }
}


/* ---- A text index for 'like "%abc%"': every three letters of every text ----
 * Each text of the column is cut into pieces of three letters (ignoring case), and each piece knows the rows
 * whose text has it. 'like "%dra%"' (or 'like "dra"', which looks anywhere) reads only the rows that have every
 * piece of its longest part between % and _ ("dr" "ra" -> "dra"), and every number and other value, which are
 * compared as text too. A part shorter than three letters reads every row. Kept like the indexes above. */
typedef struct {
    const EnlngTable* t;
    size_t rows;
    int col;
    unsigned long long mut;
    QHash* H;                   /* item: a row; hash: a piece of three letters */
    size_t* other;              /* rows whose value is not a text (and not null) */
    size_t no;
} QGIdx;

#define Q_GIDX_KEEP 2
static QGIdx q_gidx_cache[Q_GIDX_KEEP];
static int q_gidx_next = 0;

static void q_gidx_drop(QGIdx* x) {
    qh_free(x->H);
    free(x->other);
    memset(x, 0, sizeof(*x));
}

/* three letters as one number, spread over 64 bits (each piece gets its own number) */
static uint64_t q_tri(unsigned char a, unsigned char b, unsigned char c) {
    uint64_t g = ((uint64_t)tolower(a) << 16) | ((uint64_t)tolower(b) << 8) | (uint64_t)tolower(c);
    return (g + 1) * 0x9E3779B97F4A7C15ULL;
}

static QGIdx* q_gidx_get(const EnlngTable* t, int col) {
    for (int i = 0; i < Q_GIDX_KEEP; i++) {
        QGIdx* c = &q_gidx_cache[i];
        if (c->H && c->t == t && c->col == col && c->rows == t->row_count && c->mut == enlngdb_mutations) return c;
    }
    QGIdx* x = NULL;
    for (int i = 0; i < Q_GIDX_KEEP && !x; i++) if (q_gidx_cache[i].t == t && q_gidx_cache[i].col == col) x = &q_gidx_cache[i];
    if (!x) { x = &q_gidx_cache[q_gidx_next]; q_gidx_next = (q_gidx_next + 1) % Q_GIDX_KEEP; }
    q_gidx_drop(x);
    x->H = qh_new(t->row_count * 4 + 16);
    x->other = (size_t*)malloc((t->row_count + 1) * sizeof(size_t));
    if (!x->H || !x->other) { q_gidx_drop(x); return NULL; }
    for (size_t r = 0; r < t->row_count; r++) {
        const EnlngVal* v = (size_t)col < (*enlngdb_row(t, r)).cell_count ? &(*enlngdb_row(t, r)).cells[col] : NULL;
        if (!v || v->type == ENLNG_VAL_NULL) continue;
        if (v->type != ENLNG_VAL_STRING) { x->other[x->no++] = r; continue; }
        const unsigned char* s = (const unsigned char*)(v->str_val ? v->str_val : "");
        size_t len = strlen((const char*)s);
        for (size_t i = 0; i + 2 < len; i++) qh_add(x->H, (int64_t)r, q_tri(s[i], s[i + 1], s[i + 2]));
    }
    x->t = t;
    x->col = col;
    x->rows = t->row_count;
    x->mut = enlngdb_mutations;
    return x;
}

/* the rows of one piece, in row order, without repeats */
static size_t* q_gidx_piece(const QGIdx* x, uint64_t h, size_t* n) {
    size_t cap = 16, k = 0;
    size_t* out = (size_t*)malloc(cap * sizeof(size_t));
    if (!out) return NULL;
    for (int64_t e = qh_first(x->H, h); e >= 0; e = qh_next(x->H, e, h)) {
        if (k >= cap) {
            cap *= 2;
            size_t* grown = (size_t*)realloc(out, cap * sizeof(size_t));
            if (!grown) { free(out); return NULL; }
            out = grown;
        }
        out[k++] = (size_t)x->H->item[e];
    }
    if (k > 1) qsort(out, k, sizeof(size_t), q_size_cmp);
    size_t w = 0;
    for (size_t i = 0; i < k; i++) if (w == 0 || out[w - 1] != out[i]) out[w++] = out[i];
    *n = w;
    return out;
}

/* 'col like pattern' that a text index can help: the longest part between % and _ has three letters or more */
static size_t* q_gidx_lookup(const EnlngTable* t, int col, const char* pat, size_t* n_out) {
    if (t->row_count < Q_IDX_MIN_ROWS) return NULL;
    const char* best = NULL;
    size_t blen = 0;
    for (const char* p = pat; *p;) {
        size_t k = strcspn(p, "%_");
        if (k > blen) { best = p; blen = k; }
        p += k;
        if (*p) p++;
    }
    if (blen < 3) return NULL;
    QGIdx* x = q_gidx_get(t, col);
    if (!x) return NULL;
    const unsigned char* f = (const unsigned char*)best;
    size_t n = 0;
    size_t* rows = NULL;
    for (size_t i = 0; i + 2 < blen; i++) {
        size_t m = 0;
        size_t* one = q_gidx_piece(x, q_tri(f[i], f[i + 1], f[i + 2]), &m);
        if (!one) { free(rows); return NULL; }
        if (!rows) { rows = one; n = m; }
        else {
            /* rows that have every piece so far */
            size_t a = 0, b = 0, w = 0;
            while (a < n && b < m) {
                if (rows[a] < one[b]) a++;
                else if (one[b] < rows[a]) b++;
                else { rows[w++] = rows[a]; a++; b++; }
            }
            n = w;
            free(one);
        }
        if (n == 0) break;
    }
    /* numbers and other values are compared as text: they are always looked at */
    size_t* all = (size_t*)malloc((n + x->no + 1) * sizeof(size_t));
    if (!all) { free(rows); return NULL; }
    memcpy(all, rows, n * sizeof(size_t));
    memcpy(all + n, x->other, x->no * sizeof(size_t));
    free(rows);
    size_t total = n + x->no;
    if (total * 2 > t->row_count) { free(all); return NULL; }
    if (total > 1) qsort(all, total, sizeof(size_t), q_size_cmp);
    *n_out = total;
    return all;
}

/* a conjunct 'col like "..."' (not 'not like') */
static bool q_where_like(const QExpr* w, const QSet* S, int* col, const char** pat) {
    if (!w) return false;
    if (w->kind == EK_AND) return q_where_like(w->a, S, col, pat) || q_where_like(w->b, S, col, pat);
    if (w->kind != EK_LIKE || w->neg || !q_is_colname(w->a) || !q_lit_of(w->b)) return false;
    const EnlngVal* pv = q_lit_of(w->b);
    if (pv->type != ENLNG_VAL_STRING || !pv->str_val) return false;
    int c = q_find_col(S, w->a->text);
    if (c < 0) return false;
    *col = c;
    *pat = pv->str_val;
    return true;
}

/* rows at[0..n) (ascending) went away: the entries of a hash learn the new places of the others */
static void q_hash_remap(QHash* H, const size_t* at, size_t n) {
    size_t w = 0;
    for (size_t e = 0; e < H->n; e++) {
        size_t r = (size_t)H->item[e];
        size_t lo = 0, hi = n;
        while (lo < hi) { size_t m = lo + (hi - lo) / 2; if (at[m] < r) lo = m + 1; else hi = m; }
        if (lo < n && at[lo] == r) continue;
        H->item[w] = (int64_t)(r - lo);
        H->hv[w] = H->hv[e];
        w++;
    }
    H->n = w;
    qh_rehash(H, H->nb);
}

static void q_gidx_remap(QGIdx* c, const size_t* at, size_t n) {
    q_hash_remap(c->H, at, n);
    c->no = q_shift_list(c->other, c->no, at, n, NULL);
    c->rows -= n;
}

static void q_gidx_keep(const EnlngTable* t, unsigned long long before, unsigned long long changed) {
    for (int i = 0; i < Q_GIDX_KEEP; i++) {
        QGIdx* c = &q_gidx_cache[i];
        if (!c->H) continue;
        if (c->t == t && c->rows == t->row_count && c->mut == before && c->col < 64 && !((changed >> c->col) & 1ULL)) {
            c->mut = enlngdb_mutations;
            q_idx_kept = true;
        }
    }
}


/* the first plen characters of s against p, ignoring case (s may be shorter) */
static int q_prefix_cmp(const char* s, const char* p, size_t plen) {
    for (size_t i = 0; i < plen; i++) {
        int a = tolower((unsigned char)s[i]), b = tolower((unsigned char)p[i]);
        if (a != b) return a - b;
        if (!a) return 0;
    }
    return 0;
}

/* 'col like "abc%"': the texts that start with the part before the first % or _ (they sit together in the range
   index), and every number and other value (they are compared as text too); NULL to read every row */
static size_t* q_ridx_prefix(const EnlngTable* t, int col, const char* prefix, size_t plen, size_t* n_out) {
    if (t->row_count < Q_IDX_MIN_ROWS || plen == 0) return NULL;
    {
        bool decided = false;
        size_t* got = q_stored_range(t, col, 2, false, 0, NULL, false, 0, NULL, prefix, plen, n_out, &decided);
        if (decided) return got;
    }
    QRIdx* x = q_ridx_get(t, col);
    if (!x) return NULL;
    q_rs_t = t;
    q_rs_col = col;
    size_t l = 0, h = x->ns;
    while (l < h) { size_t m = l + (h - l) / 2; if (q_prefix_cmp(q_rs_text(x->sr[m]), prefix, plen) < 0) l = m + 1; else h = m; }
    size_t a = l;
    h = x->ns;
    while (l < h) { size_t m = l + (h - l) / 2; if (q_prefix_cmp(q_rs_text(x->sr[m]), prefix, plen) <= 0) l = m + 1; else h = m; }
    size_t b = l;
    size_t n = (b - a) + x->nn + x->no;
    if (n * 2 > t->row_count) return NULL;
    size_t* out = (size_t*)malloc((n + 1) * sizeof(size_t));
    if (!out) return NULL;
    size_t k = 0;
    for (size_t i = a; i < b; i++) out[k++] = x->sr[i];
    for (size_t i = 0; i < x->nn; i++) out[k++] = x->nr[i];
    for (size_t i = 0; i < x->no; i++) out[k++] = x->other[i];
    if (k > 1) qsort(out, k, sizeof(size_t), q_size_cmp);
    *n_out = k;
    return out;
}

/* a conjunct 'col like "abc%"' (not 'not like', and starting with a letter that is not % or _) */
static bool q_where_prefix(const QExpr* w, const QSet* S, int* col, const char** prefix, size_t* plen) {
    if (!w) return false;
    if (w->kind == EK_AND) return q_where_prefix(w->a, S, col, prefix, plen) || q_where_prefix(w->b, S, col, prefix, plen);
    if (w->kind != EK_LIKE || w->neg || !q_is_colname(w->a) || !q_lit_of(w->b)) return false;
    const EnlngVal* pv = q_lit_of(w->b);
    if (pv->type != ENLNG_VAL_STRING || !pv->str_val) return false;
    const char* pat = pv->str_val;
    size_t k = strcspn(pat, "%_");
    if (k == 0 || pat[k] == '\0') return false;     /* no wildcard: 'like' then looks for the text anywhere */
    int c = q_find_col(S, w->a->text);
    if (c < 0) return false;
    *col = c;
    *prefix = pat;
    *plen = k;
    return true;
}

/* the file keeps a lookup index (or, with ordered, the column in order) for this column */
static bool q_stored_has(const EnlngTable* t, int col, bool ordered) {
    if (t->nstored && !enlngdb_stored_check(t)) return false;
    for (int k = 0; k < t->nstored; k++) if (t->stored[k].col == col && (!ordered || t->stored[k].has_range)) return true;
    return false;
}

/* two lists of rows in row order, joined without repeats */
static size_t* q_rows_union(size_t* a, size_t na, size_t* b, size_t nb, size_t* n_out) {
    size_t* out = (size_t*)malloc((na + nb + 1) * sizeof(size_t));
    if (!out) { free(a); free(b); return NULL; }
    size_t i = 0, j = 0, k = 0;
    while (i < na || j < nb) {
        size_t v;
        if (j >= nb || (i < na && a[i] < b[j])) v = a[i++];
        else if (i >= na || b[j] < a[i]) v = b[j++];
        else { v = a[i++]; j++; }
        if (k == 0 || out[k - 1] != v) out[k++] = v;
    }
    free(a);
    free(b);
    *n_out = k;
    return out;
}

/* The rows of t that can pass the 'where' w, in row order, from the indexes; NULL when they do not help and every
   row is read. 'a or b' needs both sides found; in an 'and', 'column is value' is used first, then a range or
   'like "abc%"', then an 'or' inside it. The whole 'where' is still tested on each row given. */
static size_t* q_where_cands(const EnlngTable* t, const QExpr* w, const QSet* S, size_t* n_out) {
    *n_out = 0;
    if (!w || t->row_count < Q_IDX_MIN_ROWS) return NULL;
    if (w->kind == EK_OR) {
        size_t na = 0, nb = 0;
        size_t* a = q_where_cands(t, w->a, S, &na);
        if (!a) return NULL;
        size_t* b = q_where_cands(t, w->b, S, &nb);
        if (!b) { free(a); return NULL; }
        return q_rows_union(a, na, b, nb, n_out);
    }
    int col = -1;
    const EnlngVal* key = NULL;
    size_t* c = NULL;
    bool has_key = q_where_key(w, S, &col, &key);
    if (t->lazy && enlngdb_mutations == enlngdb_loaded_at && !(has_key && q_stored_has(t, col, false))) {
        /* the file was just opened, and it keeps no lookup index for the 'column is value' here (or there is none):
           a range or the start of a text that the file keeps in order is used first, because an index made in
           memory would read every row */
        const EnlngVal *flo = NULL, *fhi = NULL;
        int fcol = -1;
        if (q_where_range(w, S, &fcol, &flo, &fhi) && q_stored_has(t, fcol, true)) c = q_ridx_lookup(t, fcol, flo, fhi, n_out);
        if (c) return c;
        const char* fprefix = NULL;
        size_t fplen = 0;
        if (q_where_prefix(w, S, &fcol, &fprefix, &fplen) && q_stored_has(t, fcol, true)) c = q_ridx_prefix(t, fcol, fprefix, fplen, n_out);
        if (c) return c;
    }
    if (has_key) c = q_idx_lookup(t, col, key, n_out);
    if (c) return c;
    const EnlngVal *lo = NULL, *hi = NULL;
    if (q_where_range(w, S, &col, &lo, &hi)) c = q_ridx_lookup(t, col, lo, hi, n_out);
    if (c) return c;
    const char* prefix = NULL;
    size_t plen = 0;
    if (q_where_prefix(w, S, &col, &prefix, &plen)) c = q_ridx_prefix(t, col, prefix, plen, n_out);
    if (c) return c;
    const char* pat = NULL;
    if (q_where_like(w, S, &col, &pat)) c = q_gidx_lookup(t, col, pat, n_out);
    if (c) return c;
    if (w->kind == EK_AND) {
        c = q_where_cands(t, w->a, S, n_out);
        if (!c) c = q_where_cands(t, w->b, S, n_out);
        return c;
    }
    return NULL;
}

static bool q_exec_one(QRun* R, QQuery* q, const QEnv* outer, QSet* O) {
    /* count(*) of a whole table, and nothing else: the number of rows is known without reading them */
    bool counting = q->count_style ? q->nsel == 0 :
                    (q->nsel == 1 && !q->sel[0].star && q->sel[0].e && q->sel[0].e->kind == EK_AGG && q->sel[0].e->agg == QA_COUNT &&
                     q->sel[0].e->star && !q->sel[0].e->distinct && q->sel[0].e->win == QW_NONE);
    if (counting && q->has_from && q->nsrc == 1 && !q->src[0].sub && !q->where && q->ngroup == 0 && !q->having &&
        !q->next && q->nwith == 0 && !q->distinct && q->limit != 0 && q->offset == 0 && R->nctes == 0) {
        EnlngTable* t = enlngdb_get_table(R->db, q->src[0].table);
        if (t && !t->view_sql[0]) {
            O->ncols = 1;
            snprintf(O->names[0], sizeof(O->names[0]), "%s", q->count_style ? "count(*)" : q->sel[0].title);
            EnlngVal* row = q_row_new(1);
            row[0] = enlng_int((int64_t)t->row_count);
            q_set_add(O, row);
            return true;
        }
    }
    bool ok = false;
    QSet* S = qs_new();
    QItem* items = (QItem*)calloc(Q_MAX_COLS, sizeof(QItem));     /* on the heap: subqueries go deep */
    int nitems = 0;
    QUnit* units = NULL;
    size_t nunits = 0;
    EnlngVal* nullrow = NULL;
    EnlngVal* keys = NULL;
    size_t* cands = NULL;
    char reals[Q_MAX_SRC][64], aliases[Q_MAX_SRC][64];
    QExpr* owned_on[Q_MAX_SRC] = {0};
    char err[300] = "";

    if (!q->has_from) q_set_add(S, q_row_new(0));       /* select 1 + 1: one row with no columns */
    bool where_done = false;
    EnlngTable* only = NULL;
    if (q->has_from && q->nsrc == 1 && q->where && !q->src[0].sub) {
        bool is_cte = false;
        for (int i = 0; i < R->nctes; i++) is_cte = is_cte || str_ci_cmp(R->ctes[i].name, q->src[0].table) == 0;
        EnlngTable* t = is_cte ? NULL : enlngdb_get_table(R->db, q->src[0].table);
        if (t && !t->view_sql[0] && t->col_count <= Q_MAX_COLS) only = t;
    }
    if (only) {
        /* one table and a 'where': each row is tested in the table, and only the rows that pass are copied */
        q_normalize_rows(only);
        for (int c = 0; c < only->col_count; c++) snprintf(S->names[c], sizeof(S->names[0]), "%s.%s", q->src[0].alias, only->columns[c].name);
        S->ncols = only->col_count;
        if (!q_check(R, q->where, S, outer, false, false, err, sizeof(err))) { snprintf(R->err, sizeof(R->err), "%s", err); goto done; }
        size_t ncand = 0;
        cands = q_where_cands(only, q->where, S, &ncand);
        size_t scan = cands ? ncand : only->row_count;
        for (size_t i = 0; i < scan; i++) {
            size_t r = cands ? cands[i] : i;
            QEnv E = {S, (*enlngdb_row(only, r)).cells, NULL, 0, false, 0, outer, R};
            EnlngVal t = q_eval(&E, q->where);
            bool hit = q_truth(&t);
            enlng_free_val(&t);
            if (R->err[0]) goto done;
            if (!hit) continue;
            EnlngVal* row = q_row_new(S->ncols);
            for (int c = 0; c < S->ncols; c++) row[c] = enlng_copy_val(&(*enlngdb_row(only, r)).cells[c]);
            q_set_add(S, row);
        }
        where_done = true;
    } else if (q->has_from) {
        if (!q_load_source(R, &q->src[0], outer, S)) goto done;
        snprintf(reals[0], sizeof(reals[0]), "%s", q->src[0].table[0] ? q->src[0].table : q->src[0].alias);
        snprintf(aliases[0], sizeof(aliases[0]), "%s", q->src[0].alias);
        for (int si = 1; si < q->nsrc; si++) {
            QSrc* s = &q->src[si];
            snprintf(reals[si], sizeof(reals[0]), "%s", s->table[0] ? s->table : s->alias);
            snprintf(aliases[si], sizeof(aliases[0]), "%s", s->alias);
            for (int p = 0; p < si; p++) {
                if (str_ci_cmp(aliases[p], s->alias) == 0) {
                    snprintf(R->err, sizeof(R->err), "the name '%s' is used for two tables; give one of them another name: from %s as other_name", s->alias, s->table[0] ? s->table : "...");
                    goto done;
                }
            }
            QSet* B = qs_new();
            if (!q_load_source(R, s, outer, B)) { q_set_free(B); goto done; }
            if (S->ncols + B->ncols > Q_MAX_COLS) {
                q_set_free(B);
                snprintf(R->err, sizeof(R->err), "the joined tables have more than %d columns", Q_MAX_COLS);
                goto done;
            }
            QSet* J = qs_new();
            J->ncols = S->ncols + B->ncols;
            for (int c = 0; c < S->ncols; c++) strcpy(J->names[c], S->names[c]);
            for (int c = 0; c < B->ncols; c++) strcpy(J->names[S->ncols + c], B->names[c]);

            /* how the rows match: 'on ...', 'using (...)', or the key columns by their names; none for a cross join */
            QExpr* on = s->on;
            JoinKind jk = (JoinKind)s->jk;
            if (jk != JK_CROSS && !on && s->natural) {
                /* every column name that both sides have, each matched */
                QExpr* all = NULL;
                char shared[300] = "";
                for (int c = 0; c < B->ncols; c++) {
                    const char* nm = q_short(B->names[c]);
                    int left = -1, nleft = 0;
                    for (int l = 0; l < S->ncols; l++) if (str_ci_cmp(q_short(S->names[l]), nm) == 0) { left = l; nleft++; }
                    if (nleft == 0) continue;
                    if (nleft > 1) {
                        snprintf(R->err, sizeof(R->err), "for the natural join, more than one table before %s has a column '%s'; write the 'on' instead", s->alias, nm);
                        q_free_expr(all);
                        q_set_free(B); q_set_free(J);
                        goto done;
                    }
                    QExpr* eq = q_eq_names(S->names[left], B->names[c]);
                    if (!all) all = eq;
                    else { QExpr* both = qe_new(EK_AND); both->a = all; both->b = eq; all = both; }
                    size_t k = strlen(shared);
                    snprintf(shared + k, sizeof(shared) - k, "%s%s", k ? ", " : "", nm);
                }
                if (!all) {
                    snprintf(R->err, sizeof(R->err), "for the natural join, %s has no column with the same name as a column before it; write the 'on' instead", s->alias);
                    q_set_free(B); q_set_free(J);
                    goto done;
                }
                on = owned_on[si] = all;
            } else if (jk != JK_CROSS && !on) {
                if (s->using_col[0]) {
                    int left = -1, nleft = 0;
                    for (int c = 0; c < S->ncols; c++) if (str_ci_cmp(q_short(S->names[c]), s->using_col) == 0) { left = c; nleft++; }
                    char rname[130];
                    snprintf(rname, sizeof(rname), "%s.%s", s->alias, s->using_col);
                    if (nleft != 1 || q_find_col(B, rname) < 0) {
                        snprintf(R->err, sizeof(R->err), "'using (%s)' needs exactly one column %s before the join and one in %s", s->using_col, s->using_col, s->alias);
                        q_set_free(B); q_set_free(J);
                        goto done;
                    }
                    on = owned_on[si] = q_eq_names(S->names[left], rname);
                } else {
                    QPair pairs[4];
                    int ways = q_guess_on(S, reals, aliases, si, B, s->alias, reals[si], pairs, 4);
                    if (ways != 1) {
                        q_guess_error(R->err, sizeof(R->err), S, s->alias, pairs, ways > 4 ? 4 : ways);
                        q_set_free(B); q_set_free(J);
                        goto done;
                    }
                    on = owned_on[si] = q_eq_names(pairs[0].l, pairs[0].r);
                }
            }
            if (on && !q_check(R, on, J, outer, false, false, err, sizeof(err))) {
                snprintf(R->err, sizeof(R->err), "%s", err);
                q_set_free(B); q_set_free(J);
                goto done;
            }

            bool* b_hit = (bool*)calloc(B->nrows + 1, sizeof(bool));
            EnlngVal* both = q_row_new(J->ncols);
            /* a hash join when 'on' has left.col = right.col: the rows of the new table by that value, in order */
            int jl = -1, jr = -1;
            QHash* JH = NULL;
            size_t* spill = NULL;       /* rows of the new table whose value cannot be hashed (in order) */
            size_t nspill = 0;
            size_t* cand = NULL;
            if (on && B->nrows > 8 && q_join_eq_cols(on, J, S->ncols, &jl, &jr)) {
                JH = qh_new(B->nrows);
                spill = (size_t*)malloc((B->nrows + 1) * sizeof(size_t));
                cand = (size_t*)malloc((B->nrows + 1) * sizeof(size_t));
                for (size_t b = B->nrows; b-- > 0;) {
                    uint64_t h;
                    if (B->rows[b][jr].type == ENLNG_VAL_NULL) continue;     /* null never equals anything */
                    if (q_val_hash(&B->rows[b][jr], &h)) qh_add(JH, (int64_t)b, h);
                }
                for (size_t b = 0; b < B->nrows; b++) {
                    uint64_t h;
                    if (B->rows[b][jr].type != ENLNG_VAL_NULL && !q_val_hash(&B->rows[b][jr], &h)) spill[nspill++] = b;
                }
            }
            for (size_t a = 0; a < S->nrows && !R->err[0]; a++) {
                bool matched = false;
                size_t ncand = B->nrows;
                if (JH) {
                    /* the rows that can match: the same hash, and the ones that could not be hashed; in table order */
                    uint64_t h;
                    const EnlngVal* lv = &S->rows[a][jl];
                    if (lv->type == ENLNG_VAL_NULL) ncand = 0;
                    else if (q_val_hash(lv, &h)) {
                        size_t nh = 0;
                        size_t i = 0, k = 0;
                        size_t* hit = cand + 0;
                        size_t tmp_n = 0;
                        size_t* tmp = (size_t*)malloc((B->nrows + 1) * sizeof(size_t));
                        for (int64_t x = qh_first(JH, h); x >= 0; x = qh_next(JH, x, h)) tmp[tmp_n++] = (size_t)JH->item[x];
                        /* the chain is in table order (rows were added from the last); merge with the spill rows */
                        while (i < tmp_n || k < nspill) {
                            if (k >= nspill || (i < tmp_n && tmp[i] < spill[k])) hit[nh++] = tmp[i++];
                            else hit[nh++] = spill[k++];
                        }
                        free(tmp);
                        ncand = nh;
                    } else {
                        ncand = B->nrows;   /* a value with a fraction: every row is looked at */
                        for (size_t b = 0; b < B->nrows; b++) cand[b] = b;
                    }
                }
                for (size_t bi = 0; bi < ncand; bi++) {
                    size_t b = JH ? cand[bi] : bi;
                    memcpy(both, S->rows[a], (size_t)S->ncols * sizeof(EnlngVal));
                    memcpy(both + S->ncols, B->rows[b], (size_t)B->ncols * sizeof(EnlngVal));
                    if (on) {
                        QEnv E = {J, both, NULL, 0, false, 0, outer, R};
                        EnlngVal t = q_eval(&E, on);
                        bool hit = q_truth(&t);
                        enlng_free_val(&t);
                        if (!hit) continue;
                    }
                    matched = true;
                    b_hit[b] = true;
                    EnlngVal* row = q_row_new(J->ncols);
                    for (int c = 0; c < J->ncols; c++) row[c] = enlng_copy_val(&both[c]);
                    q_set_add(J, row);
                }
                if (!matched && (jk == JK_LEFT || jk == JK_FULL)) {
                    EnlngVal* row = q_row_new(J->ncols);
                    for (int c = 0; c < S->ncols; c++) row[c] = enlng_copy_val(&S->rows[a][c]);
                    for (int c = S->ncols; c < J->ncols; c++) row[c] = enlng_null();
                    q_set_add(J, row);
                }
            }
            if (jk == JK_RIGHT || jk == JK_FULL) {
                for (size_t b = 0; b < B->nrows; b++) {
                    if (b_hit[b]) continue;
                    EnlngVal* row = q_row_new(J->ncols);
                    for (int c = 0; c < S->ncols; c++) row[c] = enlng_null();
                    for (int c = 0; c < B->ncols; c++) row[S->ncols + c] = enlng_copy_val(&B->rows[b][c]);
                    q_set_add(J, row);
                }
            }
            free(b_hit);
            free(both);
            qh_free(JH);
            free(spill);
            free(cand);
            q_set_free(B);
            q_set_free(S);
            S = J;
            if (R->err[0]) goto done;
        }
    }

    /* where */
    if (q->where && !where_done) {
        if (!q_check(R, q->where, S, outer, false, false, err, sizeof(err))) { snprintf(R->err, sizeof(R->err), "%s", err); goto done; }
        size_t keep = 0;
        for (size_t r = 0; r < S->nrows; r++) {
            QEnv E = {S, S->rows[r], NULL, 0, false, 0, outer, R};
            EnlngVal t = q_eval(&E, q->where);
            bool hit = q_truth(&t);
            enlng_free_val(&t);
            if (R->err[0]) goto done;
            if (hit) {
                S->rows[keep++] = S->rows[r];
            } else {
                for (int c = 0; c < S->ncols; c++) enlng_free_val(&S->rows[r][c]);
                free(S->rows[r]);
            }
        }
        S->nrows = keep;
    }

    /* what to show */
    bool joined = q->nsrc > 1;
    QExpr* made[Q_MAX_COLS * 2];
    int nmade = 0;
    (void)made; (void)nmade;
    if (q->count_style || (q->all_cols && q->ngroup)) {
        for (int g = 0; g < q->ngroup && nitems < Q_MAX_COLS - 1; g++) {
            items[nitems].e = q->group[g];
            if (q->group[g]->kind == EK_NAME) snprintf(items[nitems].title, sizeof(items[0].title), "%s", q->group[g]->text);
            else snprintf(items[nitems].title, sizeof(items[0].title), "group %d", g + 1);
            nitems++;
        }
        QExpr* cnt = qe_new(EK_AGG);
        cnt->agg = QA_COUNT;
        cnt->star = true;
        snprintf(cnt->text, sizeof(cnt->text), "count");
        items[nitems].e = cnt;
        items[nitems].owned = true;
        snprintf(items[nitems].title, sizeof(items[0].title), "count(*)");
        nitems++;
    } else if (q->all_cols) {
        for (int c = 0; c < S->ncols && nitems < Q_MAX_COLS; c++, nitems++) {
            QExpr* n = qe_new(EK_NAME);
            snprintf(n->text, sizeof(n->text), "%s", S->names[c]);
            items[nitems].e = n;
            items[nitems].owned = true;
            snprintf(items[nitems].title, sizeof(items[0].title), "%s", joined ? S->names[c] : q_short(S->names[c]));
        }
    } else {
        for (int i = 0; i < q->nsel; i++) {
            QSel* sel = &q->sel[i];
            if (sel->star) {
                bool any = false;
                for (int c = 0; c < S->ncols && nitems < Q_MAX_COLS; c++) {
                    if (sel->star_table[0]) {
                        size_t tl = strlen(sel->star_table);
                        if (!(strncmp(S->names[c], sel->star_table, tl) == 0 && S->names[c][tl] == '.')) continue;
                    }
                    any = true;
                    QExpr* n = qe_new(EK_NAME);
                    snprintf(n->text, sizeof(n->text), "%s", S->names[c]);
                    items[nitems].e = n;
                    items[nitems].owned = true;
                    snprintf(items[nitems].title, sizeof(items[0].title), "%s", (joined || sel->star_table[0]) ? S->names[c] : q_short(S->names[c]));
                    nitems++;
                }
                if (!any && sel->star_table[0]) { snprintf(R->err, sizeof(R->err), "there is no table called '%s' in this query", sel->star_table); goto done; }
            } else {
                if (nitems >= Q_MAX_COLS) { snprintf(R->err, sizeof(R->err), "the result has more than %d columns; name the ones to show", Q_MAX_COLS); goto done; }
                items[nitems].e = sel->e;
                snprintf(items[nitems].title, sizeof(items[0].title), "%s", sel->title);
                nitems++;
            }
        }
    }
    if (S->ncols > 0 && nitems == 0 && q->has_from) { snprintf(R->err, sizeof(R->err), "nothing to show"); goto done; }

    for (int i = 0; i < nitems; i++) {
        if (!q_check(R, items[i].e, S, outer, true, true, err, sizeof(err))) { snprintf(R->err, sizeof(R->err), "%s", err); goto done; }
    }

    /* group by, order by: numbers and names from the select list mean those items */
    QExpr* gx[Q_MAX_GROUP];
    for (int g = 0; g < q->ngroup; g++) {
        int bad = 0;
        gx[g] = q_resolve_item(q->group[g], items, nitems, S, false, &bad);
        if (!gx[g]) { snprintf(R->err, sizeof(R->err), "'group by %d' is not a column of the result", bad); goto done; }
        if (q_has_agg(gx[g])) { snprintf(R->err, sizeof(R->err), "'group by' cannot use a total such as sum() or count()"); goto done; }
        if (!q_check(R, gx[g], S, outer, false, false, err, sizeof(err))) { snprintf(R->err, sizeof(R->err), "%s", err); goto done; }
    }
    bool grouped = q->ngroup > 0 || q->having != NULL || q->count_style;
    for (int i = 0; i < nitems && !grouped; i++) grouped = q_has_agg(items[i].e);
    QExpr* ox[Q_MAX_ORD];
    for (int k = 0; k < q->nord; k++) {
        int bad = 0;
        ox[k] = q_resolve_item(q->ord[k].e, items, nitems, S, true, &bad);
        if (!ox[k]) { snprintf(R->err, sizeof(R->err), "'order by %d' is not a column of the result", bad); goto done; }
        if (q_has_agg(ox[k])) grouped = grouped || true;
        if (!q_check(R, ox[k], S, outer, true, true, err, sizeof(err))) { snprintf(R->err, sizeof(R->err), "%s", err); goto done; }
    }
    if (q->having && !q_check(R, q->having, S, outer, true, false, err, sizeof(err))) { snprintf(R->err, sizeof(R->err), "%s", err); goto done; }

    /* the rows, or the groups of rows, that the result is made of */
    if (grouped) {
        nullrow = q_row_new(S->ncols);
        for (int c = 0; c < S->ncols; c++) nullrow[c] = enlng_null();
        size_t cap = 16;
        units = (QUnit*)calloc(cap, sizeof(QUnit));
        EnlngVal* gk = (EnlngVal*)calloc((size_t)(q->ngroup ? q->ngroup : 1) * (S->nrows + 1), sizeof(EnlngVal));
        size_t* first = (size_t*)calloc(S->nrows + 1, sizeof(size_t));
        size_t* of = (size_t*)calloc(S->nrows + 1, sizeof(size_t));
        int ng = q->ngroup;
        for (size_t r = 0; r < S->nrows; r++) {
            QEnv E = {S, S->rows[r], NULL, 0, false, 0, outer, R};
            for (int g = 0; g < ng; g++) gk[r * ng + g] = q_eval(&E, gx[g]);
            if (R->err[0]) { free(gk); free(first); free(of); goto done; }
            size_t u = nunits;
            if (ng > 0) {
                for (size_t k = 0; k < nunits; k++) {
                    if (q_rows_same(&gk[first[k] * ng], &gk[r * ng], ng)) { u = k; break; }
                }
            } else if (nunits > 0) {
                u = 0;
            }
            if (u == nunits) {
                if (nunits >= cap) { cap *= 2; units = (QUnit*)realloc(units, cap * sizeof(QUnit)); }
                first[nunits] = r;
                units[nunits].row = S->rows[r];
                units[nunits].mem = NULL;
                units[nunits].nmem = 0;
                nunits++;
            }
            of[r] = u;
        }
        for (size_t r = 0; r < S->nrows; r++) units[of[r]].nmem++;
        for (size_t u = 0; u < nunits; u++) { units[u].mem = (EnlngVal**)malloc((units[u].nmem + 1) * sizeof(EnlngVal*)); units[u].nmem = 0; }
        for (size_t r = 0; r < S->nrows; r++) units[of[r]].mem[units[of[r]].nmem++] = S->rows[r];
        for (size_t i = 0; i < S->nrows * (size_t)ng; i++) enlng_free_val(&gk[i]);
        free(gk); free(first); free(of);
        if (ng == 0 && nunits == 0) {
            /* a total of no rows is still one answer */
            units[0].row = nullrow;
            units[0].mem = (EnlngVal**)malloc(sizeof(EnlngVal*));
            units[0].nmem = 0;
            nunits = 1;
        }
        /* having */
        if (q->having) {
            size_t keep = 0;
            for (size_t u = 0; u < nunits; u++) {
                QEnv E = {S, units[u].row, units[u].mem, units[u].nmem, true, u, outer, R};
                EnlngVal t = q_eval(&E, q->having);
                bool hit = q_truth(&t);
                enlng_free_val(&t);
                if (R->err[0]) goto done;
                if (hit) units[keep++] = units[u];
                else free(units[u].mem);
            }
            nunits = keep;
        }
    } else {
        units = (QUnit*)calloc(S->nrows + 1, sizeof(QUnit));
        for (size_t r = 0; r < S->nrows; r++) units[r].row = S->rows[r];
        nunits = S->nrows;
    }

    /* window functions: one value for each row or group */
    QExpr* wins[16];
    int nwins = 0;
    for (int i = 0; i < nitems; i++) q_collect_wins(items[i].e, wins, &nwins, 16);
    for (int k = 0; k < q->nord; k++) q_collect_wins(ox[k], wins, &nwins, 16);
    for (int i = 0; i < nwins; i++) {
        if (!q_compute_window(R, wins[i], S, units, nunits, grouped, outer)) goto done;
    }

    /* project the items and the sort keys */
    O->ncols = nitems;
    for (int i = 0; i < nitems; i++) snprintf(O->names[i], sizeof(O->names[0]), "%s", items[i].title);
    int nord = q->nord;
    keys = (EnlngVal*)calloc(nunits * (size_t)(nord ? nord : 1) + 1, sizeof(EnlngVal));
    for (size_t u = 0; u < nunits; u++) {
        QEnv E = {S, units[u].row, units[u].mem, units[u].nmem, grouped, u, outer, R};
        EnlngVal* row = q_row_new(nitems);
        for (int i = 0; i < nitems; i++) row[i] = q_eval(&E, items[i].e);
        for (int k = 0; k < nord; k++) keys[u * nord + k] = q_eval(&E, ox[k]);
        q_set_add(O, row);
        if (R->err[0]) goto done;
    }

    /* distinct */
    if (q->distinct) {
        size_t keep = 0;
        for (size_t r = 0; r < O->nrows; r++) {
            bool seen = false;
            for (size_t k = 0; k < keep && !seen; k++) seen = q_rows_same(O->rows[k], O->rows[r], O->ncols);
            if (seen) {
                for (int c = 0; c < O->ncols; c++) enlng_free_val(&O->rows[r][c]);
                free(O->rows[r]);
                O->rows[r] = NULL;
            } else {
                if (keep != r) {
                    O->rows[keep] = O->rows[r];
                    for (int k = 0; k < nord; k++) {
                        enlng_free_val(&keys[keep * nord + k]);
                        keys[keep * nord + k] = keys[r * nord + k];
                        keys[r * nord + k] = enlng_null();
                    }
                }
                keep++;
            }
        }
        O->nrows = keep;
    }

    /* order by */
    if (nord > 0 && O->nrows > 1) {
        QSortCtx ctx;
        ctx.n = nord;
        ctx.keys = keys;
        for (int k = 0; k < nord; k++) ctx.desc[k] = q->ord[k].desc;
        size_t* idx = (size_t*)malloc(O->nrows * sizeof(size_t));
        for (size_t i = 0; i < O->nrows; i++) idx[i] = i;
        q_sort_idx(idx, O->nrows, &ctx);
        EnlngVal** sorted = (EnlngVal**)malloc(O->nrows * sizeof(EnlngVal*));
        for (size_t i = 0; i < O->nrows; i++) sorted[i] = O->rows[idx[i]];
        memcpy(O->rows, sorted, O->nrows * sizeof(EnlngVal*));
        free(sorted);
        free(idx);
    }

    /* top / limit / offset */
    {
        size_t from_row = (size_t)q->offset < O->nrows ? (size_t)q->offset : O->nrows;
        size_t to_row = O->nrows;
        if (q->limit >= 0 && from_row + (size_t)q->limit < to_row) to_row = from_row + (size_t)q->limit;
        for (size_t r = 0; r < O->nrows; r++) {
            if (r >= from_row && r < to_row) continue;
            for (int c = 0; c < O->ncols; c++) enlng_free_val(&O->rows[r][c]);
            free(O->rows[r]);
            O->rows[r] = NULL;
        }
        size_t keep = 0;
        for (size_t r = from_row; r < to_row; r++) O->rows[keep++] = O->rows[r];
        O->nrows = keep;
    }
    ok = true;

done:
    free(cands);
    if (!ok) {
        if (!R->err[0] && err[0]) snprintf(R->err, sizeof(R->err), "%s", err);
        if (O->nrows) q_set_clear(O);
    }
    if (keys) {
        for (size_t i = 0; i < nunits * (size_t)(q->nord ? q->nord : 1); i++) enlng_free_val(&keys[i]);
        free(keys);
    }
    if (units) {
        for (size_t u = 0; u < nunits; u++) free(units[u].mem);
        free(units);
    }
    if (nullrow) {
        for (int c = 0; c < S->ncols; c++) enlng_free_val(&nullrow[c]);
        free(nullrow);
    }
    for (int i = 0; i < nitems; i++) if (items[i].owned) q_free_expr(items[i].e);
    free(items);
    for (int i = 0; i < Q_MAX_SRC; i++) q_free_expr(owned_on[i]);
    q_set_free(S);
    return ok;
}

static bool q_exec_one(QRun* R, QQuery* q, const QEnv* outer, QSet* O);

/* with recursive name as (first query union [all] query that uses name): the second query runs on the rows
   found in the round before, until a round finds nothing new */
static bool q_recursive_cte(QRun* R, int ci, const QEnv* outer) {
    QQuery* cq = R->ctes[ci].q;
    const char* name = R->ctes[ci].name;
    if (!cq->next || cq->next->next || (cq->setop != SO_UNION && cq->setop != SO_UNION_ALL)) {
        snprintf(R->err, sizeof(R->err), "a recursive 'with %s' is two queries joined by union or union all: the starting rows, then the query that uses %s", name, name);
        return false;
    }
    if (cq->ncord || cq->climit >= 0 || cq->coffset) {
        snprintf(R->err, sizeof(R->err), "'order by' and 'limit' go in the query after the recursive 'with %s', not inside it", name);
        return false;
    }
    bool all = cq->setop == SO_UNION_ALL;
    QQuery* step = cq->next;
    cq->next = NULL;
    QSet* result = qs_new();
    bool ok = q_exec_one(R, cq, outer, result);
    cq->next = step;
    if (!ok) { q_set_free(result); return false; }
    if (!all) q_dedupe(result);
    QRowSet seen;
    qrs_init(&seen, result->nrows + 16);
    for (size_t r = 0; r < result->nrows; r++) qrs_add(&seen, result->rows[r], result->ncols, r);

    /* the rows of the last round, under the name */
    QSet* work = qs_new();
    work->ncols = result->ncols;
    for (int c = 0; c < result->ncols; c++) snprintf(work->names[c], sizeof(work->names[0]), "%s", result->names[c]);
    for (size_t r = 0; r < result->nrows; r++) {
        EnlngVal* row = q_row_new(result->ncols);
        for (int c = 0; c < result->ncols; c++) row[c] = enlng_copy_val(&result->rows[r][c]);
        q_set_add(work, row);
    }
    int round = 0;
    const int max_rounds = 10000;
    const size_t max_rows = 1000000;
    while (ok && work->nrows > 0) {
        if (++round > max_rounds) {
            snprintf(R->err, sizeof(R->err), "the recursive 'with %s' was stopped after %d rounds; make sure its second query finds no new rows at some point (a 'where' that stops it)", name, max_rounds);
            ok = false;
            break;
        }
        R->ctes[ci].rows = work;
        QSet* T = qs_new();
        ok = q_exec_one(R, step, outer, T);
        R->ctes[ci].rows = NULL;
        if (ok && T->ncols != result->ncols) {
            snprintf(R->err, sizeof(R->err), "the two queries of the recursive 'with %s' must show the same number of columns (%d and %d)", name, result->ncols, T->ncols);
            ok = false;
        }
        QSet* next = qs_new();
        next->ncols = result->ncols;
        for (int c = 0; c < result->ncols; c++) snprintf(next->names[c], sizeof(next->names[0]), "%s", result->names[c]);
        for (size_t r = 0; ok && r < T->nrows; r++) {
            EnlngVal* row = T->rows[r];
            if (!all && qrs_has(&seen, result->rows, row, result->ncols)) continue;
            T->rows[r] = NULL;
            EnlngVal* copy = q_row_new(result->ncols);
            for (int c = 0; c < result->ncols; c++) copy[c] = enlng_copy_val(&row[c]);
            q_set_add(result, row);
            qrs_add(&seen, row, result->ncols, result->nrows - 1);
            q_set_add(next, copy);
        }
        q_set_free(T);
        q_set_free(work);
        work = next;
        if (ok && result->nrows > max_rows) {
            snprintf(R->err, sizeof(R->err), "the recursive 'with %s' made more than %lu rows and was stopped; make sure it comes to an end", name, (unsigned long)max_rows);
            ok = false;
        }
    }
    q_set_free(work);
    qrs_free(&seen);
    if (!ok) { q_set_free(result); return false; }
    R->ctes[ci].rows = result;
    return true;
}

static bool q_exec(QRun* R, QQuery* q, const QEnv* outer, QSet* out) {
    int saved = R->nctes;
    bool ok = true;
    for (int i = 0; i < q->nwith; i++) {
        if (R->nctes >= 32) break;
        R->ctes[R->nctes].name = q->with[i].name;
        R->ctes[R->nctes].q = q->with[i].q;
        R->ctes[R->nctes].rows = NULL;
        R->nctes++;
        /* a recursive one that uses its own name is worked out now; one that does not is an ordinary one */
        if (q->with[i].rec && q->with[i].q->next && !q_recursive_cte(R, R->nctes - 1, outer)) { ok = false; break; }
    }
    if (ok) ok = q_exec_one(R, q, outer, out);
    for (QQuery* cur = q; ok && cur->next; cur = cur->next) {
        QSet* T = qs_new();
        ok = q_exec_one(R, cur->next, outer, T);
        if (ok && T->ncols != out->ncols) {
            snprintf(R->err, sizeof(R->err), "the queries of a union must show the same number of columns (%d and %d)", out->ncols, T->ncols);
            ok = false;
        }
        if (ok) {
            int op = cur->setop;
            if (op == SO_UNION_ALL || op == SO_UNION) {
                for (size_t r = 0; r < T->nrows; r++) q_set_add(out, T->rows[r]);
                T->nrows = 0;
                if (op == SO_UNION) q_dedupe(out);
            } else {
                size_t keep = 0;
                QRowSet TX;
                qrs_init(&TX, T->nrows);
                for (size_t k = 0; k < T->nrows; k++) qrs_add(&TX, T->rows[k], T->ncols, k);
                for (size_t r = 0; r < out->nrows; r++) {
                    bool in_t = qrs_has(&TX, T->rows, out->rows[r], out->ncols);
                    if (in_t == (op == SO_INTERSECT)) {
                        out->rows[keep++] = out->rows[r];
                    } else {
                        for (int c = 0; c < out->ncols; c++) enlng_free_val(&out->rows[r][c]);
                        free(out->rows[r]);
                    }
                }
                out->nrows = keep;
                qrs_free(&TX);
                q_dedupe(out);
            }
        }
        q_set_free(T);
    }
    /* order by / limit after the last part of a union */
    if (ok && q->next && (q->ncord || q->climit >= 0 || q->coffset)) {
        int n = q->ncord;
        if (n > 0 && out->nrows > 1) {
            EnlngVal* keys = (EnlngVal*)calloc(out->nrows * (size_t)n + 1, sizeof(EnlngVal));
            QItem* items = (QItem*)calloc(Q_MAX_COLS, sizeof(QItem));
            for (int i = 0; i < out->ncols && i < Q_MAX_COLS; i++) snprintf(items[i].title, sizeof(items[0].title), "%s", out->names[i]);
            for (size_t r = 0; r < out->nrows && ok; r++) {
                QEnv E = {out, out->rows[r], NULL, 0, false, 0, NULL, R};
                for (int k = 0; k < n && ok; k++) {
                    QExpr* x = q->cord[k].e;
                    if (x->kind == EK_LIT && x->val.type == ENLNG_VAL_INT) {
                        int64_t pos = x->val.int_val;
                        if (pos < 1 || pos > out->ncols) { snprintf(R->err, sizeof(R->err), "'order by %lld' is not a column of the result", (long long)pos); ok = false; break; }
                        keys[r * n + k] = enlng_copy_val(&out->rows[r][pos - 1]);
                    } else {
                        char err[300];
                        if (!q_check(R, x, out, NULL, false, false, err, sizeof(err))) { snprintf(R->err, sizeof(R->err), "%s", err); ok = false; break; }
                        keys[r * n + k] = q_eval(&E, x);
                        if (R->err[0]) ok = false;
                    }
                }
            }
            if (ok) {
                QSortCtx ctx;
                ctx.n = n;
                ctx.keys = keys;
                for (int k = 0; k < n; k++) ctx.desc[k] = q->cord[k].desc;
                size_t* idx = (size_t*)malloc(out->nrows * sizeof(size_t));
                for (size_t i = 0; i < out->nrows; i++) idx[i] = i;
                q_sort_idx(idx, out->nrows, &ctx);
                EnlngVal** sorted = (EnlngVal**)malloc(out->nrows * sizeof(EnlngVal*));
                for (size_t i = 0; i < out->nrows; i++) sorted[i] = out->rows[idx[i]];
                memcpy(out->rows, sorted, out->nrows * sizeof(EnlngVal*));
                free(sorted);
                free(idx);
            }
            for (size_t i = 0; i < out->nrows * (size_t)n; i++) enlng_free_val(&keys[i]);
            free(keys);
            free(items);
        }
        if (ok) {
            size_t from_row = (size_t)q->coffset < out->nrows ? (size_t)q->coffset : out->nrows;
            size_t to_row = out->nrows;
            if (q->climit >= 0 && from_row + (size_t)q->climit < to_row) to_row = from_row + (size_t)q->climit;
            for (size_t r = 0; r < out->nrows; r++) {
                if (r >= from_row && r < to_row) continue;
                for (int c = 0; c < out->ncols; c++) enlng_free_val(&out->rows[r][c]);
                free(out->rows[r]);
                out->rows[r] = NULL;
            }
            size_t keep = 0;
            for (size_t r = from_row; r < to_row; r++) out->rows[keep++] = out->rows[r];
            out->nrows = keep;
        }
    }
    for (int i = saved; i < R->nctes; i++) {
        q_set_free(R->ctes[i].rows);
        R->ctes[i].rows = NULL;
    }
    R->nctes = saved;
    return ok;
}

/* a stored query (a view), parsed and run */
static bool q_exec_text(QRun* R, const char* sql, const QEnv* outer, QSet* out) {
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, sql);
    QP P = {L, NM_SOFT_LIT, false, false, false, false, 0};
    QQuery* q = qp_query(&P);
    bool ok = false;
    if (!q) {
        snprintf(R->err, sizeof(R->err), "%s", L->err[0] ? L->err : "the stored query could not be read");
    } else if (q_peek(L, 0)->kind != QT_END) {
        snprintf(R->err, sizeof(R->err), "I don't understand '%s' here", q_peek(L, 0)->text);
    } else {
        ok = q_exec(R, q, outer, out);
    }
    q_free_query(q);
    q_lex_free(L);
    return ok;
}

/* the old count box, for a plain "count records in t" */
static void q_print_count_box(long long k) {
    printf("+----------+\n");
    printf("| count(*) |\n");
    printf("+----------+\n");
    printf("| %-8lld |\n", k);
    printf("+----------+\n");
    printf("1 row in set (0.01 ms)\n\n");
}

/* the rows of a finished query, shown as a table */
static void q_show_set(QSet* O, double ms, bool print_output) {
    EnlngQueryResult* res = (EnlngQueryResult*)calloc(1, sizeof(EnlngQueryResult));
    res->col_count = O->ncols;
    for (int c = 0; c < O->ncols; c++) snprintf(res->columns[c].name, sizeof(res->columns[c].name), "%s", O->names[c]);
    res->rows = (EnlngRow*)calloc(O->nrows + 1, sizeof(EnlngRow));
    for (size_t r = 0; r < O->nrows; r++) {
        EnlngRow* dest = &res->rows[res->row_count++];
        dest->cell_count = O->ncols;
        dest->cells = O->rows[r];
        O->rows[r] = NULL;
    }
    res->execution_time_ms = ms;
    if (print_output) enlngdb_print_result(res);
    enlngdb_free_result(res);
}

static void q_print_plan(EnlngDatabase* db, QQuery* q) {
    int part = 1;
    for (QQuery* c = q; c; c = c->next, part++) {
        if (q->next) printf("Part %d of the union:\n", part);
        for (int i = 0; i < c->nsrc; i++) {
            QSrc* s = &c->src[i];
            const char* kind = "inner";
            switch (s->jk) { case JK_LEFT: kind = "left"; break; case JK_RIGHT: kind = "right"; break; case JK_FULL: kind = "full"; break; case JK_CROSS: kind = "cross"; break; default: break; }
            EnlngTable* t = s->table[0] ? enlngdb_get_table(db, s->table) : NULL;
            char what[160];
            if (s->sub) snprintf(what, sizeof(what), "a bracketed query");
            else if (t && t->view_sql[0]) snprintf(what, sizeof(what), "view %s", s->table);
            else if (t) snprintf(what, sizeof(what), "table %s (%lu rows)", s->table, (unsigned long)t->row_count);
            else snprintf(what, sizeof(what), "%s", s->table);
            if (i == 0) printf("  1. read every row of %s\n", what);
            else printf("  %d. %s join %s, %s\n", i + 1, kind, what, s->jk == JK_CROSS ? "every row with every row" : s->on ? "matching the 'on' condition" : s->using_col[0] ? "matching the 'using' column" : "matching the key columns by their names");
        }
        int step = c->nsrc + 1;
        if (!c->has_from) printf("  1. no table: one row of values\n");
        if (c->where) printf("  %d. keep the rows that meet 'where'\n", step++);
        if (c->ngroup) printf("  %d. group the rows by %d expression(s) and total each group\n", step++, c->ngroup);
        else if (c->count_style) printf("  %d. count the rows\n", step++);
        if (c->having) printf("  %d. keep the groups that meet 'having'\n", step++);
        if (c->distinct) printf("  %d. drop repeated rows\n", step++);
        if (c->nord || c->ncord) printf("  %d. sort the rows (%d key%s)\n", step++, c->nord + c->ncord, c->nord + c->ncord == 1 ? "" : "s");
        if (c->limit >= 0 || c->offset || c->climit >= 0 || c->coffset) printf("  %d. keep only the rows asked for with top / limit / offset\n", step++);
        if (c->next) printf("  then: %s\n", c->setop == SO_UNION ? "union (repeated rows dropped)" : c->setop == SO_UNION_ALL ? "union all" : c->setop == SO_INTERSECT ? "intersect" : "except");
    }
    printf("(EnlngDB reads tables from memory. 'where column is value' on a table of %d rows or more uses a lookup index it makes by itself.)\n\n", Q_IDX_MIN_ROWS);
}

/* find ... / select ... / with ... / count ... : parse, run and show */
static bool run_query(EnlngDatabase* db, const char* stmt, bool print_output, bool explain) {
    clock_t t0 = clock();
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, stmt);
    QP P = {L, NM_SOFT_LIT, false, false, false, false, 0};
    QQuery* q = qp_query(&P);
    bool ok = false;
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    R.print = print_output;
    if (q && q_peek(L, 0)->kind != QT_END) {
        snprintf(L->err, sizeof(L->err), "I don't understand '%s' here", q_peek(L, 0)->text);
        q_free_query(q);
        q = NULL;
    }
    if (!q) {
        if (print_output) printf("ERROR: %s.\n\n", L->err[0] ? L->err : "I could not read this query");
        q_lex_free(L);
        return false;
    }
    if (explain) {
        if (print_output) q_print_plan(db, q);
        q_free_query(q);
        q_lex_free(L);
        return true;
    }
    QSet* O = qs_new();
    ok = q_exec(&R, q, NULL, O);
    if (ok) {
        bool plain_count = q->count_style && !q->ngroup;
        if (plain_count) {
            if (print_output) q_print_count_box(O->nrows ? (long long)O->rows[0][0].int_val : 0);
        } else {
            q_show_set(O, (double)(clock() - t0) * 1000.0 / CLOCKS_PER_SEC, print_output);
        }
    } else if (!R.err_printed && print_output) {
        printf("ERROR: %s.\n\n", R.err[0] ? R.err : "the query failed");
    }
    q_set_free(O);
    q_free_query(q);
    q_lex_free(L);
    return ok;
}

/* ---- Tables: what a column holds, and what a row may be ---------------------------------------- */

static int q_col_index(const EnlngTable* t, const char* name) {
    for (int c = 0; c < t->col_count; c++) if (str_ci_cmp(t->columns[c].name, name) == 0) return c;
    return -1;
}

static void q_print_columns_of(const EnlngTable* t) {
    printf("       Its columns are:");
    for (int c = 0; c < t->col_count; c++) printf(" %s", t->columns[c].name);
    printf("\n");
}

static const char* q_kind_name(int kind) {
    switch (kind) {
        case EK_INTEGER: return "integer";
        case EK_REAL: return "real";
        case EK_TEXT: return "text";
        case EK_BOOLEAN: return "boolean";
        case EK_DATE: return "date";
        case EK_TIMESTAMP: return "timestamp";
        case EK_JSON: return "json";
        case EK_BLOB: return "blob";
        default: return "any";
    }
}

/* a type word: integer, int, real, float, text, varchar, boolean, date ... ; -1 if it is not one */
static int q_kind_word(const char* w, bool* auto_col) {
    static const struct { const char* word; int kind; bool auto_col; } kinds[] = {
        {"integer", EK_INTEGER, false}, {"int", EK_INTEGER, false}, {"bigint", EK_INTEGER, false}, {"smallint", EK_INTEGER, false},
        {"whole", EK_INTEGER, false}, {"serial", EK_INTEGER, true},
        {"real", EK_REAL, false}, {"float", EK_REAL, false}, {"double", EK_REAL, false}, {"decimal", EK_REAL, false},
        {"numeric", EK_REAL, false}, {"number", EK_REAL, false},
        {"text", EK_TEXT, false}, {"string", EK_TEXT, false}, {"varchar", EK_TEXT, false}, {"char", EK_TEXT, false},
        {"boolean", EK_BOOLEAN, false}, {"bool", EK_BOOLEAN, false},
        {"date", EK_DATE, false}, {"datetime", EK_TIMESTAMP, false}, {"timestamp", EK_TIMESTAMP, false},
        {"json", EK_JSON, false}, {"jsonb", EK_JSON, false},
        {"blob", EK_BLOB, false}, {"bytes", EK_BLOB, false}, {"binary", EK_BLOB, false}, {"bytea", EK_BLOB, false},
        {NULL, 0, false}
    };
    for (int i = 0; kinds[i].word; i++) {
        if (str_ci_cmp(w, kinds[i].word) == 0) { if (kinds[i].auto_col) *auto_col = true; return kinds[i].kind; }
    }
    return -1;
}

static void q_quote_val(const EnlngVal* v, char* buf, size_t n) {
    if (v->type == ENLNG_VAL_STRING) snprintf(buf, n, "'%s'", v->str_val ? v->str_val : "");
    else q_val_text(v, buf, n);
}

/* make a value the kind its column holds; false (and a reason) if it cannot be */
static bool q_coerce(const EnlngColumn* col, EnlngVal* v, char* err, size_t en) {
    if (v->type == ENLNG_VAL_NULL || col->kind == EK_ANY) return true;
    char shown[200];
    q_quote_val(v, shown, sizeof(shown));
    double d; bool ii; int64_t l;
    switch (col->kind) {
        case EK_INTEGER:
            if (v->type == ENLNG_VAL_INT) return true;
            if (q_num(v, &d, &ii, &l) && v->type != ENLNG_VAL_BOOL) {
                if (!ii && d != floor(d)) { snprintf(err, en, "column '%s' holds whole numbers, and %s has a fraction", col->name, shown); return false; }
                enlng_free_val(v);
                *v = enlng_int(ii ? l : (int64_t)d);
                return true;
            }
            snprintf(err, en, "column '%s' holds whole numbers, and %s is not one", col->name, shown);
            return false;
        case EK_REAL:
            if (v->type == ENLNG_VAL_DOUBLE) return true;
            if (q_num(v, &d, &ii, &l)) {
                enlng_free_val(v);
                *v = enlng_double(d);
                return true;
            }
            snprintf(err, en, "column '%s' holds numbers, and %s is not one", col->name, shown);
            return false;
        case EK_TEXT:
            if (v->type == ENLNG_VAL_STRING) return true;
            {
                char t[256];
                q_val_text(v, t, sizeof(t));
                enlng_free_val(v);
                *v = enlng_str(t);
            }
            return true;
        case EK_BOOLEAN:
            if (v->type == ENLNG_VAL_BOOL) return true;
            if (v->type == ENLNG_VAL_INT && (v->int_val == 0 || v->int_val == 1)) { bool b = v->int_val == 1; *v = enlng_bool(b); return true; }
            if (v->type == ENLNG_VAL_STRING && v->str_val) {
                const char* s = v->str_val;
                bool yes = str_ci_cmp(s, "true") == 0 || str_ci_cmp(s, "yes") == 0 || strcmp(s, "1") == 0;
                bool no = str_ci_cmp(s, "false") == 0 || str_ci_cmp(s, "no") == 0 || strcmp(s, "0") == 0;
                if (yes || no) { enlng_free_val(v); *v = enlng_bool(yes); return true; }
            }
            snprintf(err, en, "column '%s' holds true or false, and %s is neither", col->name, shown);
            return false;
        case EK_DATE:
            if (v->type == ENLNG_VAL_STRING && q_is_date_text(v->str_val)) return true;
            snprintf(err, en, "column '%s' holds a date like 2024-03-15, and %s is not one", col->name, shown);
            return false;
        case EK_TIMESTAMP: {
            int64_t secs;
            if (v->type == ENLNG_VAL_STRING && q_parse_moment(v->str_val, &secs)) {
                char b[64];
                q_fmt_moment(secs, 0, true, b, sizeof(b));     /* with Z: read again anywhere, it is the same moment */
                enlng_free_val(v);
                *v = enlng_str(b);
                return true;
            }
            snprintf(err, en, "column '%s' holds a moment like 2024-03-15 10:30:00 (a zone like +05:30 or Z may follow), and %s is not one", col->name, shown);
            return false;
        }
        case EK_JSON: {
            if (v->type == ENLNG_VAL_STRING) {
                if (v->str_val && qj_valid(v->str_val)) {
                    /* kept as written, without the spaces around it */
                    const char* st = qj_ws(v->str_val);
                    size_t l = strlen(st);
                    while (l > 0 && isspace((unsigned char)st[l - 1])) l--;
                    char* t = (char*)malloc(l + 1);
                    memcpy(t, st, l);
                    t[l] = '\0';
                    enlng_free_val(v);
                    *v = q_str_take(t);
                    return true;
                }
                snprintf(err, en, "column '%s' holds JSON, and %s is not JSON (text in JSON is in double quotes: '\"Asha\"')", col->name, shown);
                return false;
            }
            char b[64];
            if (v->type == ENLNG_VAL_BOOL) snprintf(b, sizeof(b), "%s", v->bool_val ? "true" : "false");
            else q_val_text(v, b, sizeof(b));
            enlng_free_val(v);
            *v = enlng_str(b);
            return true;
        }
        case EK_BLOB: {
            char* t = q_text_dup(v);
            char* h;
            if (q_is_hex_bytes(t)) {
                h = t;
                h[1] = 'x';
                for (char* c = h + 2; *c; c++) *c = (char)toupper((unsigned char)*c);
            } else {
                h = q_bytes_hex((const unsigned char*)t, strlen(t));     /* text: its bytes */
                free(t);
            }
            enlng_free_val(v);
            *v = q_str_take(h);
            return true;
        }
    }
    return true;
}

static int q_key_cols(const EnlngTable* t, int* cols) {
    int n = 0;
    for (int c = 0; c < t->col_count && n < 4; c++) if (t->columns[c].is_primary_key) cols[n++] = c;
    if (n == 0) {
        int id = q_col_index(t, "id");
        if (id >= 0) cols[n++] = id;
    }
    return n;
}

static bool q_has_declared_key(const EnlngTable* t) {
    for (int c = 0; c < t->col_count; c++) if (t->columns[c].is_primary_key) return true;
    return false;
}

static void q_row_env_set(const EnlngTable* t, QSet* S) {
    S->ncols = t->col_count;
    for (int c = 0; c < t->col_count; c++) snprintf(S->names[c], sizeof(S->names[0]), "%s.%s", t->name, t->columns[c].name);
}

/* does a column's check hold for this row? */
static bool q_check_holds(QRun* R, const EnlngTable* t, const char* text, EnlngVal* cells, char* err, size_t en) {
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, text);
    QP P = {L, NM_SOFT_LIT, false, false, false, false, 0};
    QExpr* e = qp_condition(&P, NM_SOFT_LIT, false);
    bool holds = true;
    if (!e || q_peek(L, 0)->kind != QT_END) {
        snprintf(err, en, "the check '%s' cannot be read: %s", text, L->err[0] ? L->err : "something is left over");
        holds = false;
    } else {
        QSet* S = qs_new();
        q_row_env_set(t, S);
        QEnv E = {S, cells, NULL, 0, false, 0, NULL, R};
        EnlngVal v = q_eval(&E, e);
        if (R->err[0]) { snprintf(err, en, "the check '%s' failed to run: %s", text, R->err); R->err[0] = '\0'; holds = false; }
        else holds = q_truth(&v);
        enlng_free_val(&v);
        q_set_free(S);
    }
    q_free_expr(e);
    q_lex_free(L);
    return holds;
}

/* While one insert statement runs, the rows of a table can be found by the value of some columns: the key,
 * a unique column, a column other rows refer to. Each index is made the first time it is needed (one pass over
 * the rows) and told about every row the statement adds or replaces. When the statement ends they are dropped,
 * so they never get out of step with the table. */
typedef struct {
    EnlngTable* t;
    int cols[4], n;
    QHash* H;
} QStmtIdx;

static struct {
    bool on;
    QStmtIdx idx[24];
    int n;
} q_sidx;

static void q_sidx_start(void) {
    q_sidx.on = true;
    q_sidx.n = 0;
}

static void q_sidx_end(void) {
    for (int i = 0; i < q_sidx.n; i++) qh_free(q_sidx.idx[i].H);
    q_sidx.n = 0;
    q_sidx.on = false;
}

/* the index of t on these columns, or NULL (not inside an insert, or it cannot be used) */
static QHash* q_sidx_get(EnlngTable* t, const int* cols, int n) {
    if (!q_sidx.on || n < 1 || n > 4) return NULL;
    for (int i = 0; i < q_sidx.n; i++) {
        QStmtIdx* x = &q_sidx.idx[i];
        if (x->t == t && x->n == n && memcmp(x->cols, cols, (size_t)n * sizeof(int)) == 0) return x->H->usable ? x->H : NULL;
    }
    if (q_sidx.n >= (int)(sizeof(q_sidx.idx) / sizeof(q_sidx.idx[0]))) return NULL;
    QStmtIdx* x = &q_sidx.idx[q_sidx.n++];
    x->t = t;
    x->n = n;
    memcpy(x->cols, cols, (size_t)n * sizeof(int));
    x->H = qh_new(t->row_count + 16);
    for (size_t r = 0; r < t->row_count; r++) {
        bool any_null = false;
        for (int k = 0; k < n; k++) any_null = any_null || cols[k] >= (*enlngdb_row(t, r)).cell_count || (*enlngdb_row(t, r)).cells[cols[k]].type == ENLNG_VAL_NULL;
        if (any_null) continue;
        uint64_t h;
        if (q_vals_hash((*enlngdb_row(t, r)).cells, cols, n, &h)) qh_add(x->H, (int64_t)r, h);
        else { x->H->usable = false; break; }
    }
    return x->H->usable ? x->H : NULL;
}

/* row r of t was added or changed: every index of t learns its values */
static void q_sidx_note(EnlngTable* t, size_t r) {
    if (!q_sidx.on) return;
    for (int i = 0; i < q_sidx.n; i++) {
        QStmtIdx* x = &q_sidx.idx[i];
        if (x->t != t || !x->H->usable) continue;
        bool any_null = false;
        for (int k = 0; k < x->n; k++) any_null = any_null || x->cols[k] >= (*enlngdb_row(t, r)).cell_count || (*enlngdb_row(t, r)).cells[x->cols[k]].type == ENLNG_VAL_NULL;
        if (any_null) continue;
        uint64_t h;
        if (q_vals_hash((*enlngdb_row(t, r)).cells, x->cols, x->n, &h)) qh_add(x->H, (int64_t)r, h);
        else x->H->usable = false;
    }
}

/* the first row (lowest number) of t, other than skip, with the same values in cols as cells; -1 if none,
   -2 if there is no index to ask (then the caller looks at every row) */
static long q_sidx_find(EnlngTable* t, const int* cols, int n, const EnlngVal* cells, long skip) {
    QHash* H = q_sidx_get(t, cols, n);
    if (!H && n == 1 && cells[cols[0]].type != ENLNG_VAL_NULL) {
        /* no index for this statement: the lasting one for one column, if the table is big enough to have one */
        size_t nc = 0;
        size_t* cand = q_idx_lookup(t, cols[0], &cells[cols[0]], &nc);
        if (cand) {
            long best = -1;
            for (size_t i = 0; i < nc && best < 0; i++) {
                size_t r = cand[i];
                if ((long)r == skip) continue;
                const EnlngVal* v = (size_t)cols[0] < (*enlngdb_row(t, r)).cell_count ? &(*enlngdb_row(t, r)).cells[cols[0]] : NULL;
                if (v && v->type != ENLNG_VAL_NULL && enlng_compare_vals(v, &cells[cols[0]]) == 0) best = (long)r;
            }
            free(cand);
            return best;
        }
    }
    if (!H) return -2;
    uint64_t h;
    if (!q_vals_hash(cells, cols, n, &h)) return -2;
    long best = -1;
    for (int64_t e = qh_first(H, h); e >= 0; e = qh_next(H, e, h)) {
        long r = (long)H->item[e];
        if (r == skip || (best >= 0 && r >= best) || (size_t)r >= t->row_count) continue;
        bool same = true;
        for (int k = 0; k < n && same; k++) {
            const EnlngVal* v = cols[k] < (*enlngdb_row(t, r)).cell_count ? &(*enlngdb_row(t, r)).cells[cols[k]] : NULL;
            same = v && v->type != ENLNG_VAL_NULL && enlng_compare_vals(v, &cells[cols[k]]) == 0;
        }
        if (same) best = r;
    }
    return best;
}

static bool q_parent_has(EnlngDatabase* db, const EnlngColumn* col, const EnlngVal* v) {
    EnlngTable* p = enlngdb_get_table(db, col->ref_table);
    if (!p) return false;
    int pc = q_col_index(p, col->ref_col);
    if (pc < 0) return false;
    if (q_sidx.on && p->col_count > pc) {
        EnlngVal probe[ENLNGDB_MAX_COLS];
        probe[pc] = *v;
        long r = q_sidx_find(p, &pc, 1, probe, -1);
        if (r != -2) return r >= 0;
    }
    for (size_t r = 0; r < p->row_count; r++) {
        if (pc < (*enlngdb_row(p, r)).cell_count && enlng_compare_vals(&(*enlngdb_row(p, r)).cells[pc], v) == 0 && (*enlngdb_row(p, r)).cells[pc].type != ENLNG_VAL_NULL) return true;
    }
    return false;
}

/* what every row of the table must meet: not null, unique, key, check, references. skip is the row being replaced. */
/* an update that changes only some columns: bit c is set for each changed column (0 = every column counts).
   A column that kept its value cannot start to clash with another row or lose its parent. */
static unsigned long long q_changed_mask = 0;
/* the bit of a column in a mask of changed columns: columns 63 and later share the last bit */
#define Q_BIT(c) ((c) < 63 ? 1ULL << (c) : 1ULL << 63)
#define Q_HAS(m, c) (((m) & Q_BIT(c)) != 0)
#define Q_KEPT(c) (q_changed_mask && !Q_HAS(q_changed_mask, (c)))

static bool q_check_row(QRun* R, EnlngTable* t, EnlngVal* cells, int skip, char* err, size_t en) {
    for (int c = 0; c < t->col_count; c++) {
        const EnlngColumn* col = &t->columns[c];
        if (cells[c].type == ENLNG_VAL_NULL) {
            if (col->not_null) { snprintf(err, en, "column '%s' cannot be empty (it is marked not null)", col->name); return false; }
            if (col->is_primary_key) { snprintf(err, en, "column '%s' is the primary key of '%s', so it cannot be empty", col->name, t->name); return false; }
            continue;
        }
        bool single_unique = col->is_unique && !Q_KEPT(c);
        for (int i = 0; i < t->index_count && !Q_KEPT(c); i++) {
            if (t->indexes[i].is_unique && t->indexes[i].col_count == 1 && str_ci_cmp(t->indexes[i].cols[0], col->name) == 0) single_unique = true;
        }
        long seen = single_unique ? q_sidx_find(t, &c, 1, cells, skip) : -1;
        if (seen >= 0) {
            char shown[200];
            q_quote_val(&cells[c], shown, sizeof(shown));
            snprintf(err, en, "%s is already in column '%s' of '%s', and that column must be different in every row", shown, col->name, t->name);
            return false;
        }
        if (single_unique && seen == -2) {
            for (size_t r = 0; r < t->row_count; r++) {
                if ((int)r == skip || c >= (*enlngdb_row(t, r)).cell_count) continue;
                if ((*enlngdb_row(t, r)).cells[c].type != ENLNG_VAL_NULL && enlng_compare_vals(&(*enlngdb_row(t, r)).cells[c], &cells[c]) == 0) {
                    char shown[200];
                    q_quote_val(&cells[c], shown, sizeof(shown));
                    snprintf(err, en, "%s is already in column '%s' of '%s', and that column must be different in every row", shown, col->name, t->name);
                    return false;
                }
            }
        }
        if (col->check_text[0] && !q_check_holds(R, t, col->check_text, cells, err, en)) {
            if (!err[0] || strstr(err, "cannot be read") == NULL) snprintf(err, en, "column '%s' does not allow this value: the check '%s' is not met", col->name, col->check_text);
            return false;
        }
        if (col->ref_table[0] && !Q_KEPT(c) && !q_parent_has(R->db, col, &cells[c])) {
            char shown[200];
            q_quote_val(&cells[c], shown, sizeof(shown));
            snprintf(err, en, "%s is not in %s.%s, which column '%s' refers to", shown, col->ref_table, col->ref_col, col->name);
            return false;
        }
    }
    /* a key of several columns, and unique indexes of several columns */
    int keys[4];
    int nk = q_key_cols(t, keys);
    struct { int cols[4]; int n; const char* what; } groups[ENLNGDB_MAX_INDEXES + 1];
    int ng = 0;
    if (nk > 1) { memcpy(groups[ng].cols, keys, sizeof(keys)); groups[ng].n = nk; groups[ng].what = "key"; ng++; }
    for (int i = 0; i < t->index_count; i++) {
        if (!t->indexes[i].is_unique || t->indexes[i].col_count < 2) continue;
        groups[ng].n = 0;
        for (int k = 0; k < t->indexes[i].col_count; k++) groups[ng].cols[groups[ng].n++] = q_col_index(t, t->indexes[i].cols[k]);
        groups[ng].what = "unique index";
        ng++;
    }
    for (int g = 0; g < ng; g++) {
        bool any_null = false, any_changed = false;
        for (int k = 0; k < groups[g].n; k++) {
            any_null = any_null || cells[groups[g].cols[k]].type == ENLNG_VAL_NULL;
            any_changed = any_changed || !Q_KEPT(groups[g].cols[k]);
        }
        if (any_null || !any_changed) continue;
        long seen = q_sidx_find(t, groups[g].cols, groups[g].n, cells, skip);
        if (seen >= 0) {
            snprintf(err, en, "a row with the same values in the %s columns already exists in '%s'", groups[g].what, t->name);
            return false;
        }
        for (size_t r = 0; seen == -2 && r < t->row_count; r++) {
            if ((int)r == skip) continue;
            bool same = true;
            for (int k = 0; k < groups[g].n && same; k++) {
                int c = groups[g].cols[k];
                same = c < (*enlngdb_row(t, r)).cell_count && enlng_compare_vals(&(*enlngdb_row(t, r)).cells[c], &cells[c]) == 0;
            }
            if (same) {
                snprintf(err, en, "a row with the same values in the %s columns already exists in '%s'", groups[g].what, t->name);
                return false;
            }
        }
    }
    /* a single-column key: the same value twice */
    long key_seen = nk == 1 && !Q_KEPT(keys[0]) && cells[keys[0]].type != ENLNG_VAL_NULL ? q_sidx_find(t, keys, 1, cells, skip) : -1;
    if (key_seen >= 0) {
        char shown[200];
        q_quote_val(&cells[keys[0]], shown, sizeof(shown));
        snprintf(err, en, "%s is already the %s of another row of '%s'", shown, t->columns[keys[0]].name, t->name);
        return false;
    }
    if (nk == 1 && !Q_KEPT(keys[0]) && cells[keys[0]].type != ENLNG_VAL_NULL && key_seen == -2) {
        for (size_t r = 0; r < t->row_count; r++) {
            if ((int)r == skip || keys[0] >= (*enlngdb_row(t, r)).cell_count) continue;
            if (enlng_compare_vals(&(*enlngdb_row(t, r)).cells[keys[0]], &cells[keys[0]]) == 0 && (*enlngdb_row(t, r)).cells[keys[0]].type != ENLNG_VAL_NULL) {
                char shown[200];
                q_quote_val(&cells[keys[0]], shown, sizeof(shown));
                snprintf(err, en, "%s is already the %s of another row of '%s'", shown, t->columns[keys[0]].name, t->name);
                return false;
            }
        }
    }
    return true;
}

/* ---- undo: what one statement changed, so that 'undo' (or an import that fails) can take it back ----
   Each record puts a table back the way it was just before one change. Taken back from the last record to the
   first, they give the database as it was before the statement. A record keeps only what changed: an update
   keeps the old cells of the rows it changed, a delete keeps the rows it took away (they are moved, not copied),
   rows added at the end need only their number. A change of a table's columns keeps a copy of that table. So
   'undo' works for a database of any size, and costs about as much as the change itself. */
typedef enum { QJ_ROWS = 1, QJ_CELL, QJ_REMOVE, QJ_APPEND, QJ_TABLE, QJ_META, QJ_HEADS, QJ_DROP, QJ_CREATE } QJKind;

typedef struct {
    QJKind kind;
    int ti;                     /* the place of the table in the database (QJ_HEADS: the table that was renamed, or -1) */
    size_t n;                   /* QJ_ROWS / QJ_REMOVE: how many rows; QJ_APPEND: how many rows there were before */
    size_t* at;                 /* QJ_ROWS: the places of the rows; QJ_REMOVE: the places they had, ascending */
    EnlngRow* rows;             /* QJ_ROWS: the old rows; QJ_REMOVE: the rows taken away */
    size_t nbefore;             /* QJ_REMOVE: the rows of the table before the delete */
    size_t r;                   /* QJ_CELL: the row and column of the cell, and its old value */
    int c;
    EnlngVal old;
    EnlngTable* tab;            /* QJ_TABLE / QJ_DROP: the table with its rows; QJ_META: without rows; QJ_HEADS: all tables, without rows */
    int ntab;
    EnlngTrigger* trig;         /* QJ_DROP: the triggers that went with the table */
    int ntrig;
    unsigned long long mask;    /* QJ_ROWS / QJ_CELL: the columns whose values changed */
} QJRec;

typedef struct {
    EnlngDatabase* db;
    QJRec* rec;
    size_t n, cap;
    bool broken;                /* something changed that these records cannot take back */
    unsigned char flag[ENLNGDB_MAX_TABLES];   /* per table: 1 rows added at the end are covered, 2 its columns are kept, 4 all of it is kept */
    int session;                /* the client of the server that made the change (0: not a server) */
    bool no_keep;               /* the statement changed rows without records (a rollback): lookup indexes are made again */
} QJournal;

static QJournal* q_jr = NULL;   /* the records of the statement that is running, when they are kept */
static int q_depth = 0;         /* statements inside statements (triggers, procedures, preview) */

static void q_row_free(EnlngRow* row) {
    if (row->cell_count < 0) { row->cells = NULL; row->cell_count = 0; return; }   /* not read from its file: owns nothing */
    for (int c = 0; c < row->cell_count; c++) enlng_free_val(&row->cells[c]);
    free(row->cells);
    row->cells = NULL;
    row->cell_count = 0;
}

static EnlngRow q_row_dup(const EnlngRow* src) {
    if (src->cell_count < 0) return *src;      /* not read from its file: its place is copied */
    EnlngRow d;
    d.cell_count = src->cell_count;
    d.origin = src->origin;
    d.cells = (EnlngVal*)malloc((size_t)(src->cell_count ? src->cell_count : 1) * sizeof(EnlngVal));
    if (!d.cells) { d.cell_count = 0; return d; }
    for (int c = 0; c < src->cell_count; c++) d.cells[c] = enlng_copy_val(&src->cells[c]);
    return d;
}

/* a copy of a table: its name, columns and indexes, and its rows when with_rows */
static EnlngTable* q_table_dup(const EnlngTable* t, bool with_rows) {
    EnlngTable* c = (EnlngTable*)malloc(sizeof(EnlngTable));
    if (!c) return NULL;
    memcpy(c, t, sizeof(EnlngTable));
    c->rowv = NULL;
    c->row_count = 0;
    c->row_capacity = 0;
    if (with_rows && t->row_count) {
        c->rowv = (EnlngRow*)malloc(t->row_count * sizeof(EnlngRow));
        if (!c->rowv) { free(c); return NULL; }
        for (size_t r = 0; r < t->row_count; r++) c->rowv[r] = q_row_dup(enlngdb_row(t, r));
        c->row_count = c->row_capacity = t->row_count;
    }
    return c;
}

static void q_table_free(EnlngTable* t) {
    if (!t) return;
    for (size_t r = 0; r < t->row_count; r++) q_row_free(&t->rowv[r]);
    free(t->rowv);
    free(t);
}

static void q_jr_rec_free(QJRec* x) {
    switch (x->kind) {
    case QJ_ROWS:
    case QJ_REMOVE:
        for (size_t i = 0; x->rows && i < x->n; i++) q_row_free(&x->rows[i]);
        free(x->rows);
        free(x->at);
        break;
    case QJ_CELL:
        enlng_free_val(&x->old);
        break;
    case QJ_TABLE:
    case QJ_META:
    case QJ_DROP:
        q_table_free(x->tab);
        for (int i = 0; i < x->ntrig; i++) { free(x->trig[i].when); free(x->trig[i].body); }
        free(x->trig);
        break;
    case QJ_HEADS:
        free(x->tab);               /* the copies have no rows */
        break;
    default:
        break;
    }
    memset(x, 0, sizeof(*x));
}

static void q_jr_free(void* p) {
    QJournal* j = (QJournal*)p;
    if (!j) return;
    for (size_t i = 0; i < j->n; i++) q_jr_rec_free(&j->rec[i]);
    free(j->rec);
    free(j);
}

/* the place of t in the database whose changes are kept; -1 when they are not kept or t is not one of its tables */
static int q_jr_place(const EnlngTable* t) {
    if (!q_jr || q_jr->broken || !t) return -1;
    const EnlngDatabase* db = q_jr->db;
    if (t < db->tables || t >= db->tables + db->table_count) return -1;
    return (int)(t - db->tables);
}

static QJRec* q_jr_push(QJKind kind, int ti) {
    if (q_jr->n >= q_jr->cap) {
        size_t cap = q_jr->cap ? q_jr->cap * 2 : 16;
        QJRec* grown = (QJRec*)realloc(q_jr->rec, cap * sizeof(QJRec));
        if (!grown) { q_jr->broken = true; return NULL; }
        q_jr->rec = grown;
        q_jr->cap = cap;
    }
    QJRec* x = &q_jr->rec[q_jr->n++];
    memset(x, 0, sizeof(*x));
    x->kind = kind;
    x->ti = ti;
    return x;
}

/* the old rows of an update (rows[i] was at place at[i]): true when they are taken over, else the caller frees them */
static bool q_jr_rows(const EnlngTable* t, const size_t* at, EnlngRow* rows, size_t n) {
    int ti = q_jr_place(t);
    if (ti < 0 || n == 0 || (q_jr->flag[ti] & 4)) return false;
    size_t* places = (size_t*)malloc(n * sizeof(size_t));
    if (!places) { q_jr->broken = true; return false; }
    QJRec* x = q_jr_push(QJ_ROWS, ti);
    if (!x) { free(places); return false; }
    memcpy(places, at, n * sizeof(size_t));
    x->at = places;
    x->rows = rows;
    x->n = n;
    /* the columns that changed: the indexes of the others stay good */
    for (size_t i = 0; i < n; i++) {
        const EnlngRow* now = &(*enlngdb_row(t, at[i]));
        for (int c = 0; c < t->col_count && c < 64; c++) {
            EnlngVal nv = enlng_null();
            const EnlngVal* a = c < rows[i].cell_count ? &rows[i].cells[c] : &nv;
            const EnlngVal* b = c < now->cell_count ? &now->cells[c] : &nv;
            if (a->type != b->type || enlng_compare_vals(a, b) != 0) x->mask |= Q_BIT(c);
        }
    }
    return true;
}

/* one cell is about to change */
static void q_jr_cell(const EnlngTable* t, size_t r, int c, const EnlngVal* old) {
    int ti = q_jr_place(t);
    if (ti < 0 || (q_jr->flag[ti] & 4)) return;
    QJRec* x = q_jr_push(QJ_CELL, ti);
    if (!x) return;
    x->r = r;
    x->c = c;
    x->old = enlng_copy_val(old);
    x->mask = c >= 0 ? Q_BIT(c) : ~0ULL;
}

/* rows a delete took away (at[], ascending, were their places among nbefore rows): true when taken over */
static bool q_jr_remove(const EnlngTable* t, size_t nbefore, size_t* at, EnlngRow* rows, size_t n) {
    int ti = q_jr_place(t);
    if (ti < 0 || n == 0 || (q_jr->flag[ti] & 4)) return false;
    QJRec* x = q_jr_push(QJ_REMOVE, ti);
    if (!x) return false;
    x->nbefore = nbefore;
    x->at = at;
    x->rows = rows;
    x->n = n;
    return true;
}

/* the name, columns, indexes and automatic numbers of t (not its rows), once per statement */
static void q_jr_meta(const EnlngTable* t) {
    int ti = q_jr_place(t);
    if (ti < 0 || (q_jr->flag[ti] & 6)) return;
    EnlngTable* c = q_table_dup(t, false);
    if (!c) { q_jr->broken = true; return; }
    QJRec* x = q_jr_push(QJ_META, ti);
    if (!x) { free(c); return; }
    x->tab = c;
    q_jr->flag[ti] |= 2;
}

/* all of t, rows included: before a change of its columns */
static void q_jr_whole(const EnlngTable* t) {
    int ti = q_jr_place(t);
    if (ti < 0 || (q_jr->flag[ti] & 4)) return;
    EnlngTable* c = q_table_dup(t, true);
    if (!c) { q_jr->broken = true; return; }
    QJRec* x = q_jr_push(QJ_TABLE, ti);
    if (!x) { q_table_free(c); return; }
    x->tab = c;
    q_jr->flag[ti] |= 6;
}

/* the names and columns of every table (renaming a table or a column changes the tables that refer to it) */
static void q_jr_heads(int renamed) {
    if (!q_jr || q_jr->broken) return;
    const EnlngDatabase* db = q_jr->db;
    EnlngTable* h = (EnlngTable*)malloc(sizeof(EnlngTable) * (size_t)(db->table_count ? db->table_count : 1));
    if (!h) { q_jr->broken = true; return; }
    for (int i = 0; i < db->table_count; i++) {
        memcpy(&h[i], &db->tables[i], sizeof(EnlngTable));
        h[i].rowv = NULL;
        h[i].row_count = h[i].row_capacity = 0;
    }
    QJRec* x = q_jr_push(QJ_HEADS, renamed);
    if (!x) { free(h); return; }
    x->tab = h;
    x->ntab = db->table_count;
}

/* the rows of t are taken for record x (t is left with none) */
static void q_jr_take_rows(EnlngTable* t, EnlngTable* into) {
    into->rowv = t->rowv;
    into->row_count = t->row_count;
    into->row_capacity = t->row_capacity;
    t->rowv = NULL;
    t->row_count = 0;
    t->row_capacity = 0;
}

/* the engine says a table is about to change */
static void q_jr_hook(EnlngTable* t, int what) {
    if (!q_jr || q_jr->broken) return;
    if (what == ENLNGDB_CH_RESET) {
        if (t == q_jr->db->tables) q_jr->broken = true;
        return;
    }
    int ti = q_jr_place(t);
    if (ti < 0) return;
    switch (what) {
    case ENLNGDB_CH_APPEND:
        if (!(q_jr->flag[ti] & 5)) {
            QJRec* x = q_jr_push(QJ_APPEND, ti);
            if (x) { x->n = t->row_count; q_jr->flag[ti] |= 1; }
        }
        break;
    case ENLNGDB_CH_FREE_ROWS:
        if (!(q_jr->flag[ti] & 4)) {
            /* the rows are taken, not copied: the table is left empty, as it was about to be */
            EnlngTable* c = q_table_dup(t, false);
            if (!c) { q_jr->broken = true; break; }
            QJRec* x = q_jr_push(QJ_TABLE, ti);
            if (!x) { free(c); break; }
            q_jr_take_rows(t, c);
            x->tab = c;
            q_jr->flag[ti] |= 6;
        }
        break;
    case ENLNGDB_CH_WHOLE:
        q_jr_whole(t);
        break;
    case ENLNGDB_CH_META:
        q_jr_meta(t);
        break;
    case ENLNGDB_CH_RENAME:
        q_jr_heads(ti);
        break;
    case ENLNGDB_CH_DROP: {
        EnlngTable* c = q_table_dup(t, false);
        if (!c) { q_jr->broken = true; break; }
        QJRec* x = q_jr_push(QJ_DROP, ti);
        if (!x) { free(c); break; }
        q_jr_take_rows(t, c);
        x->tab = c;
        /* the triggers of the table go with it, and come back with it */
        EnlngDatabase* db = q_jr->db;
        int k = 0;
        for (int i = 0; i < db->trigger_count; i++) if (strcmp(db->triggers[i].table, t->name) == 0) k++;
        if (k) x->trig = (EnlngTrigger*)calloc((size_t)k, sizeof(EnlngTrigger));
        for (int i = 0; x->trig && i < db->trigger_count; i++) {
            if (strcmp(db->triggers[i].table, t->name) != 0) continue;
            EnlngTrigger* d = &x->trig[x->ntrig++];
            *d = db->triggers[i];
            d->when = db->triggers[i].when ? strdup(db->triggers[i].when) : NULL;
            d->body = db->triggers[i].body ? strdup(db->triggers[i].body) : NULL;
        }
        memset(q_jr->flag, 0, sizeof(q_jr->flag));     /* the tables after it move up one place */
        break;
    }
    case ENLNGDB_CH_CREATED:
        q_jr_push(QJ_CREATE, ti);
        break;
    default:
        break;
    }
}

static char* q_dup_or_null(const char* s) { return s ? strdup(s) : NULL; }

/* puts back what record x changed in D. With consume the record's rows are moved back (it is used up), else copied.
   real: D is the open database (its triggers follow), not a copy. False when the record does not fit D. */
static bool q_jr_back(EnlngDatabase* D, QJRec* x, bool consume, bool real) {
    if (x->kind != QJ_HEADS && (x->ti < 0 || x->ti > D->table_count)) return false;
    EnlngTable* t = x->kind != QJ_HEADS && x->ti < D->table_count ? &D->tables[x->ti] : NULL;
    switch (x->kind) {
    case QJ_ROWS:
        if (!t) return false;
        for (size_t i = x->n; i-- > 0;) {
            if (x->at[i] >= t->row_count) return false;
            EnlngRow* row = &t->rowv[x->at[i]];
            q_row_free(row);
            if (consume) { *row = x->rows[i]; memset(&x->rows[i], 0, sizeof(EnlngRow)); }
            else *row = q_row_dup(&x->rows[i]);
        }
        return true;
    case QJ_CELL: {
        if (!t || x->r >= t->row_count) return false;
        EnlngRow* row = &(*enlngdb_row(t, x->r));
        if (x->c >= row->cell_count) return false;
        enlng_free_val(&row->cells[x->c]);
        if (consume) { row->cells[x->c] = x->old; x->old = enlng_null(); }
        else row->cells[x->c] = enlng_copy_val(&x->old);
        return true;
    }
    case QJ_REMOVE: {
        if (!t || t->row_count + x->n != x->nbefore) return false;
        EnlngRow* rows = (EnlngRow*)malloc((x->nbefore ? x->nbefore : 1) * sizeof(EnlngRow));
        if (!rows) return false;
        size_t k = 0, from = 0;
        for (size_t r = 0; r < x->nbefore; r++) {
            if (k < x->n && x->at[k] == r) {
                if (consume) { rows[r] = x->rows[k]; memset(&x->rows[k], 0, sizeof(EnlngRow)); }
                else rows[r] = q_row_dup(&x->rows[k]);
                k++;
            } else {
                rows[r] = t->rowv[from++];      /* as it is, read or not */
            }
        }
        free(t->rowv);
        t->rowv = rows;
        t->row_count = t->row_capacity = x->nbefore;
        return true;
    }
    case QJ_APPEND:
        if (!t || t->row_count < x->n) return false;
        for (size_t r = x->n; r < t->row_count; r++) q_row_free(&t->rowv[r]);
        t->row_count = x->n;
        return true;
    case QJ_TABLE: {
        if (!t) return false;
        EnlngTable* src = x->tab;
        EnlngTable* c = consume ? NULL : q_table_dup(src, true);
        if (!consume && !c) return false;
        for (size_t r = 0; r < t->row_count; r++) q_row_free(&t->rowv[r]);
        free(t->rowv);
        if (consume) {
            memcpy(t, src, sizeof(EnlngTable));
            src->rowv = NULL;
            src->row_count = src->row_capacity = 0;
        } else {
            memcpy(t, c, sizeof(EnlngTable));
            free(c);
        }
        return true;
    }
    case QJ_META: {
        if (!t) return false;
        EnlngRow* rows = t->rowv;
        size_t rc = t->row_count, cap = t->row_capacity;
        memcpy(t, x->tab, sizeof(EnlngTable));
        t->rowv = rows;
        t->row_count = rc;
        t->row_capacity = cap;
        return true;
    }
    case QJ_HEADS: {
        if (x->ntab != D->table_count) return false;
        char now[ENLNGDB_MAX_NAME] = "";
        if (x->ti >= 0 && x->ti < D->table_count) snprintf(now, sizeof(now), "%s", D->tables[x->ti].name);
        for (int i = 0; i < x->ntab; i++) {
            EnlngTable* d = &D->tables[i];
            EnlngRow* rows = d->rowv;
            size_t rc = d->row_count, cap = d->row_capacity;
            memcpy(d, &x->tab[i], sizeof(EnlngTable));
            d->rowv = rows;
            d->row_count = rc;
            d->row_capacity = cap;
        }
        if (real && now[0] && strcmp(now, D->tables[x->ti].name) != 0) enlngdb_rename_triggers_of(D, now, D->tables[x->ti].name);
        return true;
    }
    case QJ_DROP: {
        if (!enlngdb_tables_room(D, D->table_count + 1)) return false;
        EnlngTable* c = consume ? NULL : q_table_dup(x->tab, true);
        if (!consume && !c) return false;
        for (int j = D->table_count; j > x->ti; j--) D->tables[j] = D->tables[j - 1];
        if (consume) {
            memcpy(&D->tables[x->ti], x->tab, sizeof(EnlngTable));
            x->tab->rowv = NULL;
            x->tab->row_count = x->tab->row_capacity = 0;
        } else {
            memcpy(&D->tables[x->ti], c, sizeof(EnlngTable));
            free(c);
        }
        D->table_count++;
        if (real && x->ntrig) {
            EnlngTrigger* grown = (EnlngTrigger*)realloc(D->triggers, (size_t)(D->trigger_count + x->ntrig) * sizeof(EnlngTrigger));
            if (grown) {
                D->triggers = grown;
                for (int i = 0; i < x->ntrig; i++) {
                    EnlngTrigger* d = &D->triggers[D->trigger_count++];
                    *d = x->trig[i];
                    if (consume) { x->trig[i].when = NULL; x->trig[i].body = NULL; }
                    else { d->when = q_dup_or_null(x->trig[i].when); d->body = q_dup_or_null(x->trig[i].body); }
                }
            }
        }
        return true;
    }
    case QJ_CREATE: {
        if (x->ti != D->table_count - 1) return false;
        EnlngTable* c = &D->tables[x->ti];
        for (size_t r = 0; r < c->row_count; r++) q_row_free(&c->rowv[r]);
        free(c->rowv);
        memset(c, 0, sizeof(EnlngTable));
        D->table_count--;
        return true;
    }
    }
    return false;
}

/* takes back the records of j from the last one down to number mark; false when one did not fit */
static bool q_jr_unwind(QJournal* j, EnlngDatabase* D, size_t mark, bool consume, bool real) {
    bool fit = true;
    for (size_t i = j->n; i-- > mark;) {
        if (fit && !q_jr_back(D, &j->rec[i], consume, real)) fit = false;
        if (consume) q_jr_rec_free(&j->rec[i]);
    }
    if (consume) {
        j->n = mark;
        memset(j->flag, 0, sizeof(j->flag));
    }
    enlngdb_mutations++;            /* lookup indexes made before are out of date */
    return fit;
}

/* two lists of tables hold the same names, columns and values (for the self-check of undo) */
static bool q_tables_same(const EnlngTable* a, int na, const EnlngTable* b, int nb, char* why, size_t wn) {
    if (na != nb) { snprintf(why, wn, "%d tables, not %d", na, nb); return false; }
    for (int i = 0; i < na; i++) {
        const EnlngTable* x = &a[i];
        const EnlngTable* y = &b[i];
        if (strcmp(x->name, y->name) != 0 || x->col_count != y->col_count || x->row_count != y->row_count || x->index_count != y->index_count ||
            strcmp(x->view_sql, y->view_sql) != 0 || x->is_temp != y->is_temp) {
            snprintf(why, wn, "table %d: %s/%s rows %lu/%lu columns %d/%d", i, x->name, y->name, (unsigned long)x->row_count, (unsigned long)y->row_count, x->col_count, y->col_count);
            return false;
        }
        for (int c = 0; c < x->col_count; c++) {
            const EnlngColumn* p = &x->columns[c];
            const EnlngColumn* q = &y->columns[c];
            if (strcmp(p->name, q->name) != 0 || p->kind != q->kind || p->is_primary_key != q->is_primary_key || p->is_unique != q->is_unique ||
                p->not_null != q->not_null || p->is_auto != q->is_auto || strcmp(p->default_text, q->default_text) != 0 ||
                strcmp(p->check_text, q->check_text) != 0 || strcmp(p->ref_table, q->ref_table) != 0 || strcmp(p->ref_col, q->ref_col) != 0 ||
                p->on_update != q->on_update || p->on_delete != q->on_delete || x->auto_next[c] != y->auto_next[c]) {
                snprintf(why, wn, "table %s: column %d", x->name, c);
                return false;
            }
        }
        for (int k = 0; k < x->index_count; k++) {
            if (strcmp(x->indexes[k].name, y->indexes[k].name) != 0) { snprintf(why, wn, "table %s: index %d", x->name, k); return false; }
        }
        for (size_t r = 0; r < x->row_count; r++) {
            for (int c = 0; c < x->col_count; c++) {
                EnlngVal nv = enlng_null();
                const EnlngVal* u = c < (*enlngdb_row(x, r)).cell_count ? &(*enlngdb_row(x, r)).cells[c] : &nv;
                const EnlngVal* v = c < (*enlngdb_row(y, r)).cell_count ? &(*enlngdb_row(y, r)).cells[c] : &nv;
                if (u->type != v->type || enlng_compare_vals(u, v) != 0) {
                    snprintf(why, wn, "table %s: row %lu column %d", x->name, (unsigned long)r, c);
                    return false;
                }
            }
        }
    }
    return true;
}

/* ---- A transaction: the records of every statement in it, kept together ----
 * 'begin' copies nothing. Each statement inside it hands its records to the transaction; 'rollback' takes them all
 * back, 'rollback to' takes back those after the savepoint, 'commit' forgets them. So a transaction costs what its
 * changes cost, also on a big database. */
typedef struct {
    QJournal* jr;
    size_t marks[16];           /* the number of records when each savepoint was made */
    int nmarks;
    size_t stmt_mark;           /* where the records of the last statement start */
    bool stmt_undoable;         /* the last statement can be taken back with 'undo' */
    int session;
} QTxn;

static void qt_free(void* p) {
    QTxn* t = (QTxn*)p;
    if (!t) return;
    q_jr_free(t->jr);
    free(t);
}

static void qt_end(EnlngDatabase* db) {
    qt_free(db->txn_journal);
    db->txn_journal = NULL;
    if (db->txn) { enlngdb_free(db->txn); db->txn = NULL; }
    db->nsaves = 0;
}

static bool qt_begin(EnlngDatabase* db) {
    QTxn* t = (QTxn*)calloc(1, sizeof(QTxn));
    QJournal* j = (QJournal*)calloc(1, sizeof(QJournal));
    EnlngDatabase* marker = (EnlngDatabase*)calloc(1, sizeof(EnlngDatabase));   /* db->txn says a transaction is open */
    if (!t || !j || !marker) { free(t); free(j); free(marker); return false; }
    j->db = db;
    t->jr = j;
    db->txn_journal = t;
    db->txn = marker;
    db->nsaves = 0;
    return true;
}

static bool qt_commit(EnlngDatabase* db) {
    qt_end(db);
    return true;
}

/* the records after mark are taken back; false if they did not fit (they always should) */
static bool qt_back_to(EnlngDatabase* db, size_t mark) {
    QTxn* t = (QTxn*)db->txn_journal;
    if (q_jr) q_jr->no_keep = true;
    if (t->jr->broken) return false;
    bool fit = q_jr_unwind(t->jr, db, mark, true, true);
    t->stmt_undoable = false;
    return fit;
}

static bool qt_rollback(EnlngDatabase* db) {
    QTxn* t = (QTxn*)db->txn_journal;
    bool fit = t && qt_back_to(db, 0);
    qt_end(db);
    return fit;
}

static bool qt_savepoint(EnlngDatabase* db, const char* name) {
    QTxn* t = (QTxn*)db->txn_journal;
    if (!t || t->nmarks >= 16) return false;
    t->marks[t->nmarks] = t->jr->n;
    snprintf(db->save_names[t->nmarks], sizeof(db->save_names[0]), "%s", name);
    t->nmarks++;
    db->nsaves = t->nmarks;
    t->stmt_undoable = false;
    return true;
}

static int qt_find(EnlngDatabase* db, const char* name) {
    QTxn* t = (QTxn*)db->txn_journal;
    for (int i = t->nmarks - 1; i >= 0; i--) if (strcmp(db->save_names[i], name) == 0) return i;
    return -1;
}

static bool qt_rollback_to(EnlngDatabase* db, const char* name) {
    QTxn* t = (QTxn*)db->txn_journal;
    int i = t ? qt_find(db, name) : -1;
    if (i < 0) return false;
    bool fit = qt_back_to(db, t->marks[i]);
    t->nmarks = i + 1;                              /* the savepoint stays */
    db->nsaves = t->nmarks;
    return fit;
}

static bool qt_release(EnlngDatabase* db, const char* name) {
    QTxn* t = (QTxn*)db->txn_journal;
    int i = t ? qt_find(db, name) : -1;
    if (i < 0) return false;
    t->nmarks = i;
    db->nsaves = t->nmarks;
    return true;
}

static const EnlngTxnHooks q_txn_hooks = {qt_begin, qt_commit, qt_rollback, qt_savepoint, qt_rollback_to, qt_release, qt_free};

/* a statement inside a transaction hands its records over (they are moved, not copied) */
static void qt_take(EnlngDatabase* db, QJournal* jr, bool undoable) {
    QTxn* t = (QTxn*)db->txn_journal;
    if (!t || !jr) return;
    if (jr->broken) { t->jr->broken = true; t->stmt_undoable = false; return; }
    size_t need = t->jr->n + jr->n;
    if (need > t->jr->cap) {
        size_t cap = t->jr->cap ? t->jr->cap : 16;
        while (cap < need) cap *= 2;
        QJRec* grown = (QJRec*)realloc(t->jr->rec, cap * sizeof(QJRec));
        if (!grown) { t->jr->broken = true; return; }
        t->jr->rec = grown;
        t->jr->cap = cap;
    }
    t->stmt_mark = t->jr->n;
    if (jr->n) memcpy(t->jr->rec + t->jr->n, jr->rec, jr->n * sizeof(QJRec));
    t->jr->n = need;
    jr->n = 0;
    t->stmt_undoable = undoable;
    t->session = jr->session;
}

/* What the records of a statement say about each table, for the lookup indexes: a table without records did not
   change, a table whose records only changed cells keeps the indexes of the other columns, and rows taken away
   only move the others up. */
typedef struct {
    bool any;                               /* false: nothing can be kept (tables were made, dropped, or replaced) */
    unsigned long long mask[ENLNGDB_MAX_TABLES];
    unsigned char bad[ENLNGDB_MAX_TABLES];  /* rows added, all of the table replaced, or (undoing) rows put back */
    unsigned char touched[ENLNGDB_MAX_TABLES];
} QJClass;

static void q_jr_classify(const QJournal* j, bool undoing, QJClass* k) {
    memset(k, 0, sizeof(*k));
    if (!j || j->broken || j->no_keep) return;
    k->any = true;
    for (size_t i = 0; i < j->n; i++) {
        const QJRec* x = &j->rec[i];
        if (x->kind == QJ_DROP || x->kind == QJ_CREATE) { k->any = false; return; }
        if (x->ti < 0 || x->ti >= ENLNGDB_MAX_TABLES) continue;
        k->touched[x->ti] = 1;
        switch (x->kind) {
        case QJ_ROWS:
        case QJ_CELL: k->mask[x->ti] |= x->mask; break;
        case QJ_REMOVE: if (undoing) k->bad[x->ti] = 1; break;
        case QJ_APPEND:
        case QJ_TABLE: k->bad[x->ti] = 1; break;
        default: break;             /* names and columns: the rows stay where they are */
        }
    }
}

/* rows at[0..n) (ascending) of the table went away: the index learns the new places of the others, without hashing again */
static void q_idx_remap(QIdx* c, const size_t* at, size_t n) {
    QHash* H = c->H;
    size_t w = 0;
    for (size_t e = 0; e < H->n; e++) {
        size_t r = (size_t)H->item[e];
        size_t lo = 0, hi = n;
        while (lo < hi) { size_t m = lo + (hi - lo) / 2; if (at[m] < r) lo = m + 1; else hi = m; }
        if (lo < n && at[lo] == r) continue;
        H->item[w] = (int64_t)(r - lo);
        H->hv[w] = H->hv[e];
        w++;
    }
    H->n = w;
    qh_rehash(H, H->nb);
    size_t ws = 0;
    for (size_t i = 0; i < c->nspill; i++) {
        size_t r = c->spill[i];
        size_t lo = 0, hi = n;
        while (lo < hi) { size_t m = lo + (hi - lo) / 2; if (at[m] < r) lo = m + 1; else hi = m; }
        if (lo < n && at[lo] == r) continue;
        c->spill[ws++] = r - lo;
    }
    c->nspill = ws;
    c->rows -= n;
}

/* the indexes (and largest automatic numbers) that were good at valid_at and that the records leave good are
   made good now. j: the records, when going forward (rows taken away are followed); NULL when undoing. */
static void q_idx_keep_by(const QJClass* k, const QJournal* j, const EnlngDatabase* db, unsigned long long valid_at) {
    if (!k->any || !db) return;
    for (int i = 0; i < Q_IDX_KEEP; i++) {
        QIdx* c = &q_idx_cache[i];
        if (!c->H || c->mut != valid_at || c->col < 0 || c->col >= 64) continue;
        if (c->t < db->tables || c->t >= db->tables + db->table_count) continue;
        int ti = (int)(c->t - db->tables);
        if (k->bad[ti] || Q_HAS(k->mask[ti], c->col)) continue;
        bool good = true;
        for (size_t r = 0; j && good && r < j->n; r++) {
            const QJRec* x = &j->rec[r];
            if (x->kind != QJ_REMOVE || x->ti != ti) continue;
            if (c->rows != x->nbefore) good = false;
            else q_idx_remap(c, x->at, x->n);
        }
        if (good && c->rows == c->t->row_count) c->mut = enlngdb_mutations;
    }
    for (int i = 0; i < Q_RIDX_KEEP; i++) {
        QRIdx* c = &q_ridx_cache[i];
        if (!c->nv || c->mut != valid_at || c->col < 0 || c->col >= 64) continue;
        if (c->t < db->tables || c->t >= db->tables + db->table_count) continue;
        int ti = (int)(c->t - db->tables);
        if (k->bad[ti] || Q_HAS(k->mask[ti], c->col)) continue;
        bool good = true;
        for (size_t r = 0; j && good && r < j->n; r++) {
            const QJRec* x = &j->rec[r];
            if (x->kind != QJ_REMOVE || x->ti != ti) continue;
            if (c->rows != x->nbefore) good = false;
            else q_ridx_remap(c, x->at, x->n);
        }
        if (good && c->rows == c->t->row_count) c->mut = enlngdb_mutations;
    }
    for (int i = 0; i < Q_GIDX_KEEP; i++) {
        QGIdx* c = &q_gidx_cache[i];
        if (!c->H || c->mut != valid_at || c->col < 0 || c->col >= 64) continue;
        if (c->t < db->tables || c->t >= db->tables + db->table_count) continue;
        int ti = (int)(c->t - db->tables);
        if (k->bad[ti] || Q_HAS(k->mask[ti], c->col)) continue;
        bool good = true;
        for (size_t r = 0; j && good && r < j->n; r++) {
            const QJRec* x = &j->rec[r];
            if (x->kind != QJ_REMOVE || x->ti != ti) continue;
            if (c->rows != x->nbefore) good = false;
            else q_gidx_remap(c, x->at, x->n);
        }
        if (good && c->rows == c->t->row_count) c->mut = enlngdb_mutations;
    }
    for (int i = 0; i < 8; i++) {
        QMaxCache* m = &q_max_cache[i];
        if (!m->t || m->mut != valid_at) continue;
        if (m->t < db->tables || m->t >= db->tables + db->table_count) continue;
        int ti = (int)(m->t - db->tables);
        if (!k->touched[ti] && m->rows == m->t->row_count) m->mut = enlngdb_mutations;
    }
}

/* a copy of a table's rows, so a statement that fails half way can put them back */
typedef struct {
    EnlngRow* rows;
    size_t n;
} QSnap;

static QSnap q_snap(const EnlngTable* t) {
    QSnap s;
    s.n = t->row_count;
    s.rows = (EnlngRow*)calloc(s.n + 1, sizeof(EnlngRow));
    for (size_t r = 0; r < s.n; r++) {
        s.rows[r].cell_count = (*enlngdb_row(t, r)).cell_count;
        s.rows[r].cells = (EnlngVal*)malloc((size_t)((*enlngdb_row(t, r)).cell_count ? (*enlngdb_row(t, r)).cell_count : 1) * sizeof(EnlngVal));
        for (int c = 0; c < (*enlngdb_row(t, r)).cell_count; c++) s.rows[r].cells[c] = enlng_copy_val(&(*enlngdb_row(t, r)).cells[c]);
    }
    return s;
}

/* the same for a statement that changes only some rows: the old cells of those rows (rows[i] is the place of old[i]) */
typedef struct {
    EnlngRow* old;
    const size_t* at;
    size_t n;
} QSparse;

static QSparse q_sparse_snap(const EnlngTable* t, const size_t* at, size_t n) {
    QSparse s;
    s.n = n;
    s.at = at;
    s.old = (EnlngRow*)calloc(n + 1, sizeof(EnlngRow));
    for (size_t i = 0; i < n; i++) {
        const EnlngRow* row = &(*enlngdb_row(t, at[i]));
        s.old[i].cell_count = row->cell_count;
        s.old[i].cells = (EnlngVal*)malloc((size_t)(row->cell_count ? row->cell_count : 1) * sizeof(EnlngVal));
        for (int c = 0; c < row->cell_count; c++) s.old[i].cells[c] = enlng_copy_val(&row->cells[c]);
    }
    return s;
}

static void q_sparse_drop(QSparse* s) {
    for (size_t i = 0; i < s->n; i++) {
        for (int c = 0; c < s->old[i].cell_count; c++) enlng_free_val(&s->old[i].cells[c]);
        free(s->old[i].cells);
    }
    free(s->old);
    s->old = NULL;
    s->n = 0;
}

static void q_sparse_restore(EnlngTable* t, QSparse* s) {
    enlngdb_mutations++;
    for (size_t i = 0; i < s->n; i++) {
        EnlngRow* row = &(*enlngdb_row(t, s->at[i]));
        for (int c = 0; c < row->cell_count; c++) enlng_free_val(&row->cells[c]);
        free(row->cells);
        *row = s->old[i];
        memset(&s->old[i], 0, sizeof(EnlngRow));
    }
    s->n = 0;
}

static void q_snap_drop(QSnap* s) {
    for (size_t r = 0; r < s->n; r++) {
        for (int c = 0; c < s->rows[r].cell_count; c++) enlng_free_val(&s->rows[r].cells[c]);
        free(s->rows[r].cells);
    }
    free(s->rows);
    s->rows = NULL;
    s->n = 0;
}

static void q_snap_restore(EnlngTable* t, QSnap* s) {
    enlngdb_free_rows(t);
    t->rowv = s->rows;
    t->row_count = s->n;
    t->row_capacity = s->n;
    s->rows = NULL;
    s->n = 0;
}

/* a row of the table was removed or its key changed: is another table's row still pointing at it? */
static bool q_referenced(EnlngDatabase* db, EnlngTable* parent, const EnlngVal* cells, int only_col, char* err, size_t en) {
    for (int i = 0; i < db->table_count; i++) {
        EnlngTable* child = &db->tables[i];
        for (int c = 0; c < child->col_count; c++) {
            const EnlngColumn* col = &child->columns[c];
            if (strcmp(col->ref_table, parent->name) != 0) continue;
            int pc = q_col_index(parent, col->ref_col);
            if (pc < 0 || (only_col >= 0 && pc != only_col)) continue;
            if (cells[pc].type == ENLNG_VAL_NULL) continue;
            size_t k = 0;
            for (size_t r = 0; r < child->row_count; r++) {
                if (c < (*enlngdb_row(child, r)).cell_count && enlng_compare_vals(&(*enlngdb_row(child, r)).cells[c], &cells[pc]) == 0 && (*enlngdb_row(child, r)).cells[c].type != ENLNG_VAL_NULL) k++;
            }
            if (k > 0) {
                char shown[200];
                q_quote_val(&cells[pc], shown, sizeof(shown));
                snprintf(err, en, "%lu row(s) of '%s' still refer to %s in %s.%s (%s.%s)", (unsigned long)k, child->name, shown, parent->name, col->ref_col, child->name, col->name);
                return false;
            }
        }
    }
    return true;
}

/* rows of other tables that follow a changed key ('on update cascade' / 'set null'), found while checking and done at the end */
typedef struct {
    int table, col;             /* the referring column */
    EnlngVal from, to;          /* the key before and after */
    bool set_null;
} QFollow;

/* a key of the parent changed from old_cells[pcol] to newv: refuse if a referring column says so, else note who follows */
static bool q_follow_key(EnlngDatabase* db, EnlngTable* parent, const EnlngVal* old_cells, int pcol, const EnlngVal* newv,
                         QFollow** list, size_t* n, size_t* cap, char* err, size_t en) {
    for (int i = 0; i < db->table_count; i++) {
        EnlngTable* child = &db->tables[i];
        for (int c = 0; c < child->col_count; c++) {
            const EnlngColumn* col = &child->columns[c];
            if (strcmp(col->ref_table, parent->name) != 0) continue;
            int pc = q_col_index(parent, col->ref_col);
            if (pc != pcol || old_cells[pc].type == ENLNG_VAL_NULL) continue;
            size_t k = 0;
            for (size_t r = 0; r < child->row_count; r++) {
                if (c < (*enlngdb_row(child, r)).cell_count && (*enlngdb_row(child, r)).cells[c].type != ENLNG_VAL_NULL && enlng_compare_vals(&(*enlngdb_row(child, r)).cells[c], &old_cells[pc]) == 0) k++;
            }
            if (k == 0) continue;
            if (col->on_update == 0) {
                char shown[200];
                q_quote_val(&old_cells[pc], shown, sizeof(shown));
                snprintf(err, en, "%lu row(s) of '%s' still refer to %s in %s.%s (%s.%s); nothing was changed. To let them follow the new value, define the column with 'references %s(%s) on update cascade'",
                         (unsigned long)k, child->name, shown, parent->name, col->ref_col, child->name, col->name, parent->name, col->ref_col);
                return false;
            }
            if (col->on_update == 2 && col->not_null) {
                snprintf(err, en, "column '%s' of '%s' is marked not null, so it cannot be set to null when the key it refers to changes", col->name, child->name);
                return false;
            }
            if (*n >= *cap) { *cap = *cap ? *cap * 2 : 8; *list = (QFollow*)realloc(*list, *cap * sizeof(QFollow)); }
            QFollow* f = &(*list)[(*n)++];
            f->table = i;
            f->col = c;
            f->from = enlng_copy_val(&old_cells[pc]);
            f->to = enlng_copy_val(newv);
            f->set_null = col->on_update == 2;
        }
    }
    return true;
}

/* the rows that follow: returns how many cells were changed */
static size_t q_follow_apply(EnlngDatabase* db, QFollow* list, size_t n) {
    size_t changed = 0;
    for (size_t k = 0; k < n; k++) {
        EnlngTable* child = &db->tables[list[k].table];
        for (size_t r = 0; r < child->row_count; r++) {
            EnlngVal* cell = list[k].col < (*enlngdb_row(child, r)).cell_count ? &(*enlngdb_row(child, r)).cells[list[k].col] : NULL;
            if (!cell || cell->type == ENLNG_VAL_NULL || enlng_compare_vals(cell, &list[k].from) != 0) continue;
            q_jr_cell(child, r, list[k].col, cell);
            enlng_free_val(cell);
            *cell = list[k].set_null ? enlng_null() : enlng_copy_val(&list[k].to);
            changed++;
        }
        child->version++;
    }
    if (changed) enlngdb_mutations++;
    return changed;
}

static void q_follow_free(QFollow* list, size_t n) {
    for (size_t k = 0; k < n; k++) { enlng_free_val(&list[k].from); enlng_free_val(&list[k].to); }
    free(list);
}

/* A statement that changes every row (or most of a table at once) needs the word 'confirmed', so a missing 'where'
   or a 'where' that is always true never changes a whole table by mistake. 'preview' shows it without asking. */
static bool q_in_preview = false;
static bool q_mass_refused(bool print_output, const char* what, const char* how) {
    if (q_in_preview) return false;
    if (print_output) {
        printf("REFUSED: %s.\n", what);
        printf("         Nothing was changed. To go ahead, add the word 'confirmed':\n");
        printf("         %s\n", how);
        size_t hl = strlen(how);
        int shown = (int)(hl > 10 && strcmp(how + hl - 10, " confirmed") == 0 ? hl - 10 : hl);
        printf("         ('preview' shows first what it would do: preview %.*s)\n\n", shown, how);
    }
    return true;
}

static void q_print_error(bool print_output, const char* msg, const char* after) {
    snprintf(q_last_error, sizeof(q_last_error), "%s", msg ? msg : "");
    if (print_output) {
        printf("ERROR: %s.\n", msg);
        if (after && *after) printf("       %s\n", after);
        printf("\n");
    }
}

/* ---- Inserting ---- */
typedef struct {
    EnlngVal v[ENLNGDB_MAX_COLS];
    bool given[ENLNGDB_MAX_COLS];
} QInRow;

static void q_inrow_init(QInRow* r) {
    for (int i = 0; i < ENLNGDB_MAX_COLS; i++) { r->v[i] = enlng_null(); r->given[i] = false; }
}

static void q_inrow_free(QInRow* r) {
    for (int i = 0; i < ENLNGDB_MAX_COLS; i++) enlng_free_val(&r->v[i]);
}

/* the place (0, 1, ...) of the row that made the last q_insert_rows fail */
static int q_insert_failed_row = -1;

/* add the rows; all of them go in, or none. note says which key a replaced row had. */
static bool q_insert_rows(QRun* R, EnlngTable* t, QInRow* rows, int nrows, int* replaced, char* note, size_t nn, char* err, size_t en) {
    /* to undo: the rows after 'base' are new, and each replaced older row keeps its old cells here */
    size_t base = t->row_count;
    struct QUndo { size_t r; EnlngVal* cells; int cc; } *undo = NULL;
    size_t nundo = 0, undo_cap = 0;
    int64_t saved_auto[ENLNGDB_MAX_COLS];
    memcpy(saved_auto, t->auto_next, sizeof(saved_auto));
    *replaced = 0;
    note[0] = '\0';
    q_normalize_rows(t);
    q_jr_meta(t);                   /* undo puts the automatic numbers back too */
    bool own_sidx = !q_sidx.on && nrows >= 8;
    if (own_sidx) q_sidx_start();
    /* the largest whole number in each automatic column, found once and kept up to date */
    int64_t auto_max[ENLNGDB_MAX_COLS];
    bool auto_seen[ENLNGDB_MAX_COLS];
    for (int c = 0; c < t->col_count; c++) {
        auto_seen[c] = false;
        auto_max[c] = 0;
        if (!t->columns[c].is_auto) continue;
        QMaxCache* mc = q_max_find(t, c, true);
        if (mc) { auto_max[c] = mc->max; auto_seen[c] = mc->seen; continue; }
        for (size_t r = 0; r < t->row_count; r++) {
            const EnlngVal* v = &(*enlngdb_row(t, r)).cells[c];
            if (v->type == ENLNG_VAL_INT && (!auto_seen[c] || v->int_val > auto_max[c])) { auto_max[c] = v->int_val; auto_seen[c] = true; }
        }
    }
    int at = -1;
    for (int i = 0; i < nrows; i++) {
        EnlngVal* cells = rows[i].v;
        at = i;
        for (int c = 0; c < t->col_count; c++) {
            const EnlngColumn* col = &t->columns[c];
            if (!rows[i].given[c] && col->default_text[0]) {
                enlng_free_val(&cells[c]);
                cells[c] = parse_val_token(col->default_text);
            }
            if (col->is_auto && cells[c].type == ENLNG_VAL_NULL) {
                int64_t next = t->auto_next[c];
                if (auto_seen[c] && auto_max[c] >= next) next = auto_max[c] + 1;
                if (next < 1) next = 1;
                cells[c] = enlng_int(next);
                t->auto_next[c] = next + 1;
            }
            if (!q_coerce(col, &cells[c], err, en)) goto fail;
        }
        int keys[4];
        int nk = q_key_cols(t, keys);
        int target = -1;
        if (nk > 0) {
            bool all_set = true;
            for (int k = 0; k < nk; k++) all_set = all_set && cells[keys[k]].type != ENLNG_VAL_NULL;
            long found = all_set ? q_sidx_find(t, keys, nk, cells, -1) : -1;
            if (found >= 0) target = (int)found;
            for (size_t r = 0; all_set && found == -2 && r < t->row_count && target < 0; r++) {
                bool same = true;
                for (int k = 0; k < nk && same; k++) same = enlng_compare_vals(&(*enlngdb_row(t, r)).cells[keys[k]], &cells[keys[k]]) == 0;
                if (same) target = (int)r;
            }
        }
        if (!q_check_row(R, t, cells, target, err, en)) goto fail;
        if (target >= 0) {
            EnlngRow* row = &(*enlngdb_row(t, target));
            enlngdb_mutations++;                    /* a row is written over: indexes made before are out of date */
            if ((size_t)target < base) {
                if (nundo >= undo_cap) {
                    undo_cap = undo_cap ? undo_cap * 2 : 8;
                    undo = (struct QUndo*)realloc(undo, undo_cap * sizeof(*undo));
                }
                undo[nundo].r = (size_t)target;
                undo[nundo].cells = row->cells;
                undo[nundo].cc = row->cell_count;
                nundo++;
                row->cells = (EnlngVal*)malloc((size_t)(t->col_count ? t->col_count : 1) * sizeof(EnlngVal));
                for (int c = 0; c < t->col_count; c++) row->cells[c] = enlng_null();
                row->cell_count = t->col_count;
            }
            for (int c = 0; c < t->col_count; c++) {
                enlng_free_val(&row->cells[c]);
                row->cells[c] = enlng_copy_val(&cells[c]);
            }
            t->version++;
            (*replaced)++;
            q_sidx_note(t, (size_t)target);
            if (!note[0]) {
                size_t k = 0;
                for (int j = 0; j < nk; j++) {
                    char shown[120];
                    q_quote_val(&cells[keys[j]], shown, sizeof(shown));
                    if (cells[keys[j]].type == ENLNG_VAL_STRING) snprintf(shown, sizeof(shown), "\"%s\"", cells[keys[j]].str_val);
                    k += (size_t)snprintf(note + k, nn - k, "%s%s %s", j ? ", " : "", t->columns[keys[j]].name, shown);
                }
            }
        } else if (!enlngdb_append_row(t, cells, t->col_count)) {
            snprintf(err, en, "out of memory");
            goto fail;
        } else {
            q_sidx_note(t, t->row_count - 1);
            q_idx_append_note(t);
            q_ridx_append_note(t);
        }
        for (int c = 0; c < t->col_count; c++) {
            if (t->columns[c].is_auto && cells[c].type == ENLNG_VAL_INT && (!auto_seen[c] || cells[c].int_val > auto_max[c])) {
                auto_max[c] = cells[c].int_val;
                auto_seen[c] = true;
            }
        }
    }
    if (own_sidx) q_sidx_end();
    if (nundo == 0 && *replaced == 0) {
        for (int c = 0; c < t->col_count; c++) if (t->columns[c].is_auto) q_max_put(t, c, auto_max[c], auto_seen[c]);
    }
    for (size_t u = 0; u < nundo; u++) {
        /* a replaced row: undo keeps its old cells */
        EnlngRow* old = (EnlngRow*)malloc(sizeof(EnlngRow));
        if (old) { old->cells = undo[u].cells; old->cell_count = undo[u].cc; old->origin = t->rowv[undo[u].r].origin; }
        if (!old || !q_jr_rows(t, &undo[u].r, old, 1)) {
            for (int c = 0; c < undo[u].cc; c++) enlng_free_val(&undo[u].cells[c]);
            free(undo[u].cells);
            free(old);
        }
    }
    free(undo);
    return true;
fail:
    q_insert_failed_row = at;
    if (own_sidx) q_sidx_end();
    /* the new rows go, and the replaced rows get their old cells back (the latest change first) */
    for (size_t r = base; r < t->row_count; r++) {
        for (int c = 0; c < (*enlngdb_row(t, r)).cell_count; c++) enlng_free_val(&(*enlngdb_row(t, r)).cells[c]);
        free((*enlngdb_row(t, r)).cells);
    }
    t->row_count = base;
    enlngdb_mutations++;
    for (size_t u = nundo; u-- > 0;) {
        EnlngRow* row = &(*enlngdb_row(t, undo[u].r));
        for (int c = 0; c < row->cell_count; c++) enlng_free_val(&row->cells[c]);
        free(row->cells);
        row->cells = undo[u].cells;
        row->cell_count = undo[u].cc;
    }
    free(undo);
    memcpy(t->auto_next, saved_auto, sizeof(saved_auto));
    return false;
}

static void q_say_inserted(bool print_output, EnlngTable* t, int nrows, int replaced, const char* note) {
    if (!print_output) return;
    if (nrows == 1 && replaced == 1) printf("Query OK, 1 row replaced: '%s' already had a row with %s. (0.04 ms)\n\n", t->name, note);
    else if (replaced > 0) printf("Query OK, %d rows affected, %d of them replaced a row with the same key (0.04 ms)\n\n", nrows, replaced);
    else if (nrows == 1) printf("Query OK, 1 row affected (0.04 ms)\n\n");
    else printf("Query OK, %d rows affected (0.04 ms)\n\n", nrows);
}

/* insert into T with a 1, b "x"  (the table and the columns are made if they are not there yet) */
static bool q_insert_with(EnlngDatabase* db, const char* stmt, bool print_output) {
    const char* start = str_starts_with_ci(stmt, "insert record into ") ? (stmt + 19) : (stmt + 12);
    const char* with_pos = strstr(start, " with ");
    if (!with_pos) with_pos = strstr(start, " WITH ");
    char tbl_name[64];
    int nlen = (int)(with_pos - start);
    if (nlen >= (int)sizeof(tbl_name)) nlen = (int)sizeof(tbl_name) - 1;
    strncpy(tbl_name, start, nlen);
    tbl_name[nlen] = '\0';
    char* tn = trim(tbl_name);
    EnlngTable* tbl = enlngdb_get_table(db, tn);
    if (!tbl && !q_user_admin_only(print_output, "add a table")) return false;
    if (!tbl) tbl = enlngdb_create_table(db, tn, NULL, 0);
    if (!tbl) { q_print_error(print_output, "the database already has the most tables it can hold", ""); return false; }
    if (tbl->view_sql[0]) { q_print_error(print_output, "this is a view, and rows cannot be inserted into a view", ""); return false; }

    char* pairs_copy = strdup(with_pos + 6);
    QInRow* row = (QInRow*)malloc(sizeof(QInRow));
    q_inrow_init(row);
    char err[300] = "";
    bool ok = true;
    char* p = pairs_copy;
    while (*p && ok) {
        while (isspace((unsigned char)*p)) p++;
        if (!*p) break;
        char* item_start = p;
        bool in_q = false;
        char q_char = 0;
        while (*p) {
            if (!in_q && (*p == '"' || *p == '\'')) { in_q = true; q_char = *p; }
            else if (in_q && *p == q_char) in_q = false;
            else if (!in_q && *p == ',') break;
            p++;
        }
        char saved = *p;
        *p = '\0';
        char* pair = trim(item_start);
        char* sep = strpbrk(pair, " :=");
        if (!sep || !*pair) {
            snprintf(err, sizeof(err), *pair ? "'%s' has no value; write it like: with %s 5" : "a value is missing between two commas%s", *pair ? pair : "", pair);
            ok = false;
        } else {
            char col_k[64];
            int klen = (int)(sep - pair);
            if (klen >= (int)sizeof(col_k)) { snprintf(err, sizeof(err), "a column name can have at most %d characters", (int)sizeof(col_k) - 1); ok = false; }
            if (klen >= (int)sizeof(col_k)) klen = (int)sizeof(col_k) - 1;
            strncpy(col_k, pair, klen);
            col_k[klen] = '\0';
            while (*sep == ' ' || *sep == ':' || *sep == '=') sep++;
            /* "name is "Eve"" and "name to "Eve"": the word is the assignment, not part of the value */
            if ((str_starts_with_ci(sep, "is ") || str_starts_with_ci(sep, "to ")) && *(sep + 3 + strspn(sep + 3, " ")) != '\0') {
                sep += 3;
                while (*sep == ' ') sep++;
            }
            int ci = q_col_index(tbl, col_k);
            if (ci < 0) {
                if (tbl->col_count >= ENLNGDB_MAX_COLS) { snprintf(err, sizeof(err), "table '%s' already has %d columns, the most a table can have", tbl->name, ENLNGDB_MAX_COLS); ok = false; }
                else if (q_session_user && !q_session_admin) { snprintf(err, sizeof(err), "table '%s' has no column '%s', and only an admin may add one", tbl->name, col_k); ok = false; }
                else if (!enlngdb_add_column(tbl, col_k, NULL)) { snprintf(err, sizeof(err), "could not add the column '%s'", col_k); ok = false; }
                else ci = tbl->col_count - 1;
            }
            if (ok && ci >= 0) {
                enlng_free_val(&row->v[ci]);
                row->v[ci] = parse_val_token(sep);
                row->given[ci] = true;
            }
        }
        if (saved == ',') {
            p++;
            while (isspace((unsigned char)*p)) p++;
            if (!*p && ok) { snprintf(err, sizeof(err), "a value is missing after the last comma"); ok = false; }
        }
    }
    int replaced = 0;
    char note[96];
    if (ok) {
        QRun R;
        memset(&R, 0, sizeof(R));
        R.db = db;
        ok = q_insert_rows(&R, tbl, row, 1, &replaced, note, sizeof(note), err, sizeof(err));
    }
    if (ok) {
        q_say_inserted(print_output, tbl, 1, replaced, note);
        snprintf(enlngdb_last_insert_replaced, sizeof(enlngdb_last_insert_replaced), "%s", replaced ? note : "");
    } else {
        q_print_error(print_output, err, "Nothing was inserted.");
    }
    q_inrow_free(row);
    free(row);
    free(pairs_copy);
    return ok;
}

/* insert into T [(a, b)] values (1, 2), (3, 4)   and   insert into T [(a, b)] find ... */
static bool q_insert_values(EnlngDatabase* db, const char* stmt, bool print_output) {
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, stmt);
    QP P = {L, NM_SOFT_LIT, false, false, false, false, 0};
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    R.print = print_output;
    bool ok = false;
    char err[300] = "";
    QInRow* rows = NULL;
    int nrows = 0, cap = 0;
    int cols[ENLNGDB_MAX_COLS], ncols = 0;
    QQuery* sel = NULL;
    QSet* res = NULL;

    q_take(L, "insert");
    q_take(L, "record") || q_take(L, "records") || q_take(L, "row") || q_take(L, "rows");
    if (!q_take(L, "into")) { snprintf(err, sizeof(err), "expected 'insert into <table> ...'"); goto done; }
    q_take(L, "table");
    q_take(L, "the");
    QTok* tn = q_peek(L, 0);
    if (tn->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a table name after 'insert into'"); goto done; }
    EnlngTable* t = enlngdb_get_table(db, tn->text);
    if (!t) { q_missing(&R, tn->text); goto done; }
    if (t->view_sql[0]) { snprintf(err, sizeof(err), "'%s' is a view, and rows cannot be inserted into a view", t->name); goto done; }
    L->pos++;
    if (q_take(L, "(")) {
        for (;;) {
            QTok* c = q_peek(L, 0);
            if (c->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a column name in the list after '%s'", t->name); goto done; }
            int ci = q_col_index(t, c->text);
            if (ci < 0) { snprintf(err, sizeof(err), "table '%s' has no column '%s'", t->name, c->text); goto done; }
            if (ncols >= ENLNGDB_MAX_COLS) { snprintf(err, sizeof(err), "more than %d columns are named", ENLNGDB_MAX_COLS); goto done; }
            cols[ncols++] = ci;
            L->pos++;
            if (!q_take(L, ",")) break;
        }
        if (!q_take(L, ")")) { snprintf(err, sizeof(err), "the column list has no ')'"); goto done; }
    } else {
        for (int c = 0; c < t->col_count; c++) cols[ncols++] = c;
    }
    if (q_take(L, "values") || q_take(L, "value")) {
        for (;;) {
            if (!q_take(L, "(")) { snprintf(err, sizeof(err), "each row of 'values' is written in brackets: values (1, \"Asha\")"); goto done; }
            if (nrows >= cap) { cap = cap ? cap * 2 : 4; rows = (QInRow*)realloc(rows, (size_t)cap * sizeof(QInRow)); }
            QInRow* row = &rows[nrows];
            q_inrow_init(row);
            nrows++;
            int k = 0;
            for (;;) {
                if (k >= ncols) { snprintf(err, sizeof(err), "this row has more values than the %d column(s) it fills", ncols); goto done; }
                QExpr* e = qp_value(&P, NM_SOFT_COL);
                if (!e) { snprintf(err, sizeof(err), "%s", L->err); goto done; }
                QEnv E = {NULL, NULL, NULL, 0, false, 0, NULL, &R};
                EnlngVal v = q_eval(&E, e);
                q_free_expr(e);
                if (R.err[0]) { snprintf(err, sizeof(err), "%s", R.err); enlng_free_val(&v); goto done; }
                row->v[cols[k]] = v;
                row->given[cols[k]] = true;
                k++;
                if (!q_take(L, ",")) break;
            }
            if (!q_take(L, ")")) { snprintf(err, sizeof(err), "a row of 'values' has no ')'"); goto done; }
            if (k != ncols) { snprintf(err, sizeof(err), "this row has %d value(s), but %d column(s) are being filled", k, ncols); goto done; }
            if (!q_take(L, ",")) break;
        }
        if (q_peek(L, 0)->kind != QT_END) { snprintf(err, sizeof(err), "I don't understand '%s' here", q_peek(L, 0)->text); goto done; }
    } else if (q_query_start(L, 0)) {
        sel = qp_query(&P);
        if (!sel) { snprintf(err, sizeof(err), "%s", L->err); goto done; }
        if (q_peek(L, 0)->kind != QT_END) { snprintf(err, sizeof(err), "I don't understand '%s' here", q_peek(L, 0)->text); goto done; }
        res = qs_new();
        if (!q_exec(&R, sel, NULL, res)) { snprintf(err, sizeof(err), "%s", R.err); goto done; }
        if (res->ncols != ncols) { snprintf(err, sizeof(err), "the query gives %d column(s), but %d column(s) are being filled", res->ncols, ncols); goto done; }
        cap = (int)res->nrows;
        rows = (QInRow*)malloc(((size_t)cap + 1) * sizeof(QInRow));
        for (size_t r = 0; r < res->nrows; r++) {
            q_inrow_init(&rows[r]);
            nrows++;
            for (int k = 0; k < ncols; k++) {
                rows[r].v[cols[k]] = enlng_copy_val(&res->rows[r][k]);
                rows[r].given[cols[k]] = true;
            }
        }
    } else {
        snprintf(err, sizeof(err), "after the table, write 'with <column> <value>, ...', 'values (...)' or a query");
        goto done;
    }
    if (nrows == 0) {
        if (print_output) printf("Query OK, 0 rows affected (0.04 ms)\n\n");
        ok = true;
        goto done;
    }
    {
        int replaced = 0;
        char note[96];
        ok = q_insert_rows(&R, t, rows, nrows, &replaced, note, sizeof(note), err, sizeof(err));
        if (ok) q_say_inserted(print_output, t, nrows, replaced, note);
    }
done:
    if (!ok) {
        if (!R.err_printed) q_print_error(print_output, err[0] ? err : (R.err[0] ? R.err : L->err), "Nothing was inserted.");
    }
    for (int i = 0; i < nrows; i++) q_inrow_free(&rows[i]);
    free(rows);
    q_set_free(res);
    q_free_query(sel);
    q_lex_free(L);
    return ok;
}

/* ---- Update and delete ---- */

/* the rows that a 'where' picks, as row numbers */
static bool q_matching_rows(QRun* R, EnlngTable* t, QExpr* where, size_t** out, size_t* n, char* err, size_t en) {
    QSet* S = qs_new();
    q_row_env_set(t, S);
    *out = (size_t*)malloc((t->row_count + 1) * sizeof(size_t));
    *n = 0;
    bool ok = true;
    if (where && !q_check(R, where, S, NULL, false, false, err, en)) ok = false;
    size_t ncand = 0;
    size_t* cands = ok && where ? q_where_cands(t, where, S, &ncand) : NULL;
    size_t scan = cands ? ncand : t->row_count;
    for (size_t i = 0; ok && i < scan; i++) {
        size_t r = cands ? cands[i] : i;
        bool hit = true;
        if (where) {
            QEnv E = {S, (*enlngdb_row(t, r)).cells, NULL, 0, false, 0, NULL, R};
            EnlngVal v = q_eval(&E, where);
            hit = q_truth(&v);
            enlng_free_val(&v);
            if (R->err[0]) { snprintf(err, en, "%s", R->err); ok = false; }
        }
        if (hit) (*out)[(*n)++] = r;
    }
    free(cands);
    q_set_free(S);
    return ok;
}

typedef struct {
    int col;
    QExpr* e;
} QAssign;

/* update T set a = 1, b = a + 1 [where ...] [limit N]  /  change a to 1 in T  /  in T change a to 1 */
static bool q_update(EnlngDatabase* db, const char* stmt, bool print_output) {
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, stmt);
    QP P = {L, NM_SOFT_LIT, false, false, false, false, 0};
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    R.print = print_output;
    char err[300] = "";
    bool ok = false;
    QAssign as[ENLNGDB_MAX_COLS];
    int nas = 0;
    QExpr* where = NULL;
    long limit = -1;
    size_t* rows = NULL;
    size_t nrows = 0;
    EnlngTable* t = NULL;
    QSparse snap = {NULL, NULL, 0};
    unsigned long long before_mut = 0;
    QFollow* follow = NULL;
    size_t nfollow = 0, capfollow = 0, followed = 0;
    bool have_snap = false;

    bool in_form = q_take(L, "in");
    if (!in_form && !(q_take(L, "update") || q_take(L, "change") || q_take(L, "modify"))) { snprintf(err, sizeof(err), "expected update, change or modify"); goto done; }
    if (!in_form) {
        q_take(L, "records") || q_take(L, "rows") || q_take(L, "record") || q_take(L, "row");
        q_take(L, "in");
    }
    q_take(L, "the");
    q_take(L, "table");
    q_take(L, "the");
    QTok* tn = q_peek(L, 0);
    if (tn->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a table name"); goto done; }
    t = enlngdb_get_table(db, tn->text);
    if (!t) { q_missing(&R, tn->text); goto done; }
    if (t->view_sql[0]) { snprintf(err, sizeof(err), "'%s' is a view, and a view cannot be changed", t->name); goto done; }
    L->pos++;
    if (in_form && !(q_is(L, 0, "update") || q_is(L, 0, "change") || q_is(L, 0, "set") || q_is(L, 0, "modify"))) {
        snprintf(err, sizeof(err), "after 'in %s' write what to do: update, change or set", t->name);
        goto done;
    }
    while (q_take(L, "update") || q_take(L, "change") || q_take(L, "set") || q_take(L, "modify")) {}
    for (;;) {
        QTok* c = q_peek(L, 0);
        if (c->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a column name to change, like: update %s set marks = 90", t->name); goto done; }
        int ci = q_col_index(t, c->text);
        if (ci < 0) {
            char cols[400] = "";
            for (int k = 0; k < t->col_count; k++) { size_t l = strlen(cols); snprintf(cols + l, sizeof(cols) - l, " %s", t->columns[k].name); }
            const char* cn[ENLNGDB_MAX_COLS];
            for (int k = 0; k < t->col_count; k++) cn[k] = t->columns[k].name;
            const char* guess = q_near(c->text, cn, t->col_count);
            char dym[100] = "";
            if (guess) snprintf(dym, sizeof(dym), " Did you mean '%s'?", guess);
            snprintf(err, sizeof(err), "table '%s' has no column '%s'.%s Its columns are:%s", t->name, c->text, dym, cols);
            goto done;
        }
        L->pos++;
        if (!(q_take(L, "=") || q_take(L, "to") || q_take(L, "is") || q_take(L, ":"))) { snprintf(err, sizeof(err), "after '%s' write '= <value>' or 'to <value>'", c->text); goto done; }
        if (nas >= ENLNGDB_MAX_COLS) { snprintf(err, sizeof(err), "more than %d columns are set", ENLNGDB_MAX_COLS); goto done; }
        QTok* first = q_peek(L, 0);
        bool bare_word = first->kind == QT_WORD && !q_is_number_word(first->text) && !q_is(L, 1, "(");
        QExpr* e = qp_value(&P, NM_SOFT_COL);
        if (!e) { snprintf(err, sizeof(err), "%s", L->err); goto done; }
        /* a value of several bare words, like: change city to New Delhi */
        if (bare_word && e->kind == EK_NAME && q_peek(L, 0)->kind == QT_WORD && !q_is(L, 0, "where") && !q_is(L, 0, "limit") && !q_is(L, 0, "and") && !q_is(L, 0, "confirmed")) {
            char joined[256];
            snprintf(joined, sizeof(joined), "%s", e->text);
            while (q_peek(L, 0)->kind == QT_WORD && !q_is(L, 0, "where") && !q_is(L, 0, "limit")) {
                size_t l = strlen(joined);
                snprintf(joined + l, sizeof(joined) - l, " %s", q_peek(L, 0)->text);
                L->pos++;
            }
            q_free_expr(e);
            e = qe_new(EK_LIT);
            e->val = enlng_str(joined);
        }
        as[nas].col = ci;
        as[nas].e = e;
        nas++;
        if (!q_take(L, ",")) break;
    }
    if (q_take(L, "where")) {
        where = qp_condition(&P, NM_SOFT_LIT, false);
        if (!where) { snprintf(err, sizeof(err), "%s", L->err); goto done; }
    }
    if (q_take(L, "limit")) {
        QTok* n = q_peek(L, 0);
        if (n->kind != QT_WORD || !isdigit((unsigned char)n->text[0])) { snprintf(err, sizeof(err), "'limit' needs a number"); goto done; }
        limit = atol(n->text);
        L->pos++;
    }
    bool confirmed = q_take(L, "confirmed");
    if (q_peek(L, 0)->kind != QT_END) { snprintf(err, sizeof(err), "I don't understand '%s' here. After the values can come: where <condition>, limit N, confirmed", q_peek(L, 0)->text); goto done; }
    if (!where && limit < 0 && !confirmed) {
        char what[200], how[300];
        snprintf(what, sizeof(what), "an 'update' of '%s' with no 'where' would change every row", t->name);
        snprintf(how, sizeof(how), "update %s set ... confirmed", t->name);
        if (q_mass_refused(print_output, what, how)) { R.err_printed = true; goto done; }
    }

    q_normalize_rows(t);
    {
        QSet* S = qs_new();
        q_row_env_set(t, S);
        for (int i = 0; i < nas; i++) {
            if (!q_check(&R, as[i].e, S, NULL, false, false, err, sizeof(err))) { q_set_free(S); goto done; }
        }
        q_set_free(S);
    }
    if (!q_matching_rows(&R, t, where, &rows, &nrows, err, sizeof(err))) goto done;
    if (limit >= 0 && (size_t)limit < nrows) nrows = (size_t)limit;
    if (where && !confirmed && t->row_count > 1 && nrows == t->row_count) {
        char what[200], how[200];
        snprintf(what, sizeof(what), "every one of the %zu rows of '%s' meets this 'where', so it would change them all", nrows, t->name);
        snprintf(how, sizeof(how), "update %s set ... where ... confirmed", t->name);
        if (q_mass_refused(print_output, what, how)) { R.err_printed = true; goto done; }
    }

    /* new values first, from the old rows; then all of them are written */
    {
        EnlngVal* fresh = (EnlngVal*)calloc(nrows * (size_t)nas + 1, sizeof(EnlngVal));
        QSet* S = qs_new();
        q_row_env_set(t, S);
        bool good = true;
        for (size_t r = 0; r < nrows && good; r++) {
            QEnv E = {S, (*enlngdb_row(t, rows[r])).cells, NULL, 0, false, 0, NULL, &R};
            for (int i = 0; i < nas && good; i++) {
                fresh[r * nas + i] = q_eval(&E, as[i].e);
                if (R.err[0]) { snprintf(err, sizeof(err), "%s", R.err); good = false; }
            }
        }
        q_set_free(S);
        if (good) {
            snap = q_sparse_snap(t, rows, nrows);
            have_snap = true;
            before_mut = enlngdb_mutations;
            enlngdb_mutations++;
            for (size_t r = 0; r < nrows; r++) {
                EnlngRow* row = &(*enlngdb_row(t, rows[r]));
                for (int i = 0; i < nas; i++) {
                    enlng_free_val(&row->cells[as[i].col]);
                    row->cells[as[i].col] = enlng_copy_val(&fresh[r * nas + i]);
                }
            }
            q_changed_mask = 0;
            for (int i = 0; i < nas; i++) q_changed_mask |= Q_BIT(as[i].col);
            for (size_t r = 0; r < nrows && good; r++) {
                EnlngRow* row = &(*enlngdb_row(t, rows[r]));
                for (int c = 0; c < t->col_count && good; c++) good = q_coerce(&t->columns[c], &row->cells[c], err, sizeof(err));
                if (good) good = q_check_row(&R, t, row->cells, (int)rows[r], err, sizeof(err));
                /* a key that other tables point to cannot change */
                for (int i = 0; i < nas && good; i++) {
                    EnlngRow* old = &snap.old[r];
                    if (enlng_compare_vals(&old->cells[as[i].col], &row->cells[as[i].col]) != 0) {
                        good = q_follow_key(db, t, old->cells, as[i].col, &row->cells[as[i].col], &follow, &nfollow, &capfollow, err, sizeof(err));
                    }
                }
            }
            q_changed_mask = 0;
            if (good) {
                /* undo keeps the old rows: they are handed over, not copied */
                if (q_jr_rows(t, rows, snap.old, snap.n)) { snap.old = NULL; snap.n = 0; have_snap = false; }
                if (nfollow) followed = q_follow_apply(db, follow, nfollow);
            } else {
                q_sparse_restore(t, &snap);         /* the old rows are back in the table; the list itself is freed at the end */
            }
        }
        for (size_t i = 0; i < nrows * (size_t)nas; i++) enlng_free_val(&fresh[i]);
        free(fresh);
        if (!good) goto done;
    }
    t->version++;
    {
        unsigned long long mask = 0;
        for (int i = 0; i < nas; i++) mask |= Q_BIT(as[i].col);
        q_idx_keep(t, before_mut, mask);
        q_ridx_keep(t, before_mut, mask);
        q_gidx_keep(t, before_mut, mask);
    }
    if (print_output) {
        printf("Query OK, %lu row(s) updated", (unsigned long)nrows);
        if (followed) printf("; %lu reference(s) in other tables followed the new key (on update)", (unsigned long)followed);
        printf(". (0.03 ms)\n\n");
    }
    ok = true;
done:
    if (!ok && !R.err_printed) q_print_error(print_output, err[0] ? err : (R.err[0] ? R.err : L->err), "Nothing was changed.");
    if (have_snap) q_sparse_drop(&snap);
    q_follow_free(follow, nfollow);
    for (int i = 0; i < nas; i++) q_free_expr(as[i].e);
    q_free_expr(where);
    free(rows);
    q_lex_free(L);
    return ok;
}

/* delete [all] [records] from T [where ...] [confirmed] */
/* Deleting rows that other rows refer to. For each referring column: 'restrict' (the default) refuses,
 * 'cascade' deletes the referring rows too (and what refers to them, and so on), 'set null' empties the column.
 * Everything is worked out first, and nothing changes unless all of it is allowed. */
struct QNull { int t; size_t r; int c; };     /* a reference to set to null */

typedef struct {
    bool* gone;                 /* per table: which rows go */
    size_t* ngone;
} QDel;

static bool q_cascade(EnlngDatabase* db, QDel* D, int start, struct QNull** nulls, size_t* nnull, char* err, size_t en) {
    /* the tables whose rows were newly marked; each is looked at once per round */
    bool* dirty = (bool*)calloc((size_t)db->table_count, sizeof(bool));
    dirty[start] = true;
    bool again = true, ok = true;
    size_t null_cap = 0;
    while (again && ok) {
        again = false;
        for (int pi = 0; pi < db->table_count && ok; pi++) {
            if (!dirty[pi]) continue;
            dirty[pi] = false;
            EnlngTable* parent = &db->tables[pi];
            for (int ci = 0; ci < db->table_count && ok; ci++) {
                EnlngTable* child = &db->tables[ci];
                for (int c = 0; c < child->col_count && ok; c++) {
                    const EnlngColumn* col = &child->columns[c];
                    if (strcmp(col->ref_table, parent->name) != 0) continue;
                    int pc = q_col_index(parent, col->ref_col);
                    if (pc < 0) continue;
                    /* the values that go away from the parent column: a row still left with the same value keeps them */
                    QHash* H = qh_new(D->ngone[pi] + 16);
                    bool slow = false;
                    size_t base = 0;
                    for (int k = 0; k < pi; k++) base += db->tables[k].row_count;
                    for (size_t r = 0; r < parent->row_count; r++) {
                        if (!D->gone[base + r] || pc >= (*enlngdb_row(parent, r)).cell_count) continue;
                        const EnlngVal* v = &(*enlngdb_row(parent, r)).cells[pc];
                        if (v->type == ENLNG_VAL_NULL) continue;
                        uint64_t h;
                        if (q_val_hash(v, &h)) qh_add(H, (int64_t)r, h);
                        else slow = true;
                    }
                    size_t cbase = 0;
                    for (int k = 0; k < ci; k++) cbase += db->tables[k].row_count;
                    for (size_t r = 0; r < child->row_count && ok; r++) {
                        if (D->gone[cbase + r] || c >= (*enlngdb_row(child, r)).cell_count) continue;
                        const EnlngVal* v = &(*enlngdb_row(child, r)).cells[c];
                        if (v->type == ENLNG_VAL_NULL) continue;
                        bool hit = false;
                        uint64_t h;
                        if (!slow && q_val_hash(v, &h)) {
                            for (int64_t e = qh_first(H, h); e >= 0 && !hit; e = qh_next(H, e, h)) hit = enlng_compare_vals(&(*enlngdb_row(parent, H->item[e])).cells[pc], v) == 0;
                        } else {
                            for (size_t pr = 0; pr < parent->row_count && !hit; pr++)
                                hit = D->gone[base + pr] && pc < (*enlngdb_row(parent, pr)).cell_count && (*enlngdb_row(parent, pr)).cells[pc].type != ENLNG_VAL_NULL && enlng_compare_vals(&(*enlngdb_row(parent, pr)).cells[pc], v) == 0;
                        }
                        if (!hit) continue;
                        /* a parent row with the same value that stays keeps the reference valid */
                        bool kept = false;
                        for (size_t pr = 0; pr < parent->row_count && !kept && !parent->columns[pc].is_primary_key && !parent->columns[pc].is_unique; pr++)
                            kept = !D->gone[base + pr] && pc < (*enlngdb_row(parent, pr)).cell_count && enlng_compare_vals(&(*enlngdb_row(parent, pr)).cells[pc], v) == 0;
                        if (kept) continue;
                        if (col->on_delete == 1) {
                            D->gone[cbase + r] = true;
                            D->ngone[ci]++;
                            dirty[ci] = true;
                            again = true;
                        } else if (col->on_delete == 2) {
                            if (col->not_null) {
                                snprintf(err, en, "rows of '%s' refer to the deleted rows, and %s.%s cannot be set to null because it is marked not null", child->name, child->name, col->name);
                                ok = false;
                                break;
                            }
                            if (*nnull >= null_cap) {
                                null_cap = null_cap ? null_cap * 2 : 16;
                                *nulls = (struct QNull*)realloc(*nulls, null_cap * sizeof(**nulls));
                            }
                            (*nulls)[*nnull].t = ci;
                            (*nulls)[*nnull].r = r;
                            (*nulls)[*nnull].c = c;
                            (*nnull)++;
                        } else {
                            char shown[200];
                            q_quote_val(v, shown, sizeof(shown));
                            size_t k = 0;
                            for (size_t r2 = 0; r2 < child->row_count; r2++)
                                if (!D->gone[cbase + r2] && c < (*enlngdb_row(child, r2)).cell_count && (*enlngdb_row(child, r2)).cells[c].type != ENLNG_VAL_NULL && enlng_compare_vals(&(*enlngdb_row(child, r2)).cells[c], v) == 0) k++;
                            snprintf(err, en, "%lu row(s) of '%s' still refer to %s in %s.%s (%s.%s); nothing was deleted. To delete them too, define the column with 'references %s(%s) on delete cascade'",
                                     (unsigned long)k, child->name, shown, parent->name, col->ref_col, child->name, col->name, parent->name, col->ref_col);
                            ok = false;
                        }
                    }
                    qh_free(H);
                }
            }
        }
    }
    free(dirty);
    return ok;
}

static bool q_delete(EnlngDatabase* db, const char* stmt, bool print_output) {
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, stmt);
    QP P = {L, NM_SOFT_LIT, false, false, false, false, 0};
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    R.print = print_output;
    char err[300] = "";
    bool ok = false;
    QExpr* where = NULL;
    size_t* rows = NULL;
    size_t nrows = 0;
    bool confirmed = false;
    EnlngTable* t = NULL;

    if (!(q_take(L, "delete") || q_take(L, "remove"))) goto done;
    while (q_take(L, "all") || q_take(L, "records") || q_take(L, "record") || q_take(L, "rows") || q_take(L, "row") || q_take(L, "the") || q_take(L, "data")) {}
    if (!(q_take(L, "from") || q_take(L, "in"))) { snprintf(err, sizeof(err), "expected 'delete from <table> where <condition>'"); goto done; }
    q_take(L, "the");
    q_take(L, "table");
    QTok* tn = q_peek(L, 0);
    if (tn->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a table name after 'delete from'"); goto done; }
    t = enlngdb_get_table(db, tn->text);
    if (!t) { q_missing(&R, tn->text); goto done; }
    if (t->view_sql[0]) { snprintf(err, sizeof(err), "'%s' is a view, and rows cannot be deleted from a view", t->name); goto done; }
    L->pos++;
    for (;;) {
        if (q_take(L, "confirmed")) { confirmed = true; continue; }
        if (q_take(L, "where")) {
            if (where) { snprintf(err, sizeof(err), "only one 'where' is possible; join conditions with 'and' / 'or'"); goto done; }
            where = qp_condition(&P, NM_SOFT_LIT, false);
            if (!where) { snprintf(err, sizeof(err), "%s", L->err); goto done; }
            continue;
        }
        break;
    }
    if (q_peek(L, 0)->kind != QT_END) { snprintf(err, sizeof(err), "I don't understand '%s' here. After the table can come: where <condition>, confirmed", q_peek(L, 0)->text); goto done; }

    if (!where && !confirmed && !q_in_preview) {
        if (print_output) {
            printf("REFUSED: 'delete from %s' with no 'where' would remove every row.\n", t->name);
            printf("         Nothing was deleted. To go ahead, add the word 'confirmed':\n");
            printf("         delete all from %s confirmed;\n\n", t->name);
        }
        R.err_printed = true;
        goto done;
    }
    q_normalize_rows(t);
    if (!q_matching_rows(&R, t, where, &rows, &nrows, err, sizeof(err))) goto done;
    if (where && !confirmed && t->row_count > 1 && nrows == t->row_count) {
        char what[200], how[200];
        snprintf(what, sizeof(what), "every one of the %zu rows of '%s' meets this 'where', so it would delete them all", nrows, t->name);
        snprintf(how, sizeof(how), "delete from %s where ... confirmed", t->name);
        if (q_mass_refused(print_output, what, how)) { R.err_printed = true; goto done; }
    }
    {
        /* every row of every table gets a place in one array: gone[base of the table + row] */
        int ti = (int)(t - db->tables);
        size_t total = 0;
        for (int k = 0; k < db->table_count; k++) { q_normalize_rows(&db->tables[k]); total += db->tables[k].row_count; }
        QDel D;
        D.gone = (bool*)calloc(total + 1, sizeof(bool));
        D.ngone = (size_t*)calloc((size_t)db->table_count, sizeof(size_t));
        size_t tbase = 0;
        for (int k = 0; k < ti; k++) tbase += db->tables[k].row_count;
        for (size_t i = 0; i < nrows; i++) D.gone[tbase + rows[i]] = true;
        D.ngone[ti] = nrows;
        struct QNull* nulls = NULL;
        size_t nnull = 0;
        if (nrows && !q_cascade(db, &D, ti, &nulls, &nnull, err, sizeof(err))) {
            free(D.gone); free(D.ngone); free(nulls);
            goto done;
        }
        /* allowed: set the nulls, then take the rows away */
        size_t set_null = 0;
        for (size_t i = 0; i < nnull; i++) {
            size_t b = 0;
            for (int k = 0; k < nulls[i].t; k++) b += db->tables[k].row_count;
            if (D.gone[b + nulls[i].r]) continue;
            EnlngVal* v = &(*enlngdb_row(&db->tables[nulls[i].t], nulls[i].r)).cells[nulls[i].c];
            if (v->type == ENLNG_VAL_NULL) continue;
            q_jr_cell(&db->tables[nulls[i].t], nulls[i].r, nulls[i].c, v);
            enlng_free_val(v);
            *v = enlng_null();
            db->tables[nulls[i].t].version++;
            enlngdb_mutations++;
            set_null++;
        }
        size_t base = 0;
        size_t others = 0;
        for (int k = 0; k < db->table_count; k++) {
            EnlngTable* tk = &db->tables[k];
            size_t n_before = tk->row_count, w = 0;
            /* the rows that go are kept for undo, when it is kept (they are moved, not copied) */
            size_t ng = 0;
            if (q_jr_place(tk) >= 0) for (size_t r = 0; r < n_before; r++) ng += D.gone[base + r] ? 1 : 0;
            size_t* gone_at = ng ? (size_t*)malloc(ng * sizeof(size_t)) : NULL;
            EnlngRow* gone_rows = ng ? (EnlngRow*)malloc(ng * sizeof(EnlngRow)) : NULL;
            if (ng && (!gone_at || !gone_rows)) { free(gone_at); free(gone_rows); gone_at = NULL; gone_rows = NULL; q_jr->broken = true; }
            size_t g = 0;
            for (size_t r = 0; r < n_before; r++) {
                if (D.gone[base + r]) {
                    if (gone_rows) { gone_at[g] = r; gone_rows[g] = (*enlngdb_row(tk, r)); g++; }
                    else q_row_free(&tk->rowv[r]);
                } else {
                    if (w != r) tk->rowv[w] = tk->rowv[r];
                    w++;
                }
            }
            tk->row_count = w;
            if (gone_rows && !q_jr_remove(tk, n_before, gone_at, gone_rows, g)) {
                for (size_t i = 0; i < g; i++) q_row_free(&gone_rows[i]);
                free(gone_at);
                free(gone_rows);
            }
            enlngdb_mutations++;
            if (w != n_before) tk->version++;
            if (k != ti) others += n_before - w;
            base += n_before;
        }
        if (print_output) {
            printf("Query OK, %lu row(s) deleted", (unsigned long)nrows);
            if (others) printf("; %lu row(s) that referred to them were deleted too (on delete cascade)", (unsigned long)others);
            if (set_null) printf("; %lu reference(s) were set to null (on delete set null)", (unsigned long)set_null);
            printf(". (0.02 ms)\n\n");
        }
        free(D.gone); free(D.ngone); free(nulls);
    }
    ok = true;
done:
    if (!ok && !R.err_printed) q_print_error(print_output, err[0] ? err : (R.err[0] ? R.err : L->err), "");
    q_free_expr(where);
    free(rows);
    q_lex_free(L);
    return ok;
}

/* truncate [table] T confirmed */
static bool q_truncate(EnlngDatabase* db, const char* stmt, bool print_output) {
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, stmt);
    char err[300] = "";
    bool ok = false;
    q_take(L, "truncate");
    q_take(L, "table");
    QTok* tn = q_peek(L, 0);
    EnlngTable* t = tn->kind == QT_WORD ? enlngdb_get_table(db, tn->text) : NULL;
    if (tn->kind != QT_WORD) { snprintf(err, sizeof(err), "expected: truncate table <name> confirmed"); goto done; }
    if (!t) {
        QRun R;
        memset(&R, 0, sizeof(R));
        R.db = db;
        R.print = print_output;
        q_missing(&R, tn->text);
        q_lex_free(L);
        return false;
    }
    L->pos++;
    if (!q_take(L, "confirmed")) {
        if (print_output) {
            printf("REFUSED: 'truncate table %s' would remove every row.\n", t->name);
            printf("         Nothing was deleted. To go ahead, add the word 'confirmed':\n");
            printf("         truncate table %s confirmed;\n\n", t->name);
        }
        q_lex_free(L);
        return false;
    }
    for (size_t r = 0; r < t->row_count; r++) {
        if (!q_referenced(db, t, (*enlngdb_row(t, r)).cells, -1, err, sizeof(err))) goto done;
    }
    {
        size_t n = t->row_count;
        enlngdb_free_rows(t);
        t->version++;
        for (int c = 0; c < t->col_count; c++) t->auto_next[c] = 0;
        if (print_output) printf("Query OK, %lu row(s) deleted. (0.02 ms)\n\n", (unsigned long)n);
    }
    ok = true;
done:
    if (!ok) q_print_error(print_output, err, "Nothing was deleted.");
    q_lex_free(L);
    return ok;
}

/* ---- Tables, views, indexes ------------------------------------------------------------------ */

/* the words after a column's name: a type, primary key, not null, unique, auto_increment, default, check, references */
static bool q_parse_attrs(QLex* L, int from, int to, EnlngColumn* col, char* err, size_t en) {
    int i = from;
    while (i < to) {
        QTok* t = &L->t[i];
        if (t->kind != QT_WORD) {
            snprintf(err, en, "I don't understand '%s' in the definition of column '%s'", t->text, col->name);
            return false;
        }
        const char* w = t->text;
        bool auto_col = false;
        int kind = q_kind_word(w, &auto_col);
        if (str_ci_cmp(w, "as") == 0 || str_ci_cmp(w, "null") == 0) {
            i++;
        } else if (kind >= 0) {
            col->kind = (uint8_t)kind;
            if (auto_col) col->is_auto = true;
            i++;
            if (i < to && L->t[i].kind == QT_SYM && L->t[i].text[0] == '(') {       /* varchar(20), decimal(10, 2) */
                while (i < to && !(L->t[i].kind == QT_SYM && L->t[i].text[0] == ')')) i++;
                i++;
            }
        } else if (str_ci_cmp(w, "primary") == 0 && i + 1 < to && str_ci_cmp(L->t[i + 1].text, "key") == 0) {
            col->is_primary_key = true;
            i += 2;
        } else if (str_ci_cmp(w, "not") == 0 && i + 1 < to && str_ci_cmp(L->t[i + 1].text, "null") == 0) {
            col->not_null = true;
            i += 2;
        } else if (str_ci_cmp(w, "required") == 0 || str_ci_cmp(w, "mandatory") == 0) {
            col->not_null = true;
            i++;
        } else if (str_ci_cmp(w, "unique") == 0) {
            col->is_unique = true;
            i++;
        } else if (str_ci_cmp(w, "auto_increment") == 0 || str_ci_cmp(w, "autoincrement") == 0 || str_ci_cmp(w, "auto") == 0) {
            col->is_auto = true;
            i++;
        } else if (str_ci_cmp(w, "default") == 0) {
            i++;
            if (i >= to) { snprintf(err, en, "'default' needs a value, like: default 0"); return false; }
            if (L->t[i].kind == QT_SYM && L->t[i].text[0] == '(') {
                int j = i + 1;
                while (j < to && !(L->t[j].kind == QT_SYM && L->t[j].text[0] == ')')) j++;
                char whole[1200];
                q_text(L, i + 1, j, whole, sizeof(whole));
                if (strlen(whole) >= sizeof(col->default_text)) { snprintf(err, en, "the default of column '%s' can be at most %d characters", col->name, (int)sizeof(col->default_text) - 1); return false; }
                snprintf(col->default_text, sizeof(col->default_text), "%s", whole);
                i = j + 1;
            } else if (L->t[i].kind == QT_SYM && L->t[i].text[0] == '-' && i + 1 < to) {
                snprintf(col->default_text, sizeof(col->default_text), "-%s", L->t[i + 1].text);
                i += 2;
            } else {
                const char* dv = q_tok_text(&L->t[i]);
                if (strlen(dv) >= sizeof(col->default_text)) { snprintf(err, en, "the default of column '%s' can be at most %d characters", col->name, (int)sizeof(col->default_text) - 1); return false; }
                snprintf(col->default_text, sizeof(col->default_text), "%s", dv);
                i++;
            }
        } else if (str_ci_cmp(w, "check") == 0) {
            i++;
            if (i < to && L->t[i].kind == QT_SYM && L->t[i].text[0] == '(') {
                int depth = 0, j = i;
                for (; j < to; j++) {
                    if (L->t[j].kind == QT_SYM && L->t[j].text[0] == '(') depth++;
                    if (L->t[j].kind == QT_SYM && L->t[j].text[0] == ')' && --depth == 0) break;
                }
                char whole[1200];
                q_text(L, i + 1, j, whole, sizeof(whole));
                if (strlen(whole) >= sizeof(col->check_text)) { snprintf(err, en, "the check of column '%s' can be at most %d characters", col->name, (int)sizeof(col->check_text) - 1); return false; }
                snprintf(col->check_text, sizeof(col->check_text), "%s", whole);
                i = j + 1;
            } else {
                char whole[1200];
                q_text(L, i, to, whole, sizeof(whole));
                if (strlen(whole) >= sizeof(col->check_text)) { snprintf(err, en, "the check of column '%s' can be at most %d characters", col->name, (int)sizeof(col->check_text) - 1); return false; }
                snprintf(col->check_text, sizeof(col->check_text), "%s", whole);
                i = to;
            }
            if (!col->check_text[0]) { snprintf(err, en, "'check' needs a condition, like: check (marks >= 0)"); return false; }
        } else if (str_ci_cmp(w, "references") == 0) {
            i++;
            if (i >= to || L->t[i].kind != QT_WORD) { snprintf(err, en, "'references' needs a table, like: references student(id)"); return false; }
            snprintf(col->ref_table, sizeof(col->ref_table), "%s", L->t[i].text);
            i++;
            if (i < to && L->t[i].kind == QT_SYM && L->t[i].text[0] == '(' && i + 2 < to + 1) {
                snprintf(col->ref_col, sizeof(col->ref_col), "%s", L->t[i + 1].text);
                i += 3;
            }
            while (i < to && str_ci_cmp(L->t[i].text, "on") == 0) {
                if (i + 1 < to && str_ci_cmp(L->t[i + 1].text, "update") == 0) {
                    i += 2;
                    if (i < to && str_ci_cmp(L->t[i].text, "cascade") == 0) { col->on_update = 1; i++; }
                    else if (i + 1 < to && str_ci_cmp(L->t[i].text, "set") == 0 && str_ci_cmp(L->t[i + 1].text, "null") == 0) { col->on_update = 2; i += 2; }
                    else if (i < to && str_ci_cmp(L->t[i].text, "restrict") == 0) { col->on_update = 0; i++; }
                    else if (i + 1 < to && str_ci_cmp(L->t[i].text, "no") == 0 && str_ci_cmp(L->t[i + 1].text, "action") == 0) { col->on_update = 0; i += 2; }
                    else { snprintf(err, en, "after 'on update' write cascade, set null or restrict"); return false; }
                    continue;
                }
                if (!(i + 1 < to && str_ci_cmp(L->t[i + 1].text, "delete") == 0)) { snprintf(err, en, "after 'on' write 'delete' or 'update': on delete cascade, on update cascade, on delete set null"); return false; }
                i += 2;
                if (i < to && str_ci_cmp(L->t[i].text, "cascade") == 0) { col->on_delete = 1; i++; }
                else if (i + 1 < to && str_ci_cmp(L->t[i].text, "set") == 0 && str_ci_cmp(L->t[i + 1].text, "null") == 0) { col->on_delete = 2; i += 2; }
                else if (i < to && str_ci_cmp(L->t[i].text, "restrict") == 0) { col->on_delete = 0; i++; }
                else if (i + 1 < to && str_ci_cmp(L->t[i].text, "no") == 0 && str_ci_cmp(L->t[i + 1].text, "action") == 0) { col->on_delete = 0; i += 2; }
                else { snprintf(err, en, "after 'on delete' write cascade, set null or restrict"); return false; }
            }
        } else {
            snprintf(err, en, "I don't understand '%s' in the definition of column '%s'. A column can have: a type (integer, real, text, boolean, date), primary key, not null, unique, auto_increment, default <value>, check (<condition>), references <table>(<column>)", w, col->name);
            return false;
        }
    }
    return true;
}

/* the column a 'references' points at, when it was not named: the key of that table */
static bool q_resolve_reference(EnlngDatabase* db, EnlngTable* self, EnlngColumn* col, char* err, size_t en) {
    if (!col->ref_table[0]) return true;
    EnlngTable* p = strcmp(col->ref_table, self->name) == 0 ? self : enlngdb_get_table(db, col->ref_table);
    if (!p) { snprintf(err, en, "column '%s' refers to table '%s', which does not exist", col->name, col->ref_table); return false; }
    if (p->view_sql[0]) { snprintf(err, en, "column '%s' refers to '%s', which is a view", col->name, col->ref_table); return false; }
    if (!col->ref_col[0]) {
        int keys[4];
        int nk = q_key_cols(p, keys);
        if (nk != 1) { snprintf(err, en, "column '%s' refers to '%s', which has no single key column; name the column: references %s(<column>)", col->name, col->ref_table, col->ref_table); return false; }
        snprintf(col->ref_col, sizeof(col->ref_col), "%s", p->columns[keys[0]].name);
    }
    if (q_col_index(p, col->ref_col) < 0) { snprintf(err, en, "table '%s' has no column '%s' for column '%s' to refer to", col->ref_table, col->ref_col, col->name); return false; }
    return true;
}

/* a check must read, and name only the table's columns */
static bool q_validate_check(EnlngTable* t, const char* text, char* err, size_t en) {
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, text);
    QP P = {L, NM_SOFT_LIT, false, false, false, false, 0};
    QExpr* e = qp_condition(&P, NM_SOFT_LIT, false);
    bool ok = e && q_peek(L, 0)->kind == QT_END;
    if (!ok) snprintf(err, en, "the check '%s' cannot be read: %s", text, L->err[0] ? L->err : "something is left over");
    if (ok) {
        QSet* S = qs_new();
        q_row_env_set(t, S);
        QRun R;
        memset(&R, 0, sizeof(R));
        ok = q_check(&R, e, S, NULL, false, false, err, en);
        q_set_free(S);
    }
    q_free_expr(e);
    q_lex_free(L);
    return ok;
}

static bool q_name_ok(const char* name, char* err, size_t en) {
    if (!name[0] || strlen(name) >= ENLNGDB_MAX_NAME) { snprintf(err, en, "a name must be 1 to %d characters", ENLNGDB_MAX_NAME - 1); return false; }
    return true;
}

/* create [temporary] table [if not exists] T with a, b integer ... / (a, b ...) / as <query> */
static bool q_create_table(EnlngDatabase* db, const char* stmt, bool print_output) {
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, stmt);
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    R.print = print_output;
    char err[300] = "";
    bool ok = false;
    EnlngColumn* cols = (EnlngColumn*)calloc(ENLNGDB_MAX_COLS + 1, sizeof(EnlngColumn));
    int ncols = 0;
    EnlngIndex uniq[ENLNGDB_MAX_INDEXES];
    int nuniq = 0;
    QQuery* sel = NULL;
    QSet* res = NULL;

    q_take(L, "create");
    bool temp = q_take(L, "temporary") || q_take(L, "temp");
    q_take(L, "table");
    bool if_not_exists = false;
    if (q_is(L, 0, "if") && q_is(L, 1, "not") && (q_is(L, 2, "exists") || q_is(L, 2, "exist"))) { L->pos += 3; if_not_exists = true; }
    QTok* nt = q_peek(L, 0);
    if (nt->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a table name: create table users with id, name"); goto done; }
    char tname[64];
    if (strlen(nt->text) >= sizeof(tname)) { snprintf(err, sizeof(err), "a table name can have at most %d characters", (int)sizeof(tname) - 1); goto done; }
    snprintf(tname, sizeof(tname), "%s", nt->text);
    if (!q_name_ok(tname, err, sizeof(err))) goto done;
    L->pos++;

    if (enlngdb_get_table(db, tname)) {
        if (print_output) printf("Query OK, 0 rows affected. Table '%s' already exists. (0.01 ms)\n\n", tname);
        ok = true;
        (void)if_not_exists;
        goto done;
    }

    if (q_take(L, "as")) {
        sel = qp_query(&(QP){L, NM_SOFT_LIT, false, false, false, false, 0});
        if (!sel) { snprintf(err, sizeof(err), "%s", L->err); goto done; }
        if (q_peek(L, 0)->kind != QT_END) { snprintf(err, sizeof(err), "I don't understand '%s' here", q_peek(L, 0)->text); goto done; }
        res = qs_new();
        if (!q_exec(&R, sel, NULL, res)) { snprintf(err, sizeof(err), "%s", R.err); goto done; }
        if (res->ncols > ENLNGDB_MAX_COLS) { snprintf(err, sizeof(err), "a table can have at most %d columns", ENLNGDB_MAX_COLS); goto done; }
        for (int c = 0; c < res->ncols; c++) {
            char nm[130];
            q_title_name(res->names[c], nm, sizeof(nm));
            for (int k = 0; k < c; k++) if (str_ci_cmp(cols[k].name, nm) == 0) { snprintf(err, sizeof(err), "two columns of the query are called '%s'; give one a name with 'as'", nm); goto done; }
            if (!q_name_ok(nm, err, sizeof(err))) goto done;
            snprintf(cols[c].name, sizeof(cols[c].name), "%s", nm);
            cols[c].type = ENLNG_VAL_STRING;
        }
        ncols = res->ncols;
    } else {
        q_take(L, "with");
        bool paren = q_take(L, "(");
        for (;;) {
            if (q_peek(L, 0)->kind == QT_END) break;
            int a = L->pos, depth = 0;
            while (q_peek(L, 0)->kind != QT_END) {
                if (q_is(L, 0, "(")) depth++;
                else if (q_is(L, 0, ")")) { if (depth == 0 && paren) break; depth--; }
                else if (q_is(L, 0, ",") && depth == 0) break;
                L->pos++;
            }
            int b = L->pos;
            if (a == b) { snprintf(err, sizeof(err), "a column definition is empty (a stray comma?)"); goto done; }
            QTok* first = &L->t[a];
            int i = a;
            if (str_ci_cmp(first->text, "constraint") == 0 && first->kind == QT_WORD) { i += 2; first = &L->t[i]; }
            bool table_level = first->kind == QT_WORD && i + 1 < b && L->t[i + 1].kind != QT_END &&
                               ((str_ci_cmp(first->text, "primary") == 0 && str_ci_cmp(L->t[i + 1].text, "key") == 0 && i + 2 < b && L->t[i + 2].text[0] == '(') ||
                                (str_ci_cmp(first->text, "unique") == 0 && L->t[i + 1].text[0] == '(') ||
                                (str_ci_cmp(first->text, "foreign") == 0 && str_ci_cmp(L->t[i + 1].text, "key") == 0) ||
                                (str_ci_cmp(first->text, "check") == 0 && L->t[i + 1].text[0] == '('));
            if (table_level) {
                bool pk = str_ci_cmp(first->text, "primary") == 0, un = str_ci_cmp(first->text, "unique") == 0, fk = str_ci_cmp(first->text, "foreign") == 0;
                if (!pk && !un && !fk) { snprintf(err, sizeof(err), "put 'check' on the column it is about: marks integer check (marks >= 0)"); goto done; }
                int j = i + (un ? 1 : 2);
                if (!(j < b && L->t[j].text[0] == '(')) { snprintf(err, sizeof(err), "expected a column list in brackets after '%s'", first->text); goto done; }
                j++;
                int named[4], nn = 0;
                for (; j < b && L->t[j].text[0] != ')'; j++) {
                    if (L->t[j].kind == QT_SYM) continue;
                    int ci = -1;
                    for (int c = 0; c < ncols; c++) if (str_ci_cmp(cols[c].name, L->t[j].text) == 0) ci = c;
                    if (ci < 0 || nn >= 4) { snprintf(err, sizeof(err), "'%s' is not one of the columns defined before it (at most 4 columns)", L->t[j].text); goto done; }
                    named[nn++] = ci;
                }
                j++;
                if (nn == 0) { snprintf(err, sizeof(err), "the column list is empty"); goto done; }
                if (pk) for (int k = 0; k < nn; k++) cols[named[k]].is_primary_key = true;
                if (un) {
                    if (nn == 1) cols[named[0]].is_unique = true;
                    else if (nuniq < ENLNGDB_MAX_INDEXES) {
                        memset(&uniq[nuniq], 0, sizeof(EnlngIndex));
                        uniq[nuniq].is_unique = true;
                        uniq[nuniq].col_count = nn;
                        snprintf(uniq[nuniq].name, sizeof(uniq[0].name), "%s_unique_%d", tname, nuniq + 1);
                        for (int k = 0; k < nn; k++) snprintf(uniq[nuniq].cols[k], sizeof(uniq[0].cols[0]), "%s", cols[named[k]].name);
                        nuniq++;
                    }
                }
                if (fk) {
                    if (nn != 1 || !(j < b && str_ci_cmp(L->t[j].text, "references") == 0)) { snprintf(err, sizeof(err), "write it like: foreign key (student_id) references student(id)"); goto done; }
                    EnlngColumn tmp;
                    memset(&tmp, 0, sizeof(tmp));
                    snprintf(tmp.name, sizeof(tmp.name), "%s", cols[named[0]].name);
                    if (!q_parse_attrs(L, j, b, &tmp, err, sizeof(err))) goto done;
                    snprintf(cols[named[0]].ref_table, sizeof(cols[0].ref_table), "%s", tmp.ref_table);
                    cols[named[0]].on_delete = tmp.on_delete;
                    snprintf(cols[named[0]].ref_col, sizeof(cols[0].ref_col), "%s", tmp.ref_col);
                }
            } else {
                if (ncols >= ENLNGDB_MAX_COLS) { snprintf(err, sizeof(err), "a table can have at most %d columns", ENLNGDB_MAX_COLS); goto done; }
                if (first->kind != QT_WORD && first->kind != QT_STR) { snprintf(err, sizeof(err), "expected a column name, found '%s'", first->text); goto done; }
                if (first->kind == QT_WORD && strchr(first->text, ':')) { snprintf(err, sizeof(err), "'%s' is not a column name. Write the columns after 'with' on one line, separated by commas: create table %s with id integer, name text", first->text, tname); goto done; }
                EnlngColumn* col = &cols[ncols];
                memset(col, 0, sizeof(*col));
                EnlngVal nv = parse_val_token(first->text);
                const char* want_name = nv.type == ENLNG_VAL_STRING && nv.str_val ? nv.str_val : first->text;
                if (strlen(want_name) >= sizeof(col->name)) { enlng_free_val(&nv); snprintf(err, sizeof(err), "a column name can have at most %d characters", (int)sizeof(col->name) - 1); goto done; }
                snprintf(col->name, sizeof(col->name), "%s", want_name);
                enlng_free_val(&nv);
                col->type = ENLNG_VAL_STRING;
                if (!q_name_ok(col->name, err, sizeof(err))) goto done;
                for (int c = 0; c < ncols; c++) if (str_ci_cmp(cols[c].name, col->name) == 0) { snprintf(err, sizeof(err), "two columns are called '%s'", col->name); goto done; }
                if (!q_parse_attrs(L, i + 1, b, col, err, sizeof(err))) goto done;
                ncols++;
            }
            if (!q_take(L, ",")) break;
            if (q_peek(L, 0)->kind == QT_END || (paren && q_is(L, 0, ")"))) { snprintf(err, sizeof(err), "a column definition is missing after the last comma"); goto done; }
        }
        if (paren && !q_take(L, ")")) { snprintf(err, sizeof(err), "the column list has no ')'"); goto done; }
        if (q_peek(L, 0)->kind != QT_END) { snprintf(err, sizeof(err), "I don't understand '%s' here", q_peek(L, 0)->text); goto done; }
        if (ncols == 0) { snprintf(err, sizeof(err), "a table needs at least one column: create table users with id, name"); goto done; }
    }

    {
        if (db->table_count >= ENLNGDB_MAX_TABLES) { snprintf(err, sizeof(err), "the database already has the most tables it can hold (%d)", ENLNGDB_MAX_TABLES); goto done; }
        EnlngTable* t = enlngdb_create_table(db, tname, cols, ncols);
        if (!t) { snprintf(err, sizeof(err), "the table could not be created"); goto done; }
        t->is_temp = temp;
        for (int i = 0; i < nuniq; i++) t->indexes[t->index_count++] = uniq[i];
        bool good = true;
        for (int c = 0; c < t->col_count && good; c++) {
            good = q_resolve_reference(db, t, &t->columns[c], err, sizeof(err));
            if (good && t->columns[c].check_text[0]) good = q_validate_check(t, t->columns[c].check_text, err, sizeof(err));
            if (good && t->columns[c].default_text[0]) {
                EnlngVal d = parse_val_token(t->columns[c].default_text);
                good = q_coerce(&t->columns[c], &d, err, sizeof(err));
                enlng_free_val(&d);
            }
        }
        if (good && res) {
            QInRow* row = (QInRow*)malloc(sizeof(QInRow));
            for (size_t r = 0; r < res->nrows; r++) {
                EnlngVal cells[ENLNGDB_MAX_COLS];
                for (int c = 0; c < ncols; c++) cells[c] = res->rows[r][c];
                enlngdb_append_row(t, cells, ncols);
            }
            free(row);
        }
        if (!good) {
            enlngdb_drop_table(db, tname, true);
            goto done;
        }
        if (print_output) printf("Query OK, 0 rows affected. Table '%s' created with %d columns. (0.05 ms)\n\n", tname, ncols);
    }
    ok = true;
done:
    if (!ok && !R.err_printed) q_print_error(print_output, err[0] ? err : (R.err[0] ? R.err : L->err), "");
    q_set_free(res);
    q_free_query(sel);
    free(cols);
    q_lex_free(L);
    return ok;
}

/* alter table T add column ... | drop column ... | rename to ... | rename column a to b | modify column c ... */
static bool q_alter(EnlngDatabase* db, const char* stmt, bool print_output, bool* handled_drop) {
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, stmt);
    char err[300] = "";
    bool ok = false;
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    R.print = print_output;
    char tname[64] = {0}, cname[64] = {0};
    EnlngColumn col;
    memset(&col, 0, sizeof(col));
    col.type = ENLNG_VAL_STRING;
    int action = 0;     /* 1 add, 2 drop, 3 rename table, 4 rename column, 5 modify */
    char newname[64] = {0};
    *handled_drop = false;

    if (q_take(L, "alter")) {
        q_take(L, "table");
        if (q_peek(L, 0)->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a table name: alter table users add column age"); goto done; }
        snprintf(tname, sizeof(tname), "%s", q_peek(L, 0)->text);
        L->pos++;
        if (q_take(L, "add")) {
            action = 1;
            q_take(L, "column");
        } else if (q_take(L, "drop") || q_take(L, "delete") || q_take(L, "remove")) {
            action = 2;
            q_take(L, "column");
        } else if (q_take(L, "rename")) {
            if (q_take(L, "column")) action = 4;
            else if (q_take(L, "to")) action = 3;
            else if (q_peek(L, 1)->kind == QT_WORD && q_is(L, 1, "to")) action = 4;
            else action = 3;
        } else if (q_take(L, "modify") || q_take(L, "alter") || q_take(L, "change")) {
            action = 5;
            q_take(L, "column");
        } else {
            snprintf(err, sizeof(err), "after the table write: add column, drop column, rename to, rename column or modify column");
            goto done;
        }
        if (action == 3) {
            if (q_peek(L, 0)->kind != QT_WORD) { snprintf(err, sizeof(err), "expected the new name of the table"); goto done; }
            if (strlen(q_peek(L, 0)->text) >= sizeof(newname)) { snprintf(err, sizeof(err), "a name can have at most %d characters", (int)sizeof(newname) - 1); goto done; }
            snprintf(newname, sizeof(newname), "%s", q_peek(L, 0)->text);
            L->pos++;
        } else {
            if (q_peek(L, 0)->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a column name"); goto done; }
            if (strlen(q_peek(L, 0)->text) >= sizeof(cname)) { snprintf(err, sizeof(err), "a name can have at most %d characters", (int)sizeof(cname) - 1); goto done; }
            snprintf(cname, sizeof(cname), "%s", q_peek(L, 0)->text);
            L->pos++;
            if (action == 4) {
                if (!q_take(L, "to") || q_peek(L, 0)->kind != QT_WORD) { snprintf(err, sizeof(err), "write it like: alter table %s rename column %s to new_name", tname, cname); goto done; }
                if (strlen(q_peek(L, 0)->text) >= sizeof(newname)) { snprintf(err, sizeof(err), "a name can have at most %d characters", (int)sizeof(newname) - 1); goto done; }
                snprintf(newname, sizeof(newname), "%s", q_peek(L, 0)->text);
                L->pos++;
            }
        }
    } else {
        /* add column <c> to <t> [as <kind>] [default <v>] */
        q_take(L, "add");
        q_take(L, "column");
        if (q_peek(L, 0)->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a column name: add column age to student"); goto done; }
        if (strlen(q_peek(L, 0)->text) >= sizeof(cname)) { snprintf(err, sizeof(err), "a name can have at most %d characters", (int)sizeof(cname) - 1); goto done; }
        snprintf(cname, sizeof(cname), "%s", q_peek(L, 0)->text);
        L->pos++;
        if (!(q_take(L, "to") || q_take(L, "in")) || q_peek(L, 0)->kind != QT_WORD) { snprintf(err, sizeof(err), "write it like: add column age to student"); goto done; }
        snprintf(tname, sizeof(tname), "%s", q_peek(L, 0)->text);
        L->pos++;
        action = 1;
    }
    if (action == 1 || action == 5) {
        snprintf(col.name, sizeof(col.name), "%s", cname);
        if (!q_name_ok(cname, err, sizeof(err))) goto done;
        if (!q_parse_attrs(L, L->pos, L->n, &col, err, sizeof(err))) goto done;
        L->pos = L->n;
    }
    bool drop_confirmed = action == 2 && q_take(L, "confirmed");
    if (q_peek(L, 0)->kind != QT_END) { snprintf(err, sizeof(err), "I don't understand '%s' here", q_peek(L, 0)->text); goto done; }

    EnlngTable* t = enlngdb_get_table(db, tname);
    if (!t) { q_missing(&R, tname); goto done; }
    if (t->view_sql[0]) { snprintf(err, sizeof(err), "'%s' is a view; change it with 'create or replace view'", t->name); goto done; }

    if (action == 2 && !drop_confirmed && t->col_count > 0) {
        bool has_col = false;
        for (int c = 0; c < t->col_count; c++) has_col = has_col || str_ci_cmp(t->columns[c].name, cname) == 0;
        if (has_col) {
            char what[200], how[300];
            snprintf(what, sizeof(what), "dropping column '%s' takes its value out of every row of '%s'", cname, t->name);
            snprintf(how, sizeof(how), "alter table %s drop column %s confirmed", t->name, cname);
            if (q_mass_refused(print_output, what, how)) { R.err_printed = true; goto done; }
        }
    }
    if (action == 2) {
        for (int i = 0; i < db->table_count; i++) {
            for (int c = 0; c < db->tables[i].col_count; c++) {
                if (strcmp(db->tables[i].columns[c].ref_table, t->name) == 0 && str_ci_cmp(db->tables[i].columns[c].ref_col, cname) == 0) {
                    snprintf(err, sizeof(err), "column '%s' cannot be deleted: %s.%s refers to it", cname, db->tables[i].name, db->tables[i].columns[c].name);
                    goto done;
                }
            }
        }
        *handled_drop = true;
        q_lex_free(L);
        return false;       /* the caller deletes the column the way 'delete column' does */
    }
    if (action == 3) {
        if (!q_name_ok(newname, err, sizeof(err))) goto done;
        if (enlngdb_get_table(db, newname)) { snprintf(err, sizeof(err), "a table called '%s' already exists", newname); goto done; }
        enlngdb_rename_table(db, tname, newname);
        if (print_output) printf("Query OK, table '%s' renamed to '%s'. (0.02 ms)\n\n", tname, newname);
        ok = true;
        goto done;
    }
    if (action == 4) {
        if (q_col_index(t, cname) < 0) { snprintf(err, sizeof(err), "table '%s' has no column '%s'", tname, cname); goto done; }
        if (!q_name_ok(newname, err, sizeof(err))) goto done;
        if (q_col_index(t, newname) >= 0) { snprintf(err, sizeof(err), "table '%s' already has a column called '%s'", tname, newname); goto done; }
        q_jr_heads(-1);
        for (int i = 0; i < db->table_count; i++) {
            for (int c = 0; c < db->tables[i].col_count; c++) {
                if (strcmp(db->tables[i].columns[c].ref_table, t->name) == 0 && str_ci_cmp(db->tables[i].columns[c].ref_col, cname) == 0) {
                    snprintf(db->tables[i].columns[c].ref_col, sizeof(db->tables[i].columns[c].ref_col), "%s", newname);
                }
            }
        }
        enlngdb_rename_column(t, t->columns[q_col_index(t, cname)].name, newname);
        if (print_output) printf("Query OK, column '%s' of '%s' is now called '%s'. (0.02 ms)\n\n", cname, tname, newname);
        ok = true;
        goto done;
    }
    if (action == 1) {
        if (q_col_index(t, cname) >= 0) { snprintf(err, sizeof(err), "Table '%s' already has a column called '%s'", tname, cname); goto done; }
        if (t->col_count >= ENLNGDB_MAX_COLS) { snprintf(err, sizeof(err), "Table '%s' already has %d columns, the most a table can have", tname, ENLNGDB_MAX_COLS); goto done; }
        QSnap snap = q_snap(t);
        EnlngVal def = col.default_text[0] ? parse_val_token(col.default_text) : enlng_null();
        bool good = true;
        if (col.default_text[0]) good = q_coerce(&col, &def, err, sizeof(err));
        if (good && col.not_null && def.type == ENLNG_VAL_NULL && t->row_count > 0) {
            snprintf(err, sizeof(err), "column '%s' is 'not null', so rows that are already there need a value: add 'default <value>'", cname);
            good = false;
        }
        if (good) {
            enlngdb_add_column(t, cname, &def);
            int idx = t->col_count - 1;
            EnlngColumn keep = col;
            t->columns[idx] = keep;
            t->columns[idx].type = ENLNG_VAL_STRING;
            good = q_resolve_reference(db, t, &t->columns[idx], err, sizeof(err));
            if (good && col.check_text[0]) good = q_validate_check(t, col.check_text, err, sizeof(err));
            if (good && col.is_auto) {
                int64_t n = 1;
                for (size_t r = 0; r < t->row_count; r++) { enlng_free_val(&(*enlngdb_row(t, r)).cells[idx]); (*enlngdb_row(t, r)).cells[idx] = enlng_int(n++); }
                t->auto_next[idx] = n;
            }
            for (size_t r = 0; r < t->row_count && good; r++) good = q_check_row(&R, t, (*enlngdb_row(t, r)).cells, (int)r, err, sizeof(err));
            if (!good) {
                q_snap_restore(t, &snap);
                t->col_count--;
                memset(&t->columns[t->col_count], 0, sizeof(EnlngColumn));
                for (size_t r = 0; r < t->row_count; r++) {
                    if ((*enlngdb_row(t, r)).cell_count > t->col_count) { enlng_free_val(&(*enlngdb_row(t, r)).cells[t->col_count]); (*enlngdb_row(t, r)).cell_count = t->col_count; }
                }
            }
        }
        q_snap_drop(&snap);
        enlng_free_val(&def);
        if (!good) goto done;
        if (print_output) printf("Query OK, column '%s' added to table '%s'. (0.02 ms)\n\n", cname, tname);
        ok = true;
        goto done;
    }
    if (action == 5) {
        int ci = q_col_index(t, cname);
        if (ci < 0) { snprintf(err, sizeof(err), "table '%s' has no column '%s'", tname, cname); goto done; }
        EnlngColumn old = t->columns[ci];
        q_jr_whole(t);
        QSnap snap = q_snap(t);
        t->columns[ci] = col;
        snprintf(t->columns[ci].name, sizeof(t->columns[ci].name), "%s", old.name);
        t->columns[ci].type = ENLNG_VAL_STRING;
        bool good = q_resolve_reference(db, t, &t->columns[ci], err, sizeof(err));
        if (good && col.check_text[0]) good = q_validate_check(t, col.check_text, err, sizeof(err));
        q_normalize_rows(t);
        for (size_t r = 0; r < t->row_count && good; r++) good = q_coerce(&t->columns[ci], &(*enlngdb_row(t, r)).cells[ci], err, sizeof(err));
        for (size_t r = 0; r < t->row_count && good; r++) good = q_check_row(&R, t, (*enlngdb_row(t, r)).cells, (int)r, err, sizeof(err));
        if (!good) {
            q_snap_restore(t, &snap);
            t->columns[ci] = old;
        }
        q_snap_drop(&snap);
        if (!good) { snprintf(err + strlen(err), sizeof(err) - strlen(err), "; the column was not changed"); goto done; }
        if (print_output) printf("Query OK, column '%s' of '%s' is now %s. (0.02 ms)\n\n", cname, tname, q_kind_name(t->columns[ci].kind));
        ok = true;
    }
done:
    if (!ok && !*handled_drop && !R.err_printed) q_print_error(print_output, err[0] ? err : (R.err[0] ? R.err : L->err), "");
    q_lex_free(L);
    return ok;
}

/* create [unique] index [name] on T (a, b) */
static bool q_create_index(EnlngDatabase* db, const char* stmt, bool print_output) {
    QLex* L = (QLex*)malloc(sizeof(QLex));
    q_lex(L, stmt);
    char err[300] = "";
    bool ok = false;
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    R.print = print_output;
    EnlngIndex ix;
    memset(&ix, 0, sizeof(ix));
    q_take(L, "create");
    ix.is_unique = q_take(L, "unique");
    q_take(L, "index");
    if (q_peek(L, 0)->kind == QT_WORD && !q_is(L, 0, "on")) {
        snprintf(ix.name, sizeof(ix.name), "%s", q_peek(L, 0)->text);
        L->pos++;
    }
    if (!q_take(L, "on")) { snprintf(err, sizeof(err), "write it like: create index on student (name)"); goto done; }
    if (q_peek(L, 0)->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a table name after 'on'"); goto done; }
    EnlngTable* t = enlngdb_get_table(db, q_peek(L, 0)->text);
    if (!t) { q_missing(&R, q_peek(L, 0)->text); goto done; }
    L->pos++;
    if (t->view_sql[0]) { snprintf(err, sizeof(err), "'%s' is a view, and a view cannot have an index", t->name); goto done; }
    if (!q_take(L, "(")) { snprintf(err, sizeof(err), "name the columns in brackets: create index on %s (name)", t->name); goto done; }
    for (;;) {
        QTok* c = q_peek(L, 0);
        if (c->kind != QT_WORD) { snprintf(err, sizeof(err), "expected a column name"); goto done; }
        int ci = q_col_index(t, c->text);
        if (ci < 0) { snprintf(err, sizeof(err), "table '%s' has no column '%s'", t->name, c->text); goto done; }
        if (ix.col_count >= 4) { snprintf(err, sizeof(err), "an index can cover at most 4 columns"); goto done; }
        snprintf(ix.cols[ix.col_count++], sizeof(ix.cols[0]), "%s", t->columns[ci].name);
        L->pos++;
        if (!q_take(L, ",")) break;
    }
    if (!q_take(L, ")")) { snprintf(err, sizeof(err), "the column list has no ')'"); goto done; }
    if (q_peek(L, 0)->kind != QT_END) { snprintf(err, sizeof(err), "I don't understand '%s' here", q_peek(L, 0)->text); goto done; }
    if (!ix.name[0]) {
        snprintf(ix.name, sizeof(ix.name), "%s_%s_idx", t->name, ix.cols[0]);
    }
    for (int i = 0; i < db->table_count; i++) {
        for (int k = 0; k < db->tables[i].index_count; k++) {
            if (str_ci_cmp(db->tables[i].indexes[k].name, ix.name) == 0) { snprintf(err, sizeof(err), "an index called '%s' already exists", ix.name); goto done; }
        }
    }
    if (t->index_count >= ENLNGDB_MAX_INDEXES) { snprintf(err, sizeof(err), "a table can have at most %d indexes", ENLNGDB_MAX_INDEXES); goto done; }
    if (ix.is_unique) {
        /* the rows that are there must already be different */
        for (size_t a = 0; a < t->row_count; a++) {
            for (size_t b = a + 1; b < t->row_count; b++) {
                bool same = true, any_null = false;
                for (int k = 0; k < ix.col_count && same; k++) {
                    int c = q_col_index(t, ix.cols[k]);
                    if ((*enlngdb_row(t, a)).cells[c].type == ENLNG_VAL_NULL) any_null = true;
                    same = enlng_compare_vals(&(*enlngdb_row(t, a)).cells[c], &(*enlngdb_row(t, b)).cells[c]) == 0;
                }
                if (same && !any_null) { snprintf(err, sizeof(err), "a unique index cannot be made: rows %lu and %lu of '%s' have the same value", (unsigned long)a + 1, (unsigned long)b + 1, t->name); goto done; }
            }
        }
    }
    q_jr_meta(t);
    t->indexes[t->index_count++] = ix;
    t->version++;
    if (print_output) {
        printf("Query OK, %sindex '%s' made on %s (", ix.is_unique ? "unique " : "", ix.name, t->name);
        for (int k = 0; k < ix.col_count; k++) printf("%s%s", k ? ", " : "", ix.cols[k]);
        printf("). (0.02 ms)\n");
        if (!ix.is_unique) printf("       Note: EnlngDB makes a lookup index by itself when a query needs one, so this index is only a record.\n");
        printf("\n");
    }
    ok = true;
done:
    if (!ok && !R.err_printed) q_print_error(print_output, err[0] ? err : L->err, "");
    q_lex_free(L);
    return ok;
}

/* create [or replace] view V as <query> */
static bool q_create_view(EnlngDatabase* db, const char* stmt, bool print_output) {
    char err[300] = "";
    bool ok = false;
    const char* p = stmt + 6;               /* after "create " */
    while (isspace((unsigned char)*p)) p++;
    bool replace = false;
    if (str_starts_with_ci(p, "or replace ")) { replace = true; p += 11; }
    while (isspace((unsigned char)*p)) p++;
    p += 4;                                  /* "view" */
    while (isspace((unsigned char)*p)) p++;
    char name[64] = {0};
    size_t k = 0;
    while (*p && !isspace((unsigned char)*p) && k < sizeof(name) - 1) name[k++] = *p++;
    while (isspace((unsigned char)*p)) p++;
    if (!name[0]) { snprintf(err, sizeof(err), "expected a view name: create view top_students as find ..."); goto done; }
    if (!str_starts_with_ci(p, "as ") ) { snprintf(err, sizeof(err), "write it like: create view %s as find name from student where marks is at least 80", name); goto done; }
    p += 3;
    while (isspace((unsigned char)*p)) p++;
    if (strlen(p) >= sizeof(((EnlngTable*)0)->view_sql)) { snprintf(err, sizeof(err), "the query of a view can be at most %d characters", (int)sizeof(((EnlngTable*)0)->view_sql) - 1); goto done; }
    if (!q_name_ok(name, err, sizeof(err))) goto done;
    EnlngTable* existing = enlngdb_get_table(db, name);
    if (existing && !(replace && existing->view_sql[0])) {
        snprintf(err, sizeof(err), existing->view_sql[0] ? "a view called '%s' already exists; use 'create or replace view' to change it" : "a table called '%s' already exists", name);
        goto done;
    }
    /* run it once, so a wrong view is found now and not later */
    {
        QRun R;
        memset(&R, 0, sizeof(R));
        R.db = db;
        R.print = false;
        QSet* res = qs_new();
        char keep[1024] = "";
        if (existing) { snprintf(keep, sizeof(keep), "%s", existing->view_sql); existing->view_sql[0] = '\0'; }
        bool good = q_exec_text(&R, p, NULL, res);
        if (existing) snprintf(existing->view_sql, sizeof(existing->view_sql), "%s", keep);
        q_set_free(res);
        if (!good) { snprintf(err, sizeof(err), "the query of the view does not work: %s", R.err); goto done; }
    }
    if (!existing) {
        if (db->table_count >= ENLNGDB_MAX_TABLES) { snprintf(err, sizeof(err), "the database already has the most tables it can hold (%d)", ENLNGDB_MAX_TABLES); goto done; }
        existing = enlngdb_create_table(db, name, NULL, 0);
    }
    snprintf(existing->view_sql, sizeof(existing->view_sql), "%s", p);
    existing->version++;
    if (print_output) printf("Query OK, view '%s' %s. (0.02 ms)\n\n", name, replace ? "saved" : "created");
    ok = true;
done:
    if (!ok) q_print_error(print_output, err, "");
    return ok;
}

/* a result made of text only, shown as a table */
static void q_show_text_table(const char** heads, int nheads, char cells[][6][130], int nrows) {
    QSet* O = qs_new();
    O->ncols = nheads;
    for (int c = 0; c < nheads; c++) snprintf(O->names[c], sizeof(O->names[0]), "%s", heads[c]);
    for (int r = 0; r < nrows; r++) {
        EnlngVal* row = q_row_new(nheads);
        for (int c = 0; c < nheads; c++) row[c] = enlng_str(cells[r][c]);
        q_set_add(O, row);
    }
    q_show_set(O, 0.01, true);
    q_set_free(O);
}

/* describe T / show columns from T */
static bool q_describe(EnlngDatabase* db, const char* name, bool print_output) {
    EnlngTable* t = enlngdb_get_table(db, name);
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    R.print = print_output;
    if (!t) { q_missing(&R, name); return false; }
    if (!print_output) return true;
    static char cells[ENLNGDB_MAX_COLS + 1][6][130];
    int n = 0;
    if (t->view_sql[0]) {
        QSet* res = qs_new();
        bool ok = q_exec_text(&R, t->view_sql, NULL, res);
        if (!ok) { q_print_error(print_output, R.err, ""); q_set_free(res); return false; }
        for (int c = 0; c < res->ncols && n < ENLNGDB_MAX_COLS; c++, n++) {
            q_title_name(res->names[c], cells[n][0], sizeof(cells[0][0]));
            snprintf(cells[n][1], 130, "(view)");
            cells[n][2][0] = cells[n][3][0] = cells[n][4][0] = cells[n][5][0] = '\0';
        }
        q_set_free(res);
    } else {
        int keys[4];
        int nk = q_key_cols(t, keys);
        for (int c = 0; c < t->col_count; c++, n++) {
            const EnlngColumn* col = &t->columns[c];
            snprintf(cells[n][0], 130, "%s", col->name);
            snprintf(cells[n][1], 130, "%s", q_kind_name(col->kind));
            snprintf(cells[n][2], 130, "%s", col->not_null ? "no" : "yes");
            bool is_key = false;
            for (int k = 0; k < nk; k++) if (keys[k] == c) is_key = true;
            const char* key = is_key ? (q_has_declared_key(t) ? "primary" : "id") : (col->is_unique ? "unique" : "");
            snprintf(cells[n][3], 130, "%s", key);
            snprintf(cells[n][4], 130, "%s", col->default_text);
            cells[n][5][0] = '\0';
            size_t k = 0;
            if (col->is_auto) k += (size_t)snprintf(cells[n][5] + k, 130 - k, "auto_increment ");
            if (col->ref_table[0]) k += (size_t)snprintf(cells[n][5] + k, 130 - k, "refers to %s.%s%s%s ", col->ref_table, col->ref_col,
                                                         col->on_delete == 1 ? " (on delete cascade)" : col->on_delete == 2 ? " (on delete set null)" : "",
                                                         col->on_update == 1 ? " (on update cascade)" : col->on_update == 2 ? " (on update set null)" : "");
            if (col->check_text[0]) k += (size_t)snprintf(cells[n][5] + k, 130 - k, "check (%s)", col->check_text);
        }
    }
    const char* heads[] = {"Column", "Type", "Null", "Key", "Default", "Notes"};
    q_show_text_table(heads, 6, cells, n);
    return true;
}

static bool q_show_indexes(EnlngDatabase* db, const char* only, bool print_output) {
    if (!print_output) return true;
    int cap = db->table_count * (ENLNGDB_MAX_INDEXES + 1) + 1;
    char (*cells)[6][130] = (char (*)[6][130])calloc((size_t)cap, sizeof(*cells));
    if (!cells) return false;
    int n = 0;
    for (int i = 0; i < db->table_count && n < cap - ENLNGDB_MAX_INDEXES - 1; i++) {
        EnlngTable* t = &db->tables[i];
        if (t->view_sql[0] || (only && only[0] && strcmp(only, t->name) != 0)) continue;
        int keys[4];
        int nk = q_key_cols(t, keys);
        if (nk > 0) {
            snprintf(cells[n][0], 130, "%s", t->name);
            snprintf(cells[n][1], 130, "%s", q_has_declared_key(t) ? "(primary key)" : "(id)");
            cells[n][2][0] = '\0';
            for (int k = 0; k < nk; k++) { size_t l = strlen(cells[n][2]); snprintf(cells[n][2] + l, 130 - l, "%s%s", k ? ", " : "", t->columns[keys[k]].name); }
            snprintf(cells[n][3], 130, "yes");
            n++;
        }
        for (int k = 0; k < t->index_count; k++) {
            snprintf(cells[n][0], 130, "%s", t->name);
            snprintf(cells[n][1], 130, "%s", t->indexes[k].name);
            cells[n][2][0] = '\0';
            for (int j = 0; j < t->indexes[k].col_count; j++) { size_t l = strlen(cells[n][2]); snprintf(cells[n][2] + l, 130 - l, "%s%s", j ? ", " : "", t->indexes[k].cols[j]); }
            snprintf(cells[n][3], 130, "%s", t->indexes[k].is_unique ? "yes" : "no");
            n++;
        }
    }
    const char* heads[] = {"Table", "Index", "Columns", "Unique"};
    if (n == 0) printf("No indexes.\n\n");
    else q_show_text_table(heads, 4, cells, n);
    free(cells);
    return true;
}

static bool q_show_views(EnlngDatabase* db, bool print_output) {
    if (!print_output) return true;
    char (*cells)[6][130] = (char (*)[6][130])calloc((size_t)db->table_count + 1, sizeof(*cells));
    if (!cells) return false;
    int n = 0;
    for (int i = 0; i < db->table_count; i++) {
        if (!db->tables[i].view_sql[0]) continue;
        snprintf(cells[n][0], 130, "%s", db->tables[i].name);
        snprintf(cells[n][1], 130, "%.120s", db->tables[i].view_sql);
        n++;
    }
    const char* heads[] = {"View", "Query"};
    if (n == 0) printf("No views.\n\n");
    else q_show_text_table(heads, 2, cells, n);
    free(cells);
    return true;
}

/* ---- Database files ---- */

static bool q_db_file_exists(const char* name, char* path, size_t n) {
    snprintf(path, n, "%s.edb", name);
    FILE* f = fopen(path, "rb");
    if (!f) {
        snprintf(path, n, "tests/%s.edb", name);
        f = fopen(path, "rb");
    }
    if (f) fclose(f);
    return f != NULL;
}

/* ---- CSV files: import "f.csv" into t, export t to "f.csv", export find ... to "f.csv" ---- */

/* the next field of a CSV record; *p moves past it and its comma. Returns false at the end of the record. */
typedef struct {
    char* text;
    bool quoted;
} QCsvField;

static bool q_csv_record(const char** pp, QCsvField* fields, int max, int* nf, bool* too_many) {
    const char* p = *pp;
    *nf = 0;
    *too_many = false;
    if (!*p) return false;
    for (;;) {
        size_t cap = 32, k = 0;
        char* buf = (char*)malloc(cap);
        bool quoted = false;
        if (*p == '"') {
            quoted = true;
            p++;
            for (;;) {
                if (!*p) break;
                if (*p == '"') {
                    if (p[1] == '"') { p++; } else { p++; break; }
                }
                if (k + 2 > cap) { cap *= 2; buf = (char*)realloc(buf, cap); }
                buf[k++] = *p++;
            }
            while (*p && *p != ',' && *p != '\n' && *p != '\r') p++;
        } else {
            while (*p && *p != ',' && *p != '\n' && *p != '\r') {
                if (k + 2 > cap) { cap *= 2; buf = (char*)realloc(buf, cap); }
                buf[k++] = *p++;
            }
        }
        buf[k] = '\0';
        if (*nf < max) { fields[*nf].text = buf; fields[*nf].quoted = quoted; (*nf)++; }
        else { free(buf); *too_many = true; }
        if (*p == ',') { p++; continue; }
        if (*p == '\r') p++;
        if (*p == '\n') p++;
        break;
    }
    *pp = p;
    return true;
}

static void q_csv_free_fields(QCsvField* f, int n) {
    for (int i = 0; i < n; i++) free(f[i].text);
}

/* a CSV field as a value: empty is null; a number, true or false when it is written as one; text otherwise.
   A quoted field is always text, and a typed column turns it into its type. */
static EnlngVal q_csv_value(const QCsvField* f) {
    if (f->quoted) return enlng_str(f->text);
    char* t = trim(f->text);
    if (!*t) return enlng_null();
    if (strcmp(t, "true") == 0) return enlng_bool(true);
    if (strcmp(t, "false") == 0) return enlng_bool(false);
    char* end = NULL;
    long long iv = strtoll(t, &end, 10);
    if (end && *end == '\0') return enlng_int(iv);
    double dv = strtod(t, &end);
    if (end && *end == '\0') return enlng_double(dv);
    return enlng_str(t);
}

static char* q_read_file(const char* path, size_t* len) {
    FILE* f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0) { fclose(f); return NULL; }
    char* buf = (char*)malloc((size_t)sz + 1);
    if (!buf) { fclose(f); return NULL; }
    size_t got = fread(buf, 1, (size_t)sz, f);
    fclose(f);
    buf[got] = '\0';
    if (len) *len = got;
    return buf;
}

/* "file name" after the word: the path between quotes */
static bool q_quoted_path(const char* p, char* out, size_t n, const char** after) {
    while (isspace((unsigned char)*p)) p++;
    if (*p != '"' && *p != '\'') return false;
    char q = *p++;
    const char* end = strchr(p, q);
    if (!end || (size_t)(end - p) >= n || end == p) return false;
    memcpy(out, p, (size_t)(end - p));
    out[end - p] = '\0';
    if (after) *after = end + 1;
    return true;
}

static bool q_import_csv(EnlngDatabase* db, const char* stmt, bool print_output) {
    char path[512], tname[64], err[400] = "";
    const char* rest = NULL;
    if (!q_quoted_path(stmt + 7, path, sizeof(path), &rest)) {
        q_print_error(print_output, "write the file name in quotes: import \"students.csv\" into student", "");
        return false;
    }
    while (isspace((unsigned char)*rest)) rest++;
    if (!str_starts_with_ci(rest, "into ")) {
        q_print_error(print_output, "after the file name write 'into <table>': import \"students.csv\" into student", "");
        return false;
    }
    rest += 5;
    while (isspace((unsigned char)*rest)) rest++;
    size_t tl = 0;
    while (rest[tl] && !isspace((unsigned char)rest[tl])) tl++;
    if (tl == 0 || tl >= sizeof(tname)) { q_print_error(print_output, "expected a table name (at most 63 characters) after 'into'", ""); return false; }
    memcpy(tname, rest, tl);
    tname[tl] = '\0';
    const char* tail = rest + tl;
    while (isspace((unsigned char)*tail)) tail++;
    bool confirmed = false;
    if (str_ci_cmp(tail, "confirmed") == 0) { confirmed = true; tail += 9; }
    if (*tail) { snprintf(err, sizeof(err), "I don't understand '%s' after the table name", tail); q_print_error(print_output, err, ""); return false; }

    size_t flen = 0;
    char* text = q_read_file(path, &flen);
    if (!text) { snprintf(err, sizeof(err), "the file '%s' could not be opened", path); q_print_error(print_output, err, "Nothing was imported."); return false; }
    const char* p = text;
    if ((unsigned char)p[0] == 0xEF && (unsigned char)p[1] == 0xBB && (unsigned char)p[2] == 0xBF) p += 3;

    QCsvField head[ENLNGDB_MAX_COLS + 1];
    int nh = 0;
    bool many = false;
    bool ok = true;
    int map[ENLNGDB_MAX_COLS];
    long line_no = 1;
    if (!q_csv_record(&p, head, ENLNGDB_MAX_COLS, &nh, &many) || nh == 0 || (nh == 1 && !head[0].text[0])) {
        snprintf(err, sizeof(err), "the file '%s' is empty; its first line must name the columns", path);
        ok = false;
    } else if (many) {
        snprintf(err, sizeof(err), "the first line names more than %d columns, the most a table can have", ENLNGDB_MAX_COLS);
        ok = false;
    }
    for (int i = 0; ok && i < nh; i++) {
        char* nm = trim(head[i].text);
        for (char* c = nm; *c; c++) if (*c == ' ') *c = ENLNGDB_NAME_SPACE;     /* "order date": a name with a space */
        if (!*nm) { snprintf(err, sizeof(err), "column %d of the first line has no name", i + 1); ok = false; break; }
        if (strlen(nm) >= ENLNGDB_MAX_NAME) { snprintf(err, sizeof(err), "the column name '%.40s...' is longer than %d characters", nm, ENLNGDB_MAX_NAME - 1); ok = false; break; }
        for (int j = 0; j < i; j++) if (str_ci_cmp(trim(head[j].text), nm) == 0) { snprintf(err, sizeof(err), "two columns of the first line are called '%s'", nm); ok = false; }
    }
    EnlngTable* tbl = ok ? enlngdb_get_table(db, tname) : NULL;
    bool made = false;
    if (ok && tbl && tbl->view_sql[0]) { snprintf(err, sizeof(err), "'%s' is a view, and rows cannot be imported into a view", tname); ok = false; }
    if (ok && !tbl) {
        EnlngColumn* cols = (EnlngColumn*)calloc((size_t)nh, sizeof(EnlngColumn));
        for (int i = 0; i < nh; i++) { snprintf(cols[i].name, sizeof(cols[i].name), "%s", trim(head[i].text)); cols[i].type = ENLNG_VAL_STRING; }
        tbl = enlngdb_create_table(db, tname, cols, nh);
        free(cols);
        if (!tbl) { snprintf(err, sizeof(err), "the database already has the most tables it can hold"); ok = false; }
        made = tbl != NULL;
    }
    for (int i = 0; ok && i < nh; i++) {
        map[i] = q_col_index(tbl, trim(head[i].text));
        if (map[i] < 0) {
            size_t k = (size_t)snprintf(err, sizeof(err), "the file has a column '%s' that table '%s' does not have. Its columns are:", trim(head[i].text), tname);
            for (int c = 0; c < tbl->col_count && k < sizeof(err); c++) k += (size_t)snprintf(err + k, sizeof(err) - k, " %s", tbl->columns[c].name);
            ok = false;
        }
    }
    q_csv_free_fields(head, nh);

    /* all rows or none: the database is kept as it was, and put back if a row is refused */
    bool own_txn = false;
    bool by_journal = false;
    size_t journal_mark = 0;
    if (ok && !db->txn) {
        if (q_jr && !q_jr->broken && q_jr->db == db) {
            by_journal = true;
            journal_mark = q_jr->n;
        } else {
            if (!enlngdb_begin(db)) { snprintf(err, sizeof(err), "out of memory"); ok = false; }
            else own_txn = true;
            if (ok) tbl = enlngdb_get_table(db, tname);
        }
    }
    long total = 0;
    int replaced_total = 0;
    enum { BATCH = 1024 };
    QInRow* batch = ok ? (QInRow*)malloc(sizeof(QInRow) * BATCH) : NULL;
    long batch_line[BATCH];
    long phys = 1;                  /* the line of the file where the next row starts */
    for (const char* x = text; x < p; x++) if (*x == '\n') phys++;
    if (ok && !batch) { snprintf(err, sizeof(err), "out of memory"); ok = false; }
    int nb = 0;
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    /* one set of lookup indexes for the whole file (each batch adds to them), not one per batch */
    bool own_sidx = ok && !q_sidx.on;
    if (own_sidx) q_sidx_start();
    EnlngTable* was_whole = q_rows_whole;
    if (ok) { q_normalize_rows(tbl); q_rows_whole = tbl; }
    while (ok) {
        QCsvField f[ENLNGDB_MAX_COLS + 1];
        int nf = 0;
        const char* rec_start = p;
        long rec_line = phys;
        bool more = q_csv_record(&p, f, ENLNGDB_MAX_COLS, &nf, &many);
        for (const char* x = rec_start; x < p; x++) if (*x == '\n') phys++;
        if (more) {
            line_no = rec_line;
            bool blank = nf == 1 && !f[0].quoted && !trim(f[0].text)[0];
            if (blank) { q_csv_free_fields(f, nf); continue; }
            if (many || nf != nh) {
                snprintf(err, sizeof(err), "line %ld of '%s' has %s%d values, and the first line names %d columns", line_no, path, many ? "more than " : "", nf, nh);
                q_csv_free_fields(f, nf);
                ok = false;
                break;
            }
            q_inrow_init(&batch[nb]);
            batch_line[nb] = rec_line;
            for (int i = 0; i < nf; i++) { batch[nb].v[map[i]] = q_csv_value(&f[i]); batch[nb].given[map[i]] = true; }
            q_csv_free_fields(f, nf);
            nb++;
        }
        if (nb == BATCH || (!more && nb > 0)) {
            int replaced = 0;
            char note[96], rerr[300] = "";
            q_insert_failed_row = -1;
            bool good = q_insert_rows(&R, tbl, batch, nb, &replaced, note, sizeof(note), rerr, sizeof(rerr));
            for (int i = 0; i < nb; i++) q_inrow_free(&batch[i]);
            if (!good) {
                long bad_line = q_insert_failed_row >= 0 && q_insert_failed_row < nb ? batch_line[q_insert_failed_row] : line_no;
                snprintf(err, sizeof(err), "line %ld of '%s' was refused: %s", bad_line, path, rerr);
                ok = false;
                break;
            }
            total += nb;
            replaced_total += replaced;
            nb = 0;
        }
        if (!more) break;
    }
    bool mass_refused = false;
    if (ok && replaced_total > 0 && !confirmed && !q_in_preview) {
        /* rows of the file would write over rows already in the table: taken back, and asked */
        ok = false;
        mass_refused = true;
    }
    if (own_sidx) q_sidx_end();
    q_rows_whole = was_whole;
    if (!ok) for (int i = 0; i < nb; i++) q_inrow_free(&batch[i]);
    free(batch);
    free(text);
    if (own_txn) {
        if (ok) enlngdb_commit(db);
        else enlngdb_rollback(db);
    } else if (!ok && by_journal) {
        q_jr_unwind(q_jr, db, journal_mark, true, true);
        if (made) enlngdb_drop_table(db, tname, true);
    } else if (!ok && made) {
        /* inside the user's own transaction: only this import's new table is taken away; 'rollback' undoes the rest */
        enlngdb_drop_table(db, tname, true);
    }
    if (mass_refused) {
        char what[300], how[600];
        snprintf(what, sizeof(what), "%d row(s) of '%s' have the key of a row already in '%s', and would write over it", replaced_total, path, tname);
        snprintf(how, sizeof(how), "import \"%s\" into %s confirmed", path, tname);
        q_mass_refused(print_output, what, how);
        snprintf(q_last_error, sizeof(q_last_error), "%s", what);
        return false;
    }
    if (!ok) {
        q_print_error(print_output, err, db->txn && !own_txn ? "Rows imported before this one are still there; 'rollback' undoes them." : "Nothing was imported.");
        return false;
    }
    if (print_output) {
        if (replaced_total) printf("Query OK, %ld rows imported into '%s' from '%s', %d of them replaced a row with the same key. (0.04 ms)\n\n", total, tname, path, replaced_total);
        else printf("Query OK, %ld rows imported into '%s' from '%s'%s. (0.04 ms)\n\n", total, tname, path, made ? " (a new table)" : "");
    }
    return true;
}

static void q_csv_write_value(FILE* f, const EnlngVal* v) {
    if (v->type == ENLNG_VAL_NULL) return;
    if (v->type == ENLNG_VAL_DOUBLE) { fprintf(f, "%.15g", v->double_val); return; }
    if (v->type != ENLNG_VAL_STRING) {
        char buf[64];
        q_val_text(v, buf, sizeof(buf));
        fputs(buf, f);
        return;
    }
    const char* t = v->str_val ? v->str_val : "";
    /* text that would read back as something else is quoted: commas, quotes, line ends, spaces at the ends,
       and text that looks like a number, true, false or nothing */
    bool q = !*t || strpbrk(t, ",\"\r\n") != NULL || isspace((unsigned char)t[0]) || isspace((unsigned char)t[strlen(t) - 1]);
    if (!q) {
        QCsvField probe = { (char*)t, false };
        char* copy = strdup(t);
        probe.text = copy;
        EnlngVal back = q_csv_value(&probe);
        q = back.type != ENLNG_VAL_STRING;
        enlng_free_val(&back);
        free(copy);
    }
    if (!q) { fputs(t, f); return; }
    fputc('"', f);
    for (; *t; t++) { if (*t == '"') fputc('"', f); fputc(*t, f); }
    fputc('"', f);
}

/* does the text start with a query word (find, select, with ...)? */
static bool q_starts_query_word(const char* w) {
    const char* words[] = {"find ", "select ", "fetch ", "get ", "with ", "show all "};
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) if (str_starts_with_ci(w, words[i])) return true;
    return false;
}

static bool q_export_csv(EnlngDatabase* db, const char* stmt, bool print_output) {
    char err[400] = "";
    const char* body = stmt + 7;
    while (isspace((unsigned char)*body)) body++;
    /* the file name is the last quoted text, after the last ' to ' */
    const char* to = NULL;
    for (const char* x = body; (x = strstr(x, " to ")) != NULL; x++) to = x;
    char path[512];
    const char* after = NULL;
    if (!to || !q_quoted_path(to + 4, path, sizeof(path), &after)) {
        q_print_error(print_output, "write: export student to \"students.csv\"  or  export find name from student to \"names.csv\"", "");
        return false;
    }
    while (*after && isspace((unsigned char)*after)) after++;
    if (*after) { snprintf(err, sizeof(err), "I don't understand '%s' after the file name", after); q_print_error(print_output, err, ""); return false; }
    size_t ql = (size_t)(to - body);
    char* what = (char*)malloc(ql + 32);
    memcpy(what, body, ql);
    what[ql] = '\0';
    char* w = trim(what);
    bool is_query = q_starts_query_word(w);
    char* sql = (char*)malloc(strlen(w) + 32);
    if (is_query) strcpy(sql, w);
    else {
        if (!enlngdb_get_table(db, w)) {
            snprintf(err, sizeof(err), "there is no table called '%s'", w);
            free(what); free(sql);
            q_print_error(print_output, err, "Nothing was written.");
            return false;
        }
        snprintf(sql, strlen(w) + 32, "find * from %s", w);
    }
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    QSet* out = qs_new();
    bool ok = q_exec_text(&R, sql, NULL, out);
    if (!ok) snprintf(err, sizeof(err), "%s", R.err[0] ? R.err : "the query could not be run");
    FILE* f = NULL;
    char tmp_path[530];
    if (ok) {
        snprintf(tmp_path, sizeof(tmp_path), "%s.tmp", path);
        f = fopen(tmp_path, "wb");
        if (!f) { snprintf(err, sizeof(err), "the file '%s' could not be written", path); ok = false; }
    }
    if (ok) {
        for (int c = 0; c < out->ncols; c++) {
            EnlngVal title = enlng_str(is_query ? out->names[c] : q_short(out->names[c]));
            for (char* ch = title.str_val; ch && *ch; ch++) if (*ch == ENLNGDB_NAME_SPACE) *ch = ' ';
            if (c) fputc(',', f);
            q_csv_write_value(f, &title);
            enlng_free_val(&title);
        }
        fputs("\r\n", f);
        for (size_t r = 0; r < out->nrows; r++) {
            for (int c = 0; c < out->ncols; c++) {
                if (c) fputc(',', f);
                q_csv_write_value(f, &out->rows[r][c]);
            }
            fputs("\r\n", f);
        }
        bool wrote = fflush(f) == 0 && ferror(f) == 0;
        if (fclose(f) != 0) wrote = false;
        if (wrote) wrote = enlngdb_replace_file(tmp_path, path);     /* never a moment without the old file */
        if (!wrote) { remove(tmp_path); snprintf(err, sizeof(err), "the file '%s' could not be written", path); ok = false; }
    }
    size_t n = out->nrows;
    q_set_free(out);
    free(what);
    free(sql);
    if (!ok) { q_print_error(print_output, err, "Nothing was written."); return false; }
    if (print_output) printf("Query OK, %zu rows written to '%s'. (0.04 ms)\n\n", n, path);
    return true;
}

/* Leave the open database for another one: its tables are saved to its own file first (nothing is
   written for an empty database that has no file), then the memory is cleared for the next one. */
/* Did a statement since the database was opened (or last saved) change anything? A script that only reads
 * does not write the file again at the end. A statement counts as a change unless it starts with a word that
 * only reads; when in doubt it is a change (the cost is only a save). */
static bool q_changed = true;
static bool q_just_opened = false;  /* the statement running opened a file (its kept indexes are good after it) */
static int q_lock_reason = 0;       /* why the open database is locked: 1 or 2 encrypted, 3 its log is damaged */

static bool q_reads_only(const char* st) {
    static const char* words[] = {"find", "select", "fetch", "get", "show", "count", "describe", "explain", "export", "preview", "backup"};
    while (isspace((unsigned char)*st)) st++;
    if (str_starts_with_ci(st, "set time zone ") || str_starts_with_ci(st, "set timezone ")) return true;
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        size_t n = strlen(words[i]);
        if (str_starts_with_ci(st, words[i]) && (!st[n] || isspace((unsigned char)st[n]) || st[n] == ';' || st[n] == '(')) return true;
    }
    return false;
}

/* the file of this name exists */
static bool q_file_there(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}

static const char* q_find_word(const char* s, const char* w);

/* the password of a statement: ... with password "secret" (NULL when there is none); *bad when it is not in quotes */
static char* q_password_part(const char* stmt, bool* bad) {
    *bad = false;
    const char* w = q_find_word(stmt, "password");
    if (!w) return NULL;
    const char* p = w + 8;
    while (isspace((unsigned char)*p)) p++;
    if (*p != '"' && *p != '\'') { *bad = true; return NULL; }
    char q = *p++;
    const char* e = strchr(p, q);
    if (!e) { *bad = true; return NULL; }
    char* out = (char*)malloc((size_t)(e - p) + 1);
    memcpy(out, p, (size_t)(e - p));
    out[e - p] = '\0';
    return out;
}

static void q_wipe(char* s) {
    if (!s) return;
    volatile char* v = s;
    while (*v) *v++ = 0;
    free(s);
}

/* opens the file of the database 'use' moved to (when there is one): an encrypted file needs the password of the
   statement or of ENLNGDB_DB_PASSWORD. False, with the reason printed, when it cannot be opened; then the database
   is locked: nothing runs on it and its file is never written. */
static bool q_open_file(EnlngDatabase* db, const char* path, bool there, const char* stmt, bool print_output) {
    db->encrypted = false;
    db->locked = false;
    memset(db->file_key, 0, sizeof(db->file_key));
    bool bad = false;
    char* pw = q_password_part(stmt, &bad);
    if (bad) { q_print_error(print_output, "write the password in quotes: use database shop with password \"...\"", ""); return false; }
    if (!there) { q_wipe(pw); return true; }
    const char* env = getenv("ENLNGDB_DB_PASSWORD");
    enlngdb_open_password = pw ? pw : (env && *env ? env : NULL);
    bool ok = enlngdb_load(db, path);
    enlngdb_open_password = NULL;
    q_wipe(pw);
    if (ok) q_just_opened = true;
    if (!ok && enlngdb_load_error) {
        db->locked = true;
        q_lock_reason = enlngdb_load_error;
        char e2[300];
        char hint[300];
        if (enlngdb_load_error == 4 && enlngdb_load_newer[0]) {
            snprintf(e2, sizeof(e2), "the file %s was written by a newer version of enlngdb (%s), so database '%s' was not opened", path, enlngdb_load_newer, db->name);
            snprintf(hint, sizeof(hint), "Update enlngdb to open it (see enlangg.site/install.html). The file is left as it is, and nothing is written.");
        } else if (enlngdb_load_error == 4) {
            snprintf(e2, sizeof(e2), "the file %s is not a database this program can read (it is cut, damaged, or something else), so database '%s' was not opened", path, db->name);
            snprintf(hint, sizeof(hint), "The file is left as it is: nothing runs on this database, and nothing is written. Put back a copy from before, or move the file away to start an empty database of this name.");
        } else if (enlngdb_load_error == 3) {
            snprintf(e2, sizeof(e2), "the log of changes of database '%s' (%s-wal) is damaged, so the database was not opened", db->name, path);
            snprintf(hint, sizeof(hint), "The file and the log are left as they are. Without the log (move it away) the database is as it was at its last full save, and the changes in the log are lost.");
        } else {
            if (enlngdb_load_error == 1) snprintf(e2, sizeof(e2), "the database '%s' is encrypted, and no password was given", db->name);
            else snprintf(e2, sizeof(e2), "the password of database '%s' is wrong (or its file was changed)", db->name);
            snprintf(hint, sizeof(hint), "Open it with: use database %s with password \"...\"  (or set ENLNGDB_DB_PASSWORD). Its file is not touched.", db->name);
        }
        q_print_error(print_output, e2, hint);
        return false;
    }
    return true;
}

/* Does a script only read? Each statement (a line, or a part between ';' outside quotes) starts with find, select,
 * fetch, get, show, count, describe, explain or display, or is 'type ...', a comment or empty. When in doubt, no: a
 * statement over several lines, 'use', 'export', 'preview', 'undo' and 'set' count as not only reading. */
bool enlngdb_script_reads_only(const char* script) {
    static const char* words[] = {"find", "select", "fetch", "get", "show", "count", "describe", "explain", "display"};
    const char* p = script;
    bool any = false;
    while (*p) {
        while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ';') p++;
        if (!*p) break;
        const char* st = p;
        char q = 0;
        while (*p && (q || (*p != '\n' && *p != ';'))) {
            if (q) { if (*p == q) q = 0; }
            else if (*p == '"' || *p == '\'') q = *p;
            p++;
        }
        if (q) return false;
        if (*st == '#' || str_starts_with_ci(st, "type ")) continue;
        bool ok = false;
        for (size_t i = 0; i < sizeof(words) / sizeof(words[0]) && !ok; i++) {
            size_t n = strlen(words[i]);
            ok = str_starts_with_ci(st, words[i]) && (st[n] == ' ' || st[n] == '\t' || st[n] == '(');
        }
        if (str_starts_with_ci(st, "show time zone") || str_starts_with_ci(st, "show timezone")) ok = false;   /* the zone of the server */
        /* a statement that goes on to the next line (it ends with '(' or ',') is not judged here */
        const char* e = p;
        while (e > st && (e[-1] == ' ' || e[-1] == '\t' || e[-1] == '\r')) e--;
        if (e > st && (e[-1] == '(' || e[-1] == ',')) ok = false;
        if (!ok) return false;
        any = true;
    }
    return any;
}

/* the zone of 'set time zone' is UTC (what a new program has) */
bool enlngdb_zone_default(void) { return q_zone_min == 0 && !q_zone_local; }

static bool q_stop_script = false;   /* 'use database' could not take the database: the rest of the script is not run */

static bool q_leave_database(EnlngDatabase* db, const char* next, bool print_output) {
    if (strcmp(db->name, next) == 0) return true;
    if (db->txn) { q_print_error(print_output, "a transaction is open; 'commit' or 'rollback' it before changing database", ""); return false; }
    bool held = db->lock_path[0] != '\0';
    char old_lock[300];
    snprintf(old_lock, sizeof(old_lock), "%s", db->lock_path);
    intptr_t old_handle = db->lock_handle;
    if (held) {
        /* the lock of the next database is taken while the old one is still held */
        db->lock_path[0] = '\0';
        char lerr[300];
        if (!enlngdb_lock(db, next, lerr, sizeof(lerr))) {
            snprintf(db->lock_path, sizeof(db->lock_path), "%s", old_lock);
            db->lock_handle = old_handle;
            q_print_error(print_output, lerr, "Nothing was changed.");
            q_stop_script = true;       /* the script stays on the database before: its other statements must not run there */
            return false;
        }
    }
    if (!db->dropped && db->table_count > 0) {
        char path[256];
        bool there = q_db_file_exists(db->name, path, sizeof(path));
        if (!there) snprintf(path, sizeof(path), "%s.edb", db->name);
        if (q_changed || !there) enlngdb_save(db, path);
    }
    if (held) {
        /* now let go of the old database */
        char next_lock[300];
        snprintf(next_lock, sizeof(next_lock), "%s", db->lock_path);
        intptr_t next_handle = db->lock_handle;
        snprintf(db->lock_path, sizeof(db->lock_path), "%s", old_lock);
        db->lock_handle = old_handle;
        enlngdb_unlock(db);
        snprintf(db->lock_path, sizeof(db->lock_path), "%s", next_lock);
        db->lock_handle = next_handle;
    }
    enlngdb_clear(db);
    db->dropped = false;
    return true;
}

static bool q_execute_line(EnlngDatabase* db, char* line, bool print_output);

/* ---- Triggers and procedures ----
 * A trigger is statements that run by themselves after a row was added, changed or deleted in a table:
 *   create trigger log_delete after delete on student do insert into audit values (old.roll_no, "deleted")
 * It sees the row as new.column (insert, update) and old.column (update, delete). 'when <condition>' limits the rows.
 * A trigger that fails, or runs 'raise "message"', takes the whole statement back. EnlngDB finds the rows by comparing
 * the table before and after the statement, so it works the same for insert, update, delete, import and cascades.
 * A procedure is statements saved under a name:  create procedure pay (who, amount) as update ...  and  call pay(1, 50). */

static const char* q_ws(const char* s) {
    while (isspace((unsigned char)*s)) s++;
    return s;
}

/* the word at s (after spaces), copied into out; the place after it */
static const char* q_wordat(const char* s, char* out, size_t n) {
    size_t k = 0;
    s = q_ws(s);
    while (*s && (isalnum((unsigned char)*s) || *s == '_')) {
        if (k + 1 < n) out[k++] = *s;
        s++;
    }
    out[k] = '\0';
    return s;
}

static bool q_word_char(char c) { return isalnum((unsigned char)c) || c == '_' || c == ENLNGDB_NAME_SPACE; }

/* the place of the word w in s, outside quotes, or NULL */
static const char* q_find_word(const char* s, const char* w) {
    size_t wl = strlen(w);
    char q = 0;
    for (const char* p = s; *p; p++) {
        if (q) { if (*p == q) q = 0; continue; }
        if (*p == '"' || *p == '\'') { q = *p; continue; }
        if (p != s && (q_word_char(p[-1]) || p[-1] == '.')) continue;
        size_t k = 0;
        while (k < wl && tolower((unsigned char)p[k]) == tolower((unsigned char)w[k])) k++;
        if (k == wl && !q_word_char(p[wl])) return p;
    }
    return NULL;
}

static char* q_xdup(const char* s, size_t n) {
    char* r = (char*)malloc(n + 1);
    if (!r) return NULL;
    memcpy(r, s, n);
    r[n] = '\0';
    return r;
}

static char* q_trim_dup(const char* a, const char* b) {
    while (a < b && isspace((unsigned char)*a)) a++;
    while (b > a && isspace((unsigned char)b[-1])) b--;
    return q_xdup(a, (size_t)(b - a));
}

/* a value as text that a statement can contain */
static char* q_literal(const EnlngVal* v) {
    char buf[64];
    switch (v->type) {
        case ENLNG_VAL_NULL: return q_xdup("null", 4);
        case ENLNG_VAL_BOOL: return v->bool_val ? q_xdup("true", 4) : q_xdup("false", 5);
        case ENLNG_VAL_INT: snprintf(buf, sizeof(buf), "%lld", (long long)v->int_val); return q_xdup(buf, strlen(buf));
        case ENLNG_VAL_DOUBLE: snprintf(buf, sizeof(buf), "%.15g", v->double_val); return q_xdup(buf, strlen(buf));
        default: break;
    }
    const char* t = v->str_val ? v->str_val : "";
    size_t n = strlen(t);
    char* r = (char*)malloc(n + 3);
    if (!r) return NULL;
    bool has_d = strchr(t, '"') != NULL, has_s = strchr(t, '\'') != NULL;
    char q = has_d && !has_s ? '\'' : '"';
    r[0] = q;
    for (size_t i = 0; i < n; i++) r[i + 1] = (t[i] == q) ? (q == '"' ? '\'' : '"') : t[i];   /* both kinds inside: one is swapped */
    r[n + 1] = q;
    r[n + 2] = '\0';
    return r;
}

typedef struct {
    char key[140];              /* new.col, old.col or :param */
    char* val;                  /* what it stands for, as text */
} QSub;

/* text with each key outside quotes replaced by its value */
static char* q_substitute(const char* text, const QSub* subs, int ns) {
    size_t cap = strlen(text) + 64, len = 0;
    char* out = (char*)malloc(cap);
    if (!out) return NULL;
    char q = 0;
    for (const char* p = text; *p;) {
        if (q) {
            if (*p == q) q = 0;
        } else if (*p == '"' || *p == '\'') {
            q = *p;
        } else {
            int hit = -1;
            size_t hl = 0;
            bool boundary = p == text || !(q_word_char(p[-1]) || p[-1] == '.');
            for (int i = 0; i < ns && hit < 0; i++) {
                size_t kl = strlen(subs[i].key);
                if (subs[i].key[0] != ':' && !boundary) continue;
                size_t k = 0;
                while (k < kl && tolower((unsigned char)p[k]) == tolower((unsigned char)subs[i].key[k])) k++;
                if (k == kl && !q_word_char(p[kl])) { hit = i; hl = kl; }
            }
            if (hit >= 0) {
                size_t vl = strlen(subs[hit].val);
                if (len + vl + 2 > cap) { cap = (len + vl + 2) * 2; out = (char*)realloc(out, cap); }
                memcpy(out + len, subs[hit].val, vl);
                len += vl;
                p += hl;
                continue;
            }
        }
        if (len + 2 > cap) { cap *= 2; out = (char*)realloc(out, cap); }
        out[len++] = *p++;
    }
    out[len] = '\0';
    return out;
}

/* statements separated by ; outside quotes */
static int q_split_stmts(const char* body, char*** out) {
    int n = 0;
    char** list = NULL;
    const char* start = body;
    char q = 0;
    for (const char* p = body;; p++) {
        if (*p && q) { if (*p == q) q = 0; continue; }
        if (*p == '"' || *p == '\'') { q = *p; continue; }
        if (*p == ';' || *p == '\0') {
            char* one = q_trim_dup(start, p);
            if (one && one[0]) {
                list = (char**)realloc(list, sizeof(char*) * (size_t)(n + 1));
                list[n++] = one;
            } else {
                free(one);
            }
            start = p + 1;
            if (*p == '\0') break;
        }
    }
    *out = list;
    return n;
}

static void q_free_stmts(char** list, int n) {
    for (int i = 0; i < n; i++) free(list[i]);
    free(list);
}

static void q_free_subs(QSub* subs, int n) {
    for (int i = 0; i < n; i++) free(subs[i].val);
    free(subs);
}

/* run the statements of a body; false at the first that fails */
static bool q_run_text(EnlngDatabase* db, const char* body, const QSub* subs, int ns, bool print_output) {
    char* text = q_substitute(body, subs, ns);
    if (!text) return false;
    char** st = NULL;
    int n = q_split_stmts(text, &st);
    bool ok = true;
    for (int i = 0; i < n && ok; i++) ok = enlngdb_execute_statement(db, st[i], print_output);
    q_free_stmts(st, n);
    free(text);
    return ok;
}

/* does the condition hold? *good is false if it could not be worked out */
static bool q_when_holds(EnlngDatabase* db, const char* cond, bool* good) {
    char* sql = (char*)malloc(strlen(cond) + 32);
    if (!sql) { *good = false; return false; }
    snprintf(sql, strlen(cond) + 32, "select 1 where %s", cond);
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    QSet* out = qs_new();
    bool ok = q_exec_text(&R, sql, NULL, out);
    bool holds = ok && out->nrows > 0;
    if (!ok) snprintf(q_last_error, sizeof(q_last_error), "the condition '%s' could not be worked out: %s", cond, R.err[0] ? R.err : "unknown error");
    q_set_free(out);
    free(sql);
    *good = ok;
    return holds;
}

/* ---- the rows a statement changed: the table before it and after it ---- */
typedef struct {
    size_t* ins; size_t nins;
    size_t* del; size_t ndel;
    size_t (*upd)[2]; size_t nupd;       /* before, after */
} QDiff;

static bool q_cells_same(const EnlngRow* a, const EnlngRow* b, int cc) {
    for (int c = 0; c < cc; c++) {
        const EnlngVal* x = c < a->cell_count ? &a->cells[c] : NULL;
        const EnlngVal* y = c < b->cell_count ? &b->cells[c] : NULL;
        bool xn = !x || x->type == ENLNG_VAL_NULL, yn = !y || y->type == ENLNG_VAL_NULL;
        if (xn || yn) { if (xn != yn) return false; continue; }
        if (x->type != y->type || enlng_compare_vals(x, y) != 0) return false;
    }
    return true;
}

/* a hash of some columns of a row; a value that cannot be hashed (null, a fraction) counts as one fixed value, and the
   rows are compared by their values afterwards */
static uint64_t q_trig_row_hash(const EnlngVal* cells, const int* cols, int n) {
    uint64_t h = 0x84222325cbf29ce4ULL;
    for (int k = 0; k < n; k++) {
        uint64_t one;
        if (!q_val_hash(&cells[cols[k]], &one)) one = 0x1234567ULL;
        h = (h ^ one) * 0x100000001b3ULL;
        h ^= h >> 31;
    }
    return h;
}

static void q_diff_free(QDiff* d) {
    free(d->ins); free(d->del); free(d->upd);
    memset(d, 0, sizeof(*d));
}

static void q_diff_tables(const EnlngTable* bt, const EnlngTable* at, bool is_update, QDiff* d) {
    memset(d, 0, sizeof(*d));
    int cc = at->col_count;
    d->ins = (size_t*)malloc((at->row_count + 1) * sizeof(size_t));
    d->del = (size_t*)malloc((bt->row_count + 1) * sizeof(size_t));
    d->upd = (size_t(*)[2])malloc((at->row_count + 1) * sizeof(size_t[2]));
    bool* bm = (bool*)calloc(bt->row_count + 1, sizeof(bool));
    bool* am = (bool*)calloc(at->row_count + 1, sizeof(bool));
    int keys[4];
    int nk = q_key_cols(at, keys);
    bool by_key = nk > 0 && bt->col_count == at->col_count;
    if (!by_key && bt->row_count == at->row_count) {
        /* no key and no row added or removed: the rows that differ at the same place were updated */
        for (size_t r = 0; r < at->row_count; r++) {
            if (!q_cells_same(&(*enlngdb_row(bt, r)), &(*enlngdb_row(at, r)), cc)) { d->upd[d->nupd][0] = r; d->upd[d->nupd][1] = r; d->nupd++; }
        }
        free(bm); free(am);
        return;
    }
    /* the rows of the table before, by key (or by the whole row) */
    int cols[ENLNGDB_MAX_COLS];
    int nc = 0;
    if (by_key) { for (int k = 0; k < nk; k++) cols[nc++] = keys[k]; }
    else { for (int c = 0; c < cc; c++) cols[nc++] = c; }
    QHash* H = qh_new(bt->row_count);
    for (size_t r = bt->row_count; r-- > 0;) {
        if ((*enlngdb_row(bt, r)).cell_count >= cc) qh_add(H, (int64_t)r, q_trig_row_hash((*enlngdb_row(bt, r)).cells, cols, nc));
    }
    for (size_t r = 0; r < at->row_count; r++) {
        long found = -1;
        if ((*enlngdb_row(at, r)).cell_count >= cc) {
            uint64_t h = q_trig_row_hash((*enlngdb_row(at, r)).cells, cols, nc);
            for (int64_t e = qh_first(H, h); e >= 0 && found < 0; e = qh_next(H, e, h)) {
                size_t b = (size_t)H->item[e];
                if (bm[b]) continue;
                bool same = true;
                if (by_key) {
                    for (int k = 0; k < nc && same; k++) {
                        const EnlngVal* x = &(*enlngdb_row(bt, b)).cells[cols[k]];
                        const EnlngVal* y = &(*enlngdb_row(at, r)).cells[cols[k]];
                        same = x->type != ENLNG_VAL_NULL && y->type != ENLNG_VAL_NULL && enlng_compare_vals(x, y) == 0;
                    }
                } else {
                    same = q_cells_same(&(*enlngdb_row(bt, b)), &(*enlngdb_row(at, r)), cc);
                }
                if (same) found = (long)b;
            }
        }
        if (found >= 0) {
            bm[found] = true;
            am[r] = true;
            if (by_key && !q_cells_same(&(*enlngdb_row(bt, found)), &(*enlngdb_row(at, r)), cc)) { d->upd[d->nupd][0] = (size_t)found; d->upd[d->nupd][1] = r; d->nupd++; }
        }
    }
    qh_free(H);
    /* what is left: rows only after (inserted) and rows only before (deleted); in an update, a changed key pairs them in order */
    size_t ua = 0, ub = 0;
    for (size_t r = 0; r < at->row_count; r++) if (!am[r]) ua++;
    for (size_t r = 0; r < bt->row_count; r++) if (!bm[r]) ub++;
    if (is_update && by_key && ua == ub && ua > 0) {
        size_t b = 0;
        for (size_t r = 0; r < at->row_count; r++) {
            if (am[r]) continue;
            while (bm[b]) b++;
            bm[b] = true;
            d->upd[d->nupd][0] = b; d->upd[d->nupd][1] = r; d->nupd++;
        }
    } else {
        for (size_t r = 0; r < at->row_count; r++) if (!am[r]) d->ins[d->nins++] = r;
        for (size_t r = 0; r < bt->row_count; r++) if (!bm[r]) d->del[d->ndel++] = r;
    }
    free(bm); free(am);
}

static int q_trig_depth = 0;
#define Q_TRIG_MAX_DEPTH 6

static QSub* q_row_subs(const EnlngTable* t, const EnlngRow* oldr, const EnlngRow* newr, int* n) {
    QSub* subs = (QSub*)calloc((size_t)t->col_count * 2 + 1, sizeof(QSub));
    int k = 0;
    for (int c = 0; c < t->col_count; c++) {
        for (int w = 0; w < 2; w++) {
            const EnlngRow* row = w == 0 ? newr : oldr;
            if (!row) continue;
            EnlngVal nul = enlng_null();
            const EnlngVal* v = c < row->cell_count ? &row->cells[c] : &nul;
            snprintf(subs[k].key, sizeof(subs[k].key), "%s.%s", w == 0 ? "new" : "old", t->columns[c].name);
            subs[k].val = q_literal(v);
            k++;
        }
    }
    *n = k;
    return subs;
}

/* for a trigger of a whole statement: count.rows is how many rows it inserted, changed or deleted */
static QSub* q_count_subs(size_t rows, int* n) {
    QSub* subs = (QSub*)calloc(1, sizeof(QSub));
    EnlngVal v = enlng_int((int64_t)rows);
    snprintf(subs[0].key, sizeof(subs[0].key), "count.rows");
    subs[0].val = q_literal(&v);
    *n = 1;
    return subs;
}

typedef struct {
    int trig;                   /* index into the copies of the triggers */
    QSub* subs;
    int ns;
} QEvent;

typedef struct {
    char name[ENLNGDB_MAX_NAME];
    int event;
    char* when;
    char* body;
} QTrigCopy;

/* 'set new.col = value' in a before trigger: the column and where the value starts; false if the statement is not one */
static bool q_set_new(const char* st, char* col, size_t cn, const char** expr) {
    st = q_ws(st);
    if (!str_starts_with_ci(st, "set ")) return false;
    st = q_ws(st + 4);
    if (!str_starts_with_ci(st, "new.")) return false;
    st += 4;
    size_t k = 0;
    while (q_word_char(*st) && k + 1 < cn) col[k++] = *st++;
    col[k] = '\0';
    if (!k) return false;
    st = q_ws(st);
    if (*st == '=') st++;
    else if (str_starts_with_ci(st, "to ")) st += 3;
    else return false;
    *expr = q_ws(st);
    return **expr != '\0';
}

/* the value of an expression with no table, like 'select 5 * 2' */
static bool q_eval_text(EnlngDatabase* db, const char* expr, EnlngVal* out, char* err, size_t en) {
    char* sql = (char*)malloc(strlen(expr) + 16);
    if (!sql) { snprintf(err, en, "out of memory"); return false; }
    snprintf(sql, strlen(expr) + 16, "select %s", expr);
    QRun R;
    memset(&R, 0, sizeof(R));
    R.db = db;
    QSet* res = qs_new();
    bool ok = q_exec_text(&R, sql, NULL, res);
    if (ok && res->nrows > 0 && res->ncols > 0) *out = enlng_copy_val(&res->rows[0][0]);
    else { ok = false; snprintf(err, en, "the value '%s' could not be worked out: %s", expr, R.err[0] ? R.err : "no value"); }
    q_set_free(res);
    free(sql);
    return ok;
}

/* before triggers: for each row the statement added, changed or deleted, 'set new.col = value' changes the row before
   it counts, and 'raise' stops the statement. The rows they change must still keep every rule of the table. */
typedef struct {
    char* text;                 /* a statement with new.x and old.x already put in */
    char trig[ENLNGDB_MAX_NAME];
} QLater;

static bool q_fire_before(EnlngDatabase* db, EnlngTable* before, int nbefore, bool is_update, char* failed, size_t fn,
                          QLater** later, size_t* nlater) {
    bool ok = true;
    size_t cap_later = 0;
    for (int ti = 0; ti < db->trigger_count && ok; ti++) {
        if (db->triggers[ti].event < 10 || db->triggers[ti].event >= 20) continue;
        char tname[ENLNGDB_MAX_NAME], table[ENLNGDB_MAX_NAME];
        snprintf(tname, sizeof(tname), "%s", db->triggers[ti].name);
        snprintf(table, sizeof(table), "%s", db->triggers[ti].table);
        int event = db->triggers[ti].event - 10;
        char* when = db->triggers[ti].when ? strdup(db->triggers[ti].when) : NULL;
        char* body = strdup(db->triggers[ti].body);
        EnlngTable* at = enlngdb_get_table(db, table);
        const EnlngTable* bt = NULL;
        for (int i = 0; i < nbefore; i++) if (strcmp(before[i].name, table) == 0) bt = &before[i];
        if (!at || !bt || !body) { free(when); free(body); continue; }
        QDiff d;
        q_diff_tables(bt, at, is_update, &d);
        size_t total = event == 1 ? d.nins : event == 3 ? d.ndel : d.nupd;
        char** st = NULL;
        int nst = q_split_stmts(body, &st);
        size_t* changed = (size_t*)malloc((total + 1) * sizeof(size_t));
        size_t nchanged = 0;
        for (size_t i = 0; i < total && ok; i++) {
            const EnlngRow* oldr = event == 1 ? NULL : &(*enlngdb_row(bt, event == 3 ? d.del[i] : d.upd[i][0]));
            long pos = event == 1 ? (long)d.ins[i] : event == 2 ? (long)d.upd[i][1] : -1;
            int ns = 0;
            QSub* subs = q_row_subs(at, oldr, pos >= 0 ? &(*enlngdb_row(at, pos)) : NULL, &ns);
            if (when) {
                char* cond = q_substitute(when, subs, ns);
                bool good = true;
                bool holds = cond && q_when_holds(db, cond, &good);
                free(cond);
                if (!good) { ok = false; snprintf(failed, fn, "%s", tname); q_free_subs(subs, ns); break; }
                if (!holds) { q_free_subs(subs, ns); continue; }
            }
            bool row_changed = false;
            for (int k = 0; k < nst && ok; k++) {
                char col[ENLNGDB_MAX_NAME];
                const char* expr = NULL;
                if (pos >= 0 && q_set_new(st[k], col, sizeof(col), &expr)) {
                    int c = q_col_index(at, col);
                    char err[400] = "";
                    char* text = q_substitute(expr, subs, ns);
                    EnlngVal v = enlng_null();
                    if (c < 0) snprintf(err, sizeof(err), "table '%s' has no column '%s'", at->name, col);
                    for (int i2 = 0; c >= 0 && !err[0] && i2 < db->table_count; i2++) {
                        for (int c2 = 0; c2 < db->tables[i2].col_count; c2++) {
                            if (strcmp(db->tables[i2].columns[c2].ref_table, at->name) == 0 && str_ci_cmp(db->tables[i2].columns[c2].ref_col, at->columns[c].name) == 0) {
                                snprintf(err, sizeof(err), "a before trigger cannot change %s.%s: %s.%s refers to it", at->name, at->columns[c].name, db->tables[i2].name, db->tables[i2].columns[c2].name);
                                break;
                            }
                        }
                    }
                    if (!err[0]) {
                        if (!text || !q_eval_text(db, text, &v, err, sizeof(err))) { if (!err[0]) snprintf(err, sizeof(err), "out of memory"); }
                        else q_coerce(&at->columns[c], &v, err, sizeof(err));
                    }
                    free(text);
                    if (err[0]) { enlng_free_val(&v); snprintf(q_last_error, sizeof(q_last_error), "%s", err); ok = false; snprintf(failed, fn, "%s", tname); break; }
                    EnlngRow* row = &(*enlngdb_row(at, pos));
                    q_jr_cell(at, (size_t)pos, c, &row->cells[c]);
                    enlng_free_val(&row->cells[c]);
                    row->cells[c] = v;
                    enlngdb_mutations++;
                    row_changed = true;
                    q_free_subs(subs, ns);
                    subs = q_row_subs(at, oldr, row, &ns);       /* the next statement sees the new value */
                } else if (str_starts_with_ci(q_ws(st[k]), "raise")) {
                    char* text = q_substitute(st[k], subs, ns);
                    ok = text && enlngdb_execute_statement(db, text, false);
                    free(text);
                    if (!ok) snprintf(failed, fn, "%s", tname);
                } else {
                    /* a statement on other rows: it runs once the rows of this statement are settled, before the after triggers */
                    char* text = q_substitute(st[k], subs, ns);
                    if (!text) { ok = false; snprintf(failed, fn, "%s", tname); break; }
                    if (*nlater >= cap_later) {
                        cap_later = cap_later ? cap_later * 2 : 8;
                        QLater* grown = (QLater*)realloc(*later, cap_later * sizeof(QLater));
                        if (!grown) { free(text); ok = false; snprintf(failed, fn, "%s", tname); break; }
                        *later = grown;
                    }
                    (*later)[*nlater].text = text;
                    snprintf((*later)[*nlater].trig, sizeof((*later)[0].trig), "%s", tname);
                    (*nlater)++;
                }
            }
            if (row_changed) changed[nchanged++] = (size_t)pos;
            q_free_subs(subs, ns);
        }
        /* the rows a before trigger changed keep the rules of the table */
        if (ok && nchanged) {
            QRun R;
            memset(&R, 0, sizeof(R));
            R.db = db;
            char err[300] = "";
            for (size_t i = 0; i < nchanged && ok; i++) {
                if (!q_check_row(&R, at, (*enlngdb_row(at, changed[i])).cells, (int)changed[i], err, sizeof(err))) {
                    snprintf(q_last_error, sizeof(q_last_error), "it made a row that breaks a rule of '%s': %s", at->name, err);
                    snprintf(failed, fn, "%s", tname);
                    ok = false;
                }
            }
        }
        free(changed);
        q_free_stmts(st, nst);
        q_diff_free(&d);
        free(when);
        free(body);
    }
    return ok;
}

/* after a statement: run the triggers of every table that changed; false (and the reason in q_last_error) if one fails.
 * All the changed rows are found first, from the statement alone; then the triggers run. What a trigger does is a
 * statement of its own, with its own triggers, so nothing is counted twice. */
static bool q_fire_triggers(EnlngDatabase* db, EnlngTable* before, int nbefore, bool is_update, char* failed, size_t fn) {
    if (q_trig_depth >= Q_TRIG_MAX_DEPTH) {
        snprintf(q_last_error, sizeof(q_last_error), "triggers set each other off more than %d levels deep", Q_TRIG_MAX_DEPTH);
        snprintf(failed, fn, "%s", db->trigger_count ? db->triggers[0].name : "");
        return false;
    }
    QLater* later = NULL;
    size_t nlater = 0;
    if (!q_fire_before(db, before, nbefore, is_update, failed, fn, &later, &nlater)) {
        for (size_t i = 0; i < nlater; i++) free(later[i].text);
        free(later);
        return false;
    }
    int nt = db->trigger_count;
    QTrigCopy* tc = (QTrigCopy*)calloc((size_t)nt + 1, sizeof(QTrigCopy));
    QEvent* ev = NULL;
    size_t nev = 0, capev = 0;
    for (int ti = 0; ti < nt; ti++) {
        const EnlngTrigger* tg = &db->triggers[ti];
        if (tg->event >= 10 && tg->event < 20) continue;    /* before triggers ran already */
        snprintf(tc[ti].name, sizeof(tc[ti].name), "%s", tg->name);
        tc[ti].event = tg->event;
        tc[ti].when = tg->when ? strdup(tg->when) : NULL;
        tc[ti].body = strdup(tg->body);
        const EnlngTable* at = enlngdb_get_table(db, tg->table);
        const EnlngTable* bt = NULL;
        for (int i = 0; i < nbefore; i++) if (strcmp(before[i].name, tg->table) == 0) bt = &before[i];
        if (!at || !bt) continue;
        QDiff d;
        q_diff_tables(bt, at, is_update, &d);
        int kind = tg->event % 10;
        size_t total = kind == 1 ? d.nins : kind == 3 ? d.ndel : d.nupd;
        if (tg->event >= 20) {
            /* for each statement: once, after the rows, when the statement inserted, changed or deleted any;
               there is no new or old row, but count.rows is how many */
            if (total > 0) {
                if (nev >= capev) { capev = capev ? capev * 2 : 16; ev = (QEvent*)realloc(ev, capev * sizeof(QEvent)); }
                ev[nev].trig = ti;
                ev[nev].subs = q_count_subs(total, &ev[nev].ns);
                nev++;
            }
            q_diff_free(&d);
            continue;
        }
        for (size_t i = 0; i < total; i++) {
            const EnlngRow* oldr = NULL;
            const EnlngRow* newr = NULL;
            if (tg->event == 1) newr = &(*enlngdb_row(at, d.ins[i]));
            else if (tg->event == 3) oldr = &(*enlngdb_row(bt, d.del[i]));
            else { oldr = &(*enlngdb_row(bt, d.upd[i][0])); newr = &(*enlngdb_row(at, d.upd[i][1])); }
            if (nev >= capev) { capev = capev ? capev * 2 : 16; ev = (QEvent*)realloc(ev, capev * sizeof(QEvent)); }
            ev[nev].trig = ti;
            ev[nev].subs = q_row_subs(at, oldr, newr, &ev[nev].ns);
            nev++;
        }
        q_diff_free(&d);
    }
    q_trig_depth++;
    bool ok = true;
    /* what before triggers do to other rows: the changed rows were found above, so this does not count as the statement's */
    for (size_t i = 0; i < nlater && ok; i++) {
        ok = enlngdb_execute_statement(db, later[i].text, false);
        if (!ok) snprintf(failed, fn, "%s", later[i].trig);
    }
    for (size_t i = 0; i < nlater; i++) free(later[i].text);
    free(later);
    for (size_t e = 0; e < nev && ok; e++) {
        QTrigCopy* t = &tc[ev[e].trig];
        if (!t->body) continue;
        if (t->when) {
            char* cond = q_substitute(t->when, ev[e].subs, ev[e].ns);
            bool good = true;
            bool holds = cond && q_when_holds(db, cond, &good);
            free(cond);
            if (!good) { ok = false; snprintf(failed, fn, "%s", t->name); break; }
            if (!holds) continue;
        }
        ok = q_run_text(db, t->body, ev[e].subs, ev[e].ns, false);
        if (!ok) snprintf(failed, fn, "%s", t->name);
    }
    q_trig_depth--;
    for (size_t e = 0; e < nev; e++) q_free_subs(ev[e].subs, ev[e].ns);
    free(ev);
    for (int i = 0; i < nt; i++) { free(tc[i].when); free(tc[i].body); }
    free(tc);
    return ok;
}

static bool q_valid_name(const char* s) {
    if (!*s || !(isalpha((unsigned char)*s) || *s == '_')) return false;
    for (; *s; s++) if (!q_word_char(*s)) return false;
    return true;
}

/* create trigger NAME after insert|update|delete on TABLE [for each row] [when CONDITION] do STATEMENT [; STATEMENT ...] */
static bool q_create_trigger(EnlngDatabase* db, const char* stmt, bool print_output) {
    char err[400] = "";
    char w[64], name[ENLNGDB_MAX_NAME], table[ENLNGDB_MAX_NAME];
    char* when = NULL;
    char* body = NULL;
    bool per_statement = false;
    const char* p = stmt;
    p = q_wordat(p, w, sizeof(w));
    p = q_wordat(p, w, sizeof(w));
    p = q_wordat(p, name, sizeof(name));
    if (!name[0]) { snprintf(err, sizeof(err), "give the trigger a name: create trigger log_delete after delete on student do insert into audit values (old.roll_no)"); goto fail; }
    p = q_wordat(p, w, sizeof(w));
    bool is_before = str_ci_cmp(w, "before") == 0;
    if (!is_before && str_ci_cmp(w, "after") != 0) { snprintf(err, sizeof(err), "after the name write 'before' or 'after', then insert, update or delete"); goto fail; }
    p = q_wordat(p, w, sizeof(w));
    int event = str_ci_cmp(w, "insert") == 0 ? 1 : str_ci_cmp(w, "update") == 0 ? 2 : str_ci_cmp(w, "delete") == 0 ? 3 : 0;
    if (!event) { snprintf(err, sizeof(err), "write insert, update or delete after '%s'", is_before ? "before" : "after"); goto fail; }
    p = q_wordat(p, w, sizeof(w));
    if (str_ci_cmp(w, "on") != 0) { snprintf(err, sizeof(err), "write 'on <table>' after '%s %s'", is_before ? "before" : "after", event == 1 ? "insert" : event == 2 ? "update" : "delete"); goto fail; }
    p = q_wordat(p, table, sizeof(table));
    EnlngTable* t = enlngdb_get_table(db, table);
    if (!t) { snprintf(err, sizeof(err), "there is no table called '%s'", table); goto fail; }
    if (t->view_sql[0]) { snprintf(err, sizeof(err), "'%s' is a view, and a trigger cannot be put on a view", table); goto fail; }
    for (int i = 0; i < db->trigger_count; i++) {
        if (str_ci_cmp(db->triggers[i].name, name) == 0) { snprintf(err, sizeof(err), "a trigger called '%s' already exists (drop trigger %s first)", name, name); goto fail; }
    }
    {
        const char* save = p;
        char w2[64];
        const char* p2 = q_wordat(p, w2, sizeof(w2));
        if (str_ci_cmp(w2, "for") == 0) {
            p2 = q_wordat(p2, w2, sizeof(w2));
            if (str_ci_cmp(w2, "each") != 0) { snprintf(err, sizeof(err), "write 'for each row' or 'for each statement'"); goto fail; }
            p2 = q_wordat(p2, w2, sizeof(w2));
            if (str_ci_cmp(w2, "statement") == 0) per_statement = true;
            else if (str_ci_cmp(w2, "row") != 0) { snprintf(err, sizeof(err), "write 'for each row' or 'for each statement', not 'for each %s'", w2); goto fail; }
            p = p2;
        } else {
            p = save;
        }
        if (per_statement && is_before) { snprintf(err, sizeof(err), "a trigger for each statement runs after the statement: write 'after', not 'before'"); goto fail; }
    }
    const char* dopos = q_find_word(p, "do");
    if (!dopos) { snprintf(err, sizeof(err), "after the table write 'do' and the statement to run: ... do insert into audit values (new.id, \"added\")"); goto fail; }
    {
        char w3[64];
        const char* p3 = q_wordat(p, w3, sizeof(w3));
        if (str_ci_cmp(w3, "when") == 0) {
            when = q_trim_dup(p3, dopos);
            if (!when || !when[0]) { snprintf(err, sizeof(err), "'when' needs a condition, like: when new.marks < 0"); goto fail; }
        } else if (q_ws(p) != dopos) {
            snprintf(err, sizeof(err), "I don't understand '%s' before 'do'. Write 'when <condition>' or go straight to 'do'", w3);
            goto fail;
        }
    }
    body = q_trim_dup(dopos + 2, dopos + 2 + strlen(dopos + 2));
    if (!body || !body[0]) { snprintf(err, sizeof(err), "after 'do' write the statement(s) to run, separated by ;"); goto fail; }
    if (is_before) {
        /* a before trigger changes the new row or stops the statement; anything else belongs in an after trigger */
        char** st = NULL;
        int nst = q_split_stmts(body, &st);
        for (int k = 0; k < nst && !err[0]; k++) {
            char col[ENLNGDB_MAX_NAME];
            const char* expr = NULL;
            if (q_set_new(st[k], col, sizeof(col), &expr)) {
                if (event == 3) snprintf(err, sizeof(err), "a 'before delete' trigger has no new row to set; it can only 'raise \"message\"'");
                else if (q_col_index(t, col) < 0) snprintf(err, sizeof(err), "table '%s' has no column '%s' for 'set new.%s'", t->name, col, col);
            }
        }
        q_free_stmts(st, nst);
        if (err[0]) goto fail;
    }
    db->triggers = (EnlngTrigger*)realloc(db->triggers, sizeof(EnlngTrigger) * (size_t)(db->trigger_count + 1));
    {
        EnlngTrigger* tg = &db->triggers[db->trigger_count++];
        memset(tg, 0, sizeof(*tg));
        snprintf(tg->name, sizeof(tg->name), "%s", name);
        snprintf(tg->table, sizeof(tg->table), "%s", t->name);
        tg->event = is_before ? event + 10 : per_statement ? event + 20 : event;
        tg->when = when;
        tg->body = body;
    }
    if (print_output) {
        printf("Query OK, trigger '%s' made: %s %s on %s", name, is_before ? "before" : "after", event == 1 ? "insert" : event == 2 ? "update" : "delete", t->name);
        if (per_statement) printf(", once for each statement that %s rows. In it, count.rows is how many.\n\n", event == 1 ? "inserts" : event == 2 ? "updates" : "deletes");
        else printf(". In it, new.column and old.column are the row's values.\n\n");
    }
    return true;
fail:
    free(when);
    free(body);
    q_print_error(print_output, err, "");
    return false;
}

static bool q_drop_trigger(EnlngDatabase* db, const char* stmt, bool print_output) {
    char w[64], name[ENLNGDB_MAX_NAME];
    const char* p = q_wordat(stmt, w, sizeof(w));
    p = q_wordat(p, w, sizeof(w));
    q_wordat(p, name, sizeof(name));
    for (int i = 0; i < db->trigger_count; i++) {
        if (str_ci_cmp(db->triggers[i].name, name) != 0) continue;
        free(db->triggers[i].when);
        free(db->triggers[i].body);
        for (int j = i; j < db->trigger_count - 1; j++) db->triggers[j] = db->triggers[j + 1];
        db->trigger_count--;
        if (print_output) printf("Query OK, trigger '%s' dropped.\n\n", name);
        return true;
    }
    q_print_error(print_output, "there is no trigger with this name", "See them with: show triggers");
    return false;
}

static bool q_show_triggers(EnlngDatabase* db, bool print_output) {
    if (!print_output) return true;
    static char cells[256][6][130];
    int n = 0;
    for (int i = 0; i < db->trigger_count && n < 256; i++) {
        const EnlngTrigger* tg = &db->triggers[i];
        snprintf(cells[n][0], 130, "%s", tg->name);
        snprintf(cells[n][1], 130, "%s", tg->table);
        snprintf(cells[n][2], 130, "%s %s%s", tg->event >= 10 && tg->event < 20 ? "before" : "after", tg->event % 10 == 1 ? "insert" : tg->event % 10 == 2 ? "update" : "delete",
                 tg->event >= 20 ? ", each statement" : "");
        snprintf(cells[n][3], 130, "%.120s", tg->when ? tg->when : "");
        snprintf(cells[n][4], 130, "%.120s", tg->body);
        n++;
    }
    if (n == 0) { printf("No triggers.\n\n"); return true; }
    const char* heads[] = {"Trigger", "Table", "When it runs", "Only if", "Does"};
    q_show_text_table(heads, 5, cells, n);
    return true;
}

/* create procedure NAME [(a, b)] as STATEMENT [; STATEMENT ...] */
static bool q_create_procedure(EnlngDatabase* db, const char* stmt, bool print_output) {
    char err[400] = "";
    char w[64], name[ENLNGDB_MAX_NAME];
    char* params = NULL;
    char* body = NULL;
    const char* p = stmt;
    p = q_wordat(p, w, sizeof(w));
    p = q_wordat(p, w, sizeof(w));
    p = q_wordat(p, name, sizeof(name));
    if (!name[0]) { snprintf(err, sizeof(err), "give the procedure a name: create procedure pay (who, amount) as update ..."); goto fail; }
    for (int i = 0; i < db->proc_count; i++) {
        if (str_ci_cmp(db->procs[i].name, name) == 0) { snprintf(err, sizeof(err), "a procedure called '%s' already exists (drop procedure %s first)", name, name); goto fail; }
    }
    p = q_ws(p);
    if (*p == '(') {
        const char* close = strchr(p, ')');
        if (!close) { snprintf(err, sizeof(err), "the parameters need a closing bracket: create procedure %s (a, b) as ...", name); goto fail; }
        params = q_trim_dup(p + 1, close);
        p = close + 1;
        /* each parameter is one plain name */
        char* copy = strdup(params);
        for (char* tok = strtok(copy, ","); tok; tok = strtok(NULL, ",")) {
            char* a = tok;
            while (isspace((unsigned char)*a)) a++;
            char* b = a + strlen(a);
            while (b > a && isspace((unsigned char)b[-1])) b--;
            *b = '\0';
            if (!q_valid_name(a)) { snprintf(err, sizeof(err), "'%s' is not a parameter name (letters, digits and _)", a); free(copy); goto fail; }
        }
        free(copy);
    } else {
        params = strdup("");
    }
    p = q_wordat(p, w, sizeof(w));
    if (str_ci_cmp(w, "as") != 0 && str_ci_cmp(w, "do") != 0) { snprintf(err, sizeof(err), "after the name (and parameters) write 'as' and the statement(s) to run, separated by ;"); goto fail; }
    body = q_trim_dup(p, p + strlen(p));
    if (!body || !body[0]) { snprintf(err, sizeof(err), "after 'as' write the statement(s) to run"); goto fail; }
    db->procs = (EnlngProc*)realloc(db->procs, sizeof(EnlngProc) * (size_t)(db->proc_count + 1));
    {
        EnlngProc* pr = &db->procs[db->proc_count++];
        memset(pr, 0, sizeof(*pr));
        snprintf(pr->name, sizeof(pr->name), "%s", name);
        pr->params = params;
        pr->body = body;
    }
    if (print_output) printf("Query OK, procedure '%s' made. Run it with: call %s(%s)\n\n", name, name, params[0] ? "..." : "");
    return true;
fail:
    free(params);
    free(body);
    q_print_error(print_output, err, "");
    return false;
}

static bool q_drop_procedure(EnlngDatabase* db, const char* stmt, bool print_output) {
    char w[64], name[ENLNGDB_MAX_NAME];
    const char* p = q_wordat(stmt, w, sizeof(w));
    p = q_wordat(p, w, sizeof(w));
    q_wordat(p, name, sizeof(name));
    for (int i = 0; i < db->proc_count; i++) {
        if (str_ci_cmp(db->procs[i].name, name) != 0) continue;
        free(db->procs[i].params);
        free(db->procs[i].body);
        for (int j = i; j < db->proc_count - 1; j++) db->procs[j] = db->procs[j + 1];
        db->proc_count--;
        if (print_output) printf("Query OK, procedure '%s' dropped.\n\n", name);
        return true;
    }
    q_print_error(print_output, "there is no procedure with this name", "See them with: show procedures");
    return false;
}

static bool q_show_procedures(EnlngDatabase* db, bool print_output) {
    if (!print_output) return true;
    static char cells[256][6][130];
    int n = 0;
    for (int i = 0; i < db->proc_count && n < 256; i++) {
        snprintf(cells[n][0], 130, "%s", db->procs[i].name);
        snprintf(cells[n][1], 130, "%s", db->procs[i].params);
        snprintf(cells[n][2], 130, "%.120s", db->procs[i].body);
        n++;
    }
    if (n == 0) { printf("No procedures.\n\n"); return true; }
    const char* heads[] = {"Procedure", "Parameters", "Does"};
    q_show_text_table(heads, 3, cells, n);
    return true;
}

/* call NAME(value, value): the statements run with each :parameter replaced by its value as written; if one fails, all are taken back */
static bool q_call(EnlngDatabase* db, const char* stmt, bool print_output) {
    char err[400] = "";
    char w[64], name[ENLNGDB_MAX_NAME];
    const char* p = q_wordat(stmt, w, sizeof(w));
    p = q_wordat(p, name, sizeof(name));
    EnlngProc* pr = NULL;
    for (int i = 0; i < db->proc_count; i++) if (str_ci_cmp(db->procs[i].name, name) == 0) pr = &db->procs[i];
    if (!pr) { q_print_error(print_output, "there is no procedure with this name", "See them with: show procedures"); return false; }
    p = q_ws(p);
    char** args = NULL;
    int nargs = 0;
    if (*p == '(') {
        int depth = 0;
        char q = 0;
        const char* start = p + 1;
        const char* close = NULL;
        for (const char* c = p; *c && !close; c++) {
            if (q) { if (*c == q) q = 0; continue; }
            if (*c == '"' || *c == '\'') { q = *c; continue; }
            if (*c == '(') depth++;
            else if (*c == ')') { depth--; if (depth == 0) close = c; }
            else if (*c == ',' && depth == 1) {
                args = (char**)realloc(args, sizeof(char*) * (size_t)(nargs + 1));
                args[nargs++] = q_trim_dup(start, c);
                start = c + 1;
            }
        }
        if (!close) { snprintf(err, sizeof(err), "the values need a closing bracket: call %s(...)", name); goto fail; }
        char* last = q_trim_dup(start, close);
        if (last && (last[0] || nargs > 0)) { args = (char**)realloc(args, sizeof(char*) * (size_t)(nargs + 1)); args[nargs++] = last; }
        else free(last);
    }
    /* the parameter names */
    char* pcopy = strdup(pr->params);
    char* pnames[64];
    int np = 0;
    for (char* tok = strtok(pcopy, ","); tok && np < 64; tok = strtok(NULL, ",")) {
        while (isspace((unsigned char)*tok)) tok++;
        char* e = tok + strlen(tok);
        while (e > tok && isspace((unsigned char)e[-1])) e--;
        *e = '\0';
        pnames[np++] = tok;
    }
    if (np != nargs) {
        snprintf(err, sizeof(err), "procedure '%s' needs %d value(s) (%s) and got %d", name, np, pr->params[0] ? pr->params : "none", nargs);
        free(pcopy);
        goto fail;
    }
    QSub* subs = (QSub*)calloc((size_t)np + 1, sizeof(QSub));
    for (int i = 0; i < np; i++) {
        snprintf(subs[i].key, sizeof(subs[i].key), ":%s", pnames[i]);
        subs[i].val = strdup(args[i]);
    }
    free(pcopy);
    int tn = 0;
    EnlngTable* snap = enlngdb_copy_tables(db, &tn);
    char* body = strdup(pr->body);                  /* the procedure could be dropped by its own statements */
    bool ok = q_run_text(db, body, subs, np, print_output);
    free(body);
    if (!ok && snap) {
        enlngdb_restore_tables(db, snap, tn);
        snap = NULL;
        q_print_error(print_output, "the procedure stopped at an error, so everything it did was taken back", "");
    }
    if (snap) enlngdb_free_tables(snap, tn);
    q_free_subs(subs, np);
    for (int i = 0; i < nargs; i++) free(args[i]);
    free(args);
    return ok;
fail:
    for (int i = 0; i < nargs; i++) free(args[i]);
    free(args);
    q_print_error(print_output, err, "");
    return false;
}

/* raise "message": stops the statement (inside a trigger or procedure, takes it back) */
static bool q_raise(const char* stmt, bool print_output) {
    const char* p = q_ws(stmt + 5);
    size_t n = strlen(p);
    char msg[400];
    if (n >= 2 && (p[0] == '"' || p[0] == '\'') && p[n - 1] == p[0]) snprintf(msg, sizeof(msg), "%.*s", (int)(n - 2 < sizeof(msg) - 1 ? n - 2 : sizeof(msg) - 1), p + 1);
    else snprintf(msg, sizeof(msg), "%.390s", *p ? p : "raised");
    q_print_error(print_output, msg, "");
    return false;
}

/* What a statement does to the database, by its first words:
 * 0 reads only; 1 changes rows or tables and can be taken back with 'undo'; 2 any other change. */
static int q_stmt_kind(const char* st) {
    while (isspace((unsigned char)*st)) st++;
    while (str_starts_with_ci(st, "please ") || str_starts_with_ci(st, "kindly ")) { st += 7; while (isspace((unsigned char)*st)) st++; }
    static const char* reads[] = {"find ", "select ", "fetch ", "get ", "show ", "describe ", "explain ", "count ", "display ",
                                  "type ", "preview ", "export ", NULL};
    static const char* undoable[] = {"delete ", "remove ", "update ", "in ", "change ", "modify ", "truncate ", "drop table ",
                                     "drop column ", "drop view ", "drop index ", "alter ", "rename ", "import ", NULL};
    if (str_ci_cmp(st, "undo") == 0 || str_ci_cmp(st, "show tables") == 0 || str_ci_cmp(st, "show databases") == 0 || str_ci_cmp(st, "show views") == 0) return 0;
    if (str_starts_with_ci(st, "with ") && !str_starts_with_ci(st, "with recursive ") && strstr(st, " as ") == NULL) return 2;
    if (str_starts_with_ci(st, "with ")) return 0;
    for (int i = 0; reads[i]; i++) if (str_starts_with_ci(st, reads[i])) return 0;
    for (int i = 0; undoable[i]; i++) if (str_starts_with_ci(st, undoable[i])) return 1;
    return 2;
}



/* only statements that add, change or delete rows set triggers off (a call does so through its own statements) */
static bool q_fires_triggers(const char* st) {
    st = q_ws(st);
    while (str_starts_with_ci(st, "please ") || str_starts_with_ci(st, "kindly ")) st = q_ws(st + 7);
    static const char* verbs[] = {"insert ", "update ", "change ", "modify ", "delete ", "remove ", "in ", "import ", NULL};
    for (int i = 0; verbs[i]; i++) if (str_starts_with_ci(st, verbs[i])) return true;
    return false;
}

/* the self-check of undo writes what it found to stderr, and to the file ENLNGDB_UNDO_LOG names */
static void q_undo_log(const char* what, const char* why, const char* statement) {
    if (strcmp(what, "OK") != 0) fprintf(stderr, "UNDO-CHECK %s (%s): %s\n", what, why, statement);
    const char* path = getenv("ENLNGDB_UNDO_LOG");
    FILE* f = path && *path ? fopen(path, "a") : NULL;
    if (f) { fprintf(f, "UNDO-CHECK %s (%s): %.200s\n", what, why, statement); fclose(f); }
}


/* ---- Users, rights, and statements run for the server ------------------------------------------------ */

/* SHA-256 (FIPS 180-4), for the hash of a password */
typedef struct { uint32_t h[8]; uint64_t len; unsigned char buf[64]; size_t n; } QSha;

static const uint32_t q_sha_k[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

#define Q_ROR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void q_sha_block(QSha* s, const unsigned char* p) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) w[i] = ((uint32_t)p[4 * i] << 24) | ((uint32_t)p[4 * i + 1] << 16) | ((uint32_t)p[4 * i + 2] << 8) | (uint32_t)p[4 * i + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = Q_ROR(w[i - 15], 7) ^ Q_ROR(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = Q_ROR(w[i - 2], 17) ^ Q_ROR(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->h[0], b = s->h[1], c = s->h[2], d = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (Q_ROR(e, 6) ^ Q_ROR(e, 11) ^ Q_ROR(e, 25)) + ((e & f) ^ (~e & g)) + q_sha_k[i] + w[i];
        uint32_t t2 = (Q_ROR(a, 2) ^ Q_ROR(a, 13) ^ Q_ROR(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        h = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d; s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void q_sha_init(QSha* s) {
    static const uint32_t h0[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    memcpy(s->h, h0, sizeof(h0));
    s->len = 0;
    s->n = 0;
}

static void q_sha_add(QSha* s, const unsigned char* p, size_t n) {
    s->len += n;
    while (n > 0) {
        size_t k = 64 - s->n < n ? 64 - s->n : n;
        memcpy(s->buf + s->n, p, k);
        s->n += k; p += k; n -= k;
        if (s->n == 64) { q_sha_block(s, s->buf); s->n = 0; }
    }
}

static void q_sha_end(QSha* s, unsigned char out[32]) {
    uint64_t bits = s->len * 8;
    unsigned char pad = 0x80;
    q_sha_add(s, &pad, 1);
    unsigned char zero = 0;
    while (s->n != 56) q_sha_add(s, &zero, 1);
    unsigned char lenb[8];
    for (int i = 0; i < 8; i++) lenb[i] = (unsigned char)(bits >> (56 - 8 * i));
    q_sha_add(s, lenb, 8);
    for (int i = 0; i < 8; i++) { out[4 * i] = (unsigned char)(s->h[i] >> 24); out[4 * i + 1] = (unsigned char)(s->h[i] >> 16); out[4 * i + 2] = (unsigned char)(s->h[i] >> 8); out[4 * i + 3] = (unsigned char)s->h[i]; }
}

static void q_hmac(const unsigned char* key, size_t kn, const unsigned char* msg, size_t mn, unsigned char out[32]) {
    unsigned char k[64] = {0}, ip[64], op[64];
    if (kn > 64) { QSha s; q_sha_init(&s); q_sha_add(&s, key, kn); q_sha_end(&s, k); }
    else memcpy(k, key, kn);
    for (int i = 0; i < 64; i++) { ip[i] = k[i] ^ 0x36; op[i] = k[i] ^ 0x5c; }
    unsigned char inner[32];
    QSha s;
    q_sha_init(&s); q_sha_add(&s, ip, 64); q_sha_add(&s, msg, mn); q_sha_end(&s, inner);
    q_sha_init(&s); q_sha_add(&s, op, 64); q_sha_add(&s, inner, 32); q_sha_end(&s, out);
}

/* PBKDF2 with HMAC-SHA-256, one block of 32 bytes */
static void q_pbkdf2(const char* password, const unsigned char* salt, size_t sn, int rounds, unsigned char out[32]) {
    unsigned char msg[64];
    size_t mn = sn < 60 ? sn : 60;
    memcpy(msg, salt, mn);
    msg[mn] = 0; msg[mn + 1] = 0; msg[mn + 2] = 0; msg[mn + 3] = 1;
    unsigned char u[32], t[32];
    size_t pn = strlen(password);
    q_hmac((const unsigned char*)password, pn, msg, mn + 4, u);
    memcpy(t, u, 32);
    for (int i = 1; i < rounds; i++) {
        q_hmac((const unsigned char*)password, pn, u, 32, u);
        for (int j = 0; j < 32; j++) t[j] ^= u[j];
    }
    memcpy(out, t, 32);
}

void enlngdb_sha256(const void* data, size_t n, unsigned char out[32]) {
    QSha s;
    q_sha_init(&s);
    q_sha_add(&s, (const unsigned char*)data, n);
    q_sha_end(&s, out);
}

void enlngdb_hmac_sha256(const unsigned char* key, size_t kn, const unsigned char* msg, size_t mn, unsigned char out[32]) {
    q_hmac(key, kn, msg, mn, out);
}

void enlngdb_pbkdf2_sha256(const char* password, const unsigned char* salt, size_t sn, int rounds, unsigned char out[32]) {
    q_pbkdf2(password, salt, sn, rounds, out);
}

#define Q_PASSWORD_ROUNDS 60000


static EnlngUser* q_find_user(const EnlngDatabase* db, const char* name) {
    for (int i = 0; name && i < db->user_count; i++) if (str_ci_cmp(db->users[i].name, name) == 0) return &db->users[i];
    return NULL;
}

bool enlngdb_has_users(const EnlngDatabase* db) { return db && db->user_count > 0; }

bool enlngdb_login(const EnlngDatabase* db, const char* user, const char* password, bool* admin) {
    const EnlngUser* u = db ? q_find_user(db, user) : NULL;
    unsigned char h[32];
    /* the work is done for an unknown name too, so the time does not tell which names exist */
    static const unsigned char nosalt[16] = {0};
    q_pbkdf2(password ? password : "", u ? u->salt : nosalt, 16, u ? u->rounds : Q_PASSWORD_ROUNDS, h);
    unsigned char diff = u ? 0 : 1;
    for (int i = 0; i < 32; i++) diff |= (unsigned char)(h[i] ^ (u ? u->hash[i] : 0));
    if (admin) *admin = u && u->admin;
    return diff == 0;
}

static bool q_set_password(EnlngUser* u, const char* password, char* err, size_t en) {
    if (strlen(password) < 8) { snprintf(err, en, "a password needs at least 8 characters"); return false; }
    if (!enlngdb_random_bytes(u->salt, sizeof(u->salt))) { snprintf(err, en, "this computer gave no random numbers for the salt of the password"); return false; }
    u->rounds = Q_PASSWORD_ROUNDS;
    q_pbkdf2(password, u->salt, sizeof(u->salt), u->rounds, u->hash);
    return true;
}

/* the text in quotes after a word, like password "x"; NULL if none (the caller frees it) */
static char* q_quoted_after(const char* s, const char* word) {
    const char* p = q_find_word(s, word);
    if (!p) return NULL;
    p = q_ws(p + strlen(word));
    if (*p != '"' && *p != '\'') return NULL;
    char q = *p++;
    const char* e = strchr(p, q);
    if (!e) return NULL;
    return q_trim_dup(p, e);
}

static bool q_proc_exists(const EnlngDatabase* db, const char* name) {
    for (int i = 0; i < db->proc_count; i++) if (str_ci_cmp(db->procs[i].name, name) == 0) return true;
    return false;
}

static bool q_user_admin_only(bool print_output, const char* what) {
    if (q_session_user && !q_session_admin) {
        char m[200];
        snprintf(m, sizeof(m), "only an admin may %s", what);
        q_print_error(print_output, m, "");
        return false;
    }
    return true;
}

/* create user NAME password "..." [admin] */
static bool q_create_user(EnlngDatabase* db, const char* stmt, bool print_output) {
    if (!q_user_admin_only(print_output, "make users")) return false;
    char w[64], name[ENLNGDB_MAX_NAME];
    const char* p = q_wordat(stmt, w, sizeof(w));
    p = q_wordat(p, w, sizeof(w));
    p = q_wordat(p, name, sizeof(name));
    char err[300] = "";
    char* pw = q_quoted_after(p, "password");
    if (!name[0] || !q_valid_name(name)) snprintf(err, sizeof(err), "write: create user NAME password \"at least 8 characters\" [admin]");
    else if (q_find_user(db, name)) snprintf(err, sizeof(err), "there is already a user called '%s' (alter user %s password \"...\" changes the password)", name, name);
    else if (!pw) snprintf(err, sizeof(err), "a user needs a password in quotes: create user %s password \"...\"", name);
    bool admin = q_find_word(p, "admin") != NULL && (!pw || q_find_word(p, "admin") > q_find_word(p, "password") + 8 + strlen(pw) + 2);
    EnlngUser u;
    memset(&u, 0, sizeof(u));
    if (!err[0]) {
        snprintf(u.name, sizeof(u.name), "%s", name);
        u.admin = admin;
        q_set_password(&u, pw, err, sizeof(err));
    }
    free(pw);
    if (err[0]) { q_print_error(print_output, err, ""); return false; }
    EnlngUser* grown = (EnlngUser*)realloc(db->users, sizeof(EnlngUser) * (size_t)(db->user_count + 1));
    if (!grown) { q_print_error(print_output, "out of memory", ""); return false; }
    db->users = grown;
    db->users[db->user_count++] = u;
    if (print_output) printf("Query OK, user '%s' made%s. Only a salted hash of the password is kept.\n\n", name, admin ? " (an admin: may do everything)" : "; grant it what it may do");
    return true;
}

/* alter user NAME password "..." (a user may change their own) */
static bool q_alter_user(EnlngDatabase* db, const char* stmt, bool print_output) {
    char w[64], name[ENLNGDB_MAX_NAME];
    const char* p = q_wordat(stmt, w, sizeof(w));
    p = q_wordat(p, w, sizeof(w));
    p = q_wordat(p, name, sizeof(name));
    EnlngUser* u = q_find_user(db, name);
    if (!u) { q_print_error(print_output, "there is no user with this name", "See them with: show users"); return false; }
    if (q_session_user && !q_session_admin && str_ci_cmp(q_session_user, u->name) != 0) { q_print_error(print_output, "only an admin may change the password of another user", ""); return false; }
    char err[300] = "";
    char* pw = q_quoted_after(p, "password");
    if (!pw) snprintf(err, sizeof(err), "write: alter user %s password \"...\"", u->name);
    else q_set_password(u, pw, err, sizeof(err));
    free(pw);
    if (err[0]) { q_print_error(print_output, err, ""); return false; }
    if (print_output) printf("Query OK, the password of '%s' was changed.\n\n", u->name);
    return true;
}

static bool q_drop_user(EnlngDatabase* db, const char* stmt, bool print_output) {
    if (!q_user_admin_only(print_output, "drop users")) return false;
    char w[64], name[ENLNGDB_MAX_NAME];
    const char* p = q_wordat(stmt, w, sizeof(w));
    p = q_wordat(p, w, sizeof(w));
    q_wordat(p, name, sizeof(name));
    EnlngUser* u = q_find_user(db, name);
    if (!u) { q_print_error(print_output, "there is no user with this name", "See them with: show users"); return false; }
    if (q_session_user && str_ci_cmp(q_session_user, u->name) == 0) { q_print_error(print_output, "a user cannot drop themselves while signed in", ""); return false; }
    char gone[ENLNGDB_MAX_NAME];
    snprintf(gone, sizeof(gone), "%s", u->name);
    int k = (int)(u - db->users);
    for (int i = k; i < db->user_count - 1; i++) db->users[i] = db->users[i + 1];
    db->user_count--;
    int g = 0;
    for (int i = 0; i < db->grant_count; i++) if (str_ci_cmp(db->grants[i].user, gone) != 0) db->grants[g++] = db->grants[i];
    db->grant_count = g;
    if (print_output) printf("Query OK, user '%s' dropped, with what it was granted.\n\n", gone);
    return true;
}

static const char* q_right_names(unsigned int r, char* buf, size_t n) {
    buf[0] = '\0';
    const char* names[] = {"select", "insert", "update", "delete", "execute"};
    for (int i = 0; i < 5; i++) {
        if (!(r & (1u << i))) continue;
        size_t l = strlen(buf);
        snprintf(buf + l, n - l, "%s%s", l ? ", " : "", names[i]);
    }
    return buf;
}

/* grant select, insert ... on TABLE|*|procedure P to USER  /  revoke ... on ... from USER */
static bool q_grant(EnlngDatabase* db, const char* stmt, bool print_output, bool give) {
    if (!q_user_admin_only(print_output, give ? "grant rights" : "revoke rights")) return false;
    char err[300] = "";
    const char* on = q_find_word(stmt, "on");
    const char* to = q_find_word(on ? on : stmt, give ? "to" : "from");
    unsigned int rights = 0;
    if (!on || !to) snprintf(err, sizeof(err), "write: %s select, insert, update, delete (or all) on TABLE %s USER", give ? "grant" : "revoke", give ? "to" : "from");
    /* the rights: the words between grant/revoke and on, with or without commas */
    if (!err[0]) {
        const char* from = q_ws(stmt + (give ? 5 : 6));
        size_t len = on > from ? (size_t)(on - from) : 0;
        char* list = (char*)malloc(len + 1);
        if (!list) snprintf(err, sizeof(err), "out of memory");
        else {
            memcpy(list, from, len);
            list[len] = '\0';
            for (char* c = list; *c; c++) if (*c == ',') *c = ' ';
            for (char* w = strtok(list, " \t\r\n"); w && !err[0]; w = strtok(NULL, " \t\r\n")) {
                if (!str_ci_cmp(w, "select") || !str_ci_cmp(w, "read") || !str_ci_cmp(w, "find")) rights |= ENLNGDB_RIGHT_SELECT;
                else if (!str_ci_cmp(w, "insert") || !str_ci_cmp(w, "add")) rights |= ENLNGDB_RIGHT_INSERT;
                else if (!str_ci_cmp(w, "update") || !str_ci_cmp(w, "change")) rights |= ENLNGDB_RIGHT_UPDATE;
                else if (!str_ci_cmp(w, "delete") || !str_ci_cmp(w, "remove")) rights |= ENLNGDB_RIGHT_DELETE;
                else if (!str_ci_cmp(w, "execute") || !str_ci_cmp(w, "call")) rights |= ENLNGDB_RIGHT_EXECUTE;
                else if (!str_ci_cmp(w, "all") || !str_ci_cmp(w, "privileges")) rights |= ENLNGDB_RIGHT_SELECT | ENLNGDB_RIGHT_INSERT | ENLNGDB_RIGHT_UPDATE | ENLNGDB_RIGHT_DELETE;
                else if (str_ci_cmp(w, "and") != 0) snprintf(err, sizeof(err), "'%s' is not a right: they are select, insert, update, delete, all and execute", w);
            }
            free(list);
        }
    }
    char obj[ENLNGDB_MAX_NAME] = "", user[ENLNGDB_MAX_NAME] = "";
    int is_proc = 0;
    if (!err[0]) {
        char w[64];
        const char* p = q_wordat(on + 2, w, sizeof(w));
        if (!str_ci_cmp(w, "procedure")) { is_proc = 1; p = q_wordat(p, obj, sizeof(obj)); }
        else if (!str_ci_cmp(w, "table")) p = q_wordat(p, obj, sizeof(obj));
        else if (!str_ci_cmp(w, "all")) { snprintf(obj, sizeof(obj), "*"); p = q_wordat(p, w, sizeof(w)); }
        else snprintf(obj, sizeof(obj), "%s", w);
        q_wordat(to + (give ? 2 : 4), user, sizeof(user));
        if (!rights) snprintf(err, sizeof(err), "name the rights: select, insert, update, delete, all or execute");
        else if (is_proc && rights != ENLNGDB_RIGHT_EXECUTE) snprintf(err, sizeof(err), "on a procedure the right is 'execute'");
        else if (!is_proc && (rights & ENLNGDB_RIGHT_EXECUTE)) snprintf(err, sizeof(err), "'execute' is a right on a procedure: %s execute on procedure NAME %s USER", give ? "grant" : "revoke", give ? "to" : "from");
        else if (is_proc && !q_proc_exists(db, obj)) snprintf(err, sizeof(err), "there is no procedure called '%s'", obj);
        else if (!is_proc && strcmp(obj, "*") != 0 && !enlngdb_get_table(db, obj)) snprintf(err, sizeof(err), "there is no table called '%s'", obj);
        else if (!q_find_user(db, user)) snprintf(err, sizeof(err), "there is no user called '%s' (make one with: create user %s password \"...\")", user, user);
    }
    if (err[0]) { q_print_error(print_output, err, ""); return false; }
    snprintf(user, sizeof(user), "%s", q_find_user(db, user)->name);
    EnlngGrant* g = NULL;
    for (int i = 0; i < db->grant_count && !g; i++)
        if (!str_ci_cmp(db->grants[i].user, user) && db->grants[i].is_proc == is_proc && !strcmp(db->grants[i].object, obj)) g = &db->grants[i];
    if (give) {
        if (!g) {
            EnlngGrant* grown = (EnlngGrant*)realloc(db->grants, sizeof(EnlngGrant) * (size_t)(db->grant_count + 1));
            if (!grown) { q_print_error(print_output, "out of memory", ""); return false; }
            db->grants = grown;
            g = &db->grants[db->grant_count++];
            memset(g, 0, sizeof(*g));
            snprintf(g->user, sizeof(g->user), "%s", user);
            snprintf(g->object, sizeof(g->object), "%s", obj);
            g->is_proc = is_proc;
        }
        g->rights |= rights;
    } else if (g) {
        g->rights &= ~rights;
        if (!g->rights) {
            int k = (int)(g - db->grants);
            for (int i = k; i < db->grant_count - 1; i++) db->grants[i] = db->grants[i + 1];
            db->grant_count--;
        }
    }
    char rn[80];
    if (print_output) printf("Query OK, %s %s %s on %s%s%s.\n\n", user, give ? "may now" : "may no longer", q_right_names(rights, rn, sizeof(rn)),
                             is_proc ? "procedure " : "", strcmp(obj, "*") == 0 ? "every table" : obj, give ? "" : " (unless another grant allows it)");
    return true;
}

static bool q_show_users(EnlngDatabase* db, bool print_output) {
    if (!q_user_admin_only(print_output, "list the users")) return false;
    if (!print_output) return true;
    if (db->user_count == 0) { printf("No users. Make one with: create user NAME password \"...\" admin\n\n"); return true; }
    static char cells[256][6][130];
    int n = 0;
    for (int i = 0; i < db->user_count && n < 256; i++) {
        snprintf(cells[n][0], 130, "%s", db->users[i].name);
        snprintf(cells[n][1], 130, "%s", db->users[i].admin ? "yes" : "no");
        n++;
    }
    const char* heads[] = {"User", "Admin"};
    q_show_text_table(heads, 2, cells, n);
    return true;
}

static bool q_show_grants(EnlngDatabase* db, const char* stmt, bool print_output) {
    char who[ENLNGDB_MAX_NAME] = "";
    const char* f = q_find_word(stmt, "for");
    if (f) q_wordat(f + 3, who, sizeof(who));
    if (q_session_user && !q_session_admin) {
        if (who[0] && str_ci_cmp(who, q_session_user) != 0) { q_print_error(print_output, "only an admin may see the rights of another user", ""); return false; }
        snprintf(who, sizeof(who), "%s", q_session_user);
    }
    if (!print_output) return true;
    static char cells[256][6][130];
    int n = 0;
    for (int i = 0; i < db->grant_count && n < 256; i++) {
        const EnlngGrant* g = &db->grants[i];
        if (who[0] && str_ci_cmp(g->user, who) != 0) continue;
        snprintf(cells[n][0], 130, "%s", g->user);
        snprintf(cells[n][1], 130, "%s%s", g->is_proc ? "procedure " : "", strcmp(g->object, "*") == 0 ? "every table" : g->object);
        q_right_names(g->rights, cells[n][2], 130);
        n++;
    }
    if (n == 0) { printf("No grants%s%s.\n\n", who[0] ? " for " : "", who); return true; }
    const char* heads[] = {"User", "On", "May"};
    q_show_text_table(heads, 3, cells, n);
    return true;
}

static unsigned int q_rights_of(const EnlngDatabase* db, const char* user, const char* object, int is_proc) {
    unsigned int r = 0;
    for (int i = 0; i < db->grant_count; i++) {
        const EnlngGrant* g = &db->grants[i];
        if (str_ci_cmp(g->user, user) != 0 || g->is_proc != is_proc) continue;
        if (strcmp(g->object, object) == 0 || (!is_proc && strcmp(g->object, "*") == 0)) r |= g->rights;
    }
    return r;
}

/* May the signed-in user run this statement? Reading needs 'select' on every table named in it, an insert, update
   or delete needs that right on the first table named (the one it changes) and 'select' on the others, call needs
   'execute'; making, changing and dropping tables, users and rights is for an admin. Statements that triggers and
   procedures run are not checked again (they run with the rights of whoever made them). */
static bool q_allowed(EnlngDatabase* db, const char* stmt, char* err, size_t en) {
    const EnlngUser* u = q_find_user(db, q_session_user);
    if (!u) { snprintf(err, en, "the user '%s' no longer exists", q_session_user); return false; }
    const char* st = q_ws(stmt);
    while (str_starts_with_ci(st, "please ") || str_starts_with_ci(st, "kindly ")) st = q_ws(st + 7);
    if (str_starts_with_ci(st, "preview ")) st = q_ws(st + 8);
    if (str_starts_with_ci(st, "use ") || str_starts_with_ci(st, "create database") || str_starts_with_ci(st, "drop database")) {
        snprintf(err, en, "the server serves the database '%s' only", db->name);
        return false;
    }
    if (str_starts_with_ci(st, "import ") || str_starts_with_ci(st, "export ") || str_starts_with_ci(st, "backup ") || str_starts_with_ci(st, "restore ")) {
        if (u->admin) return true;
        snprintf(err, en, "only an admin may import, export, back up or restore: it reads and writes files on the server's computer");
        return false;
    }
    if (u->admin) return true;
    static const char* anyone[] = {"begin", "start transaction", "commit", "end transaction", "rollback", "savepoint ", "release ", "undo",
                                   "raise ", "show tables", "show views", "show grants", "show databases", "alter user ", "type ", NULL};
    for (int i = 0; anyone[i]; i++) if (str_starts_with_ci(st, anyone[i]) || str_ci_cmp(st, anyone[i]) == 0) return true;
    unsigned int need = 0;
    const char* verb = "";
    static const char* reads[] = {"find ", "select ", "fetch ", "get ", "show ", "describe ", "explain ", "count ", "display ", "with ", NULL};
    for (int i = 0; reads[i] && !need; i++) if (str_starts_with_ci(st, reads[i])) { need = ENLNGDB_RIGHT_SELECT; verb = "read"; }
    if (str_starts_with_ci(st, "show triggers") || str_starts_with_ci(st, "show procedures") || str_starts_with_ci(st, "show users")) {
        snprintf(err, en, "only an admin may list the users, triggers and procedures");
        return false;
    }
    if (!need) {
        if (str_starts_with_ci(st, "insert ")) { need = ENLNGDB_RIGHT_INSERT; verb = "insert into"; }
        else if (str_starts_with_ci(st, "update ") || str_starts_with_ci(st, "change ") || str_starts_with_ci(st, "modify ") || str_starts_with_ci(st, "in ")) { need = ENLNGDB_RIGHT_UPDATE; verb = "update"; }
        else if (str_starts_with_ci(st, "delete ") || str_starts_with_ci(st, "remove ") || str_starts_with_ci(st, "truncate ")) { need = ENLNGDB_RIGHT_DELETE; verb = "delete from"; }
        else if (str_starts_with_ci(st, "call ")) {
            char name[ENLNGDB_MAX_NAME] = "";
            const char* p = q_ws(st + 5);
            size_t k = 0;
            while (q_word_char(*p) && k + 1 < sizeof(name)) name[k++] = *p++;
            name[k] = '\0';
            if (q_rights_of(db, u->name, name, 1) & ENLNGDB_RIGHT_EXECUTE) return true;
            snprintf(err, en, "%s may not call the procedure '%s' (an admin can: grant execute on procedure %s to %s)", u->name, name, name, u->name);
            return false;
        }
    }
    if (!need) {
        snprintf(err, en, "only an admin may make, change or drop tables, views, indexes, triggers, procedures, users and rights; %s may read and change rows as granted", u->name);
        return false;
    }
    /* the tables named in the statement; the first is the one that changes */
    QLex* L = (QLex*)malloc(sizeof(QLex));
    if (!L) { snprintf(err, en, "out of memory"); return false; }
    q_lex(L, st);
    const EnlngTable* seen[64];
    int ns = 0;
    for (int i = 0; i < L->n && ns < 64; i++) {
        /* a name in quotes counts too: the query reads from "secret" as from secret */
        if (L->t[i].kind == QT_SYM || L->t[i].kind == QT_END) continue;
        char name[ENLNGDB_MAX_NAME];
        const char* tx = L->t[i].text;
        if (L->t[i].kind == QT_STR) {
            size_t tl = strlen(tx);
            snprintf(name, sizeof(name), "%.*s", tl >= 2 ? (int)(tl - 2) : 0, tx + 1);      /* without its quotes */
        } else {
            snprintf(name, sizeof(name), "%s", tx);
        }
        char* dot = strchr(name, '.');
        if (dot) *dot = '\0';
        const EnlngTable* t = enlngdb_get_table(db, name);
        if (!t) continue;
        bool dup = false;
        for (int k = 0; k < ns && !dup; k++) dup = seen[k] == t;
        if (!dup) seen[ns++] = t;
    }
    q_lex_free(L);
    if (need != ENLNGDB_RIGHT_SELECT && ns == 0) {
        snprintf(err, en, "only an admin may add a table; %s can %s tables that exist and were granted", u->name, verb);
        return false;
    }
    for (int k = 0; k < ns; k++) {
        unsigned int want = (k == 0 && need != ENLNGDB_RIGHT_SELECT) ? need : ENLNGDB_RIGHT_SELECT;
        if (q_rights_of(db, u->name, seen[k]->name, 0) & want) continue;
        char rn[40];
        snprintf(err, en, "%s may not %s '%s' (an admin can: grant %s on %s to %s)", u->name, want == ENLNGDB_RIGHT_SELECT ? "read" : verb, seen[k]->name,
                 q_right_names(want, rn, sizeof(rn)), seen[k]->name, u->name);
        return false;
    }
    return true;
}

char* enlngdb_run_as(EnlngDatabase* db, const char* user, int session, const char* script, int* failed) {
    const char* was_user = q_session_user;
    bool was_admin = q_session_admin;
    int was_session = q_session_id;
    const EnlngUser* u = user ? q_find_user(db, user) : NULL;
    q_session_user = u ? u->name : NULL;
    q_session_admin = !u || u->admin;
    q_session_id = session;
    int was_holding = q_holding;
    size_t from = q_hold_len;
    q_holding = 1;
    int count = enlngdb_execute_script(db, script, true);
    q_holding = was_holding;
    size_t n = q_hold_len - from;
    char* out = (char*)malloc(n + 1);
    if (out) { memcpy(out, q_hold + from, n); out[n] = '\0'; }
    q_hold_len = from;
    q_session_user = was_user;
    q_session_admin = was_admin;
    q_session_id = was_session;
    if (failed) *failed = count < 0 ? -count : 0;
    return out;
}

/* one statement, of any length: it is copied, because reading it changes the text */
static bool q_execute_statement(EnlngDatabase* db, const char* statement, bool print_output);

/* `a name` (in backticks, outside quotes): the backticks go, and each space becomes ENLNGDB_NAME_SPACE. NULL when
   the statement has no backticks; *err when a name in them is not right. free() the result. */
static char* q_unquote_names(const char* s, char* err, size_t en) {
    if (!strchr(s, '`')) return NULL;
    char* out = (char*)malloc(strlen(s) + 1);
    size_t k = 0;
    char q = 0;
    for (const char* p = s; *p; p++) {
        if (q) { out[k++] = *p; if (*p == q) q = 0; continue; }
        if (*p == '"' || *p == '\'') { q = *p; out[k++] = *p; continue; }
        if (*p != '`') { out[k++] = *p; continue; }
        const char* end = strchr(p + 1, '`');
        if (!end) { snprintf(err, en, "a name in backticks has no closing backtick: %.40s", p); free(out); return NULL; }
        const char* a = p + 1;
        while (a < end && *a == ' ') a++;
        const char* b = end;
        while (b > a && b[-1] == ' ') b--;
        if (a == b) { snprintf(err, en, "a name in backticks is empty"); free(out); return NULL; }
        if (b - a >= ENLNGDB_MAX_NAME) { snprintf(err, en, "the name `%.*s` is longer than %d characters", (int)(b - a), a, ENLNGDB_MAX_NAME - 1); free(out); return NULL; }
        for (const char* c = a; c < b; c++) {
            if (*c == ' ') { if (out[k - 1] != ENLNGDB_NAME_SPACE) out[k++] = ENLNGDB_NAME_SPACE; continue; }    /* one space for many */
            if (!(isalnum((unsigned char)*c) || *c == '_' || (unsigned char)*c >= 0x80)) {
                snprintf(err, en, "a name in backticks may have letters, digits, _ and spaces, and `%.*s` has '%c'", (int)(b - a), a, *c);
                free(out);
                return NULL;
            }
            out[k++] = *c;
        }
        p = end;
    }
    out[k] = '\0';
    return out;
}

bool enlngdb_execute_statement(EnlngDatabase* db, const char* statement, bool print_output) {
    if (!db || !statement) return false;
    char err[200] = "";
    char* plain = q_unquote_names(statement, err, sizeof(err));
    if (err[0]) { q_print_error(print_output, err, "Write a name with spaces like this: `order details`."); return false; }
    bool ok = q_execute_statement(db, plain ? plain : statement, print_output);
    free(plain);
    return ok;
}

static bool q_execute_statement(EnlngDatabase* db, const char* statement, bool print_output) {
    if (!db || !statement) return false;
    if (db->locked && q_depth == 0) {
        const char* st = q_ws(statement);
        if (!str_starts_with_ci(st, "use ") && !str_starts_with_ci(st, "type ") && !str_starts_with_ci(st, "show databases")) {
            char e2[300], hint[300];
            if (q_lock_reason == 4) {
                snprintf(e2, sizeof(e2), "the database '%s' was not opened: its file is not a database this program can read", db->name);
                snprintf(hint, sizeof(hint), "Nothing runs on it, and nothing is written. Put back a copy of the file from before, or move the file away.");
            } else if (q_lock_reason == 3) {
                snprintf(e2, sizeof(e2), "the database '%s' was not opened: the log of its changes (.edb-wal) is damaged", db->name);
                snprintf(hint, sizeof(hint), "Nothing runs on it, and nothing is written. Without the log (move it away) it opens as it was at its last full save.");
            } else {
                snprintf(e2, sizeof(e2), "the database '%s' is encrypted and was not opened", db->name);
                snprintf(hint, sizeof(hint), "Open it with: use database %s with password \"...\"  (or set ENLNGDB_DB_PASSWORD).", db->name);
            }
            q_print_error(print_output, e2, hint);
            return false;
        }
    }
    if (q_depth == 0 && (str_starts_with_ci(q_ws(statement), "encrypt database") || str_starts_with_ci(q_ws(statement), "decrypt database"))) {
        bool on = str_starts_with_ci(q_ws(statement), "encrypt");
        bool bad = false;
        char* pw = on ? q_password_part(statement, &bad) : NULL;
        if (on && (!pw || bad)) {
            q_wipe(pw);
            q_print_error(print_output, "write the password in quotes: encrypt database with password \"...\"", "");
            return false;
        }
        if (on && strlen(pw) < 8) {
            q_wipe(pw);
            q_print_error(print_output, "the password needs at least 8 characters", "");
            return false;
        }
        if (q_session_user && !q_session_admin) {
            q_wipe(pw);
            q_print_error(print_output, "only an admin may encrypt or decrypt the database", "");
            return false;
        }
        bool ok = enlngdb_set_password(db, on ? pw : NULL);
        q_wipe(pw);
        if (!ok) { q_print_error(print_output, "the system gave no random bytes for the salt", "Nothing was changed."); return false; }
        q_changed = true;
        if (print_output) {
            if (on) printf("Query OK, database '%s' is written encrypted from now on (ChaCha20-Poly1305, the key made from the password with PBKDF2). Without the password the file cannot be read, and a lost password cannot be found again. (0.01 ms)\n\n", db->name);
            else printf("Query OK, database '%s' is written without encryption from now on. (0.01 ms)\n\n", db->name);
        }
        return true;
    }
    if (q_depth == 0 && !q_reads_only(statement)) q_changed = true;
    if (q_session_user && q_depth == 0) {
        const char* st = q_ws(statement);
        /* 'use database' of the database the server serves: nothing to do */
        if (str_starts_with_ci(st, "use database ") || str_starts_with_ci(st, "use ")) {
            char name[ENLNGDB_MAX_NAME] = "";
            const char* p = q_ws(st + (str_starts_with_ci(st, "use database ") ? 13 : 4));
            size_t k = 0;
            while (*p && !isspace((unsigned char)*p) && *p != ';' && k + 1 < sizeof(name)) name[k++] = *p++;
            name[k] = '\0';
            if (str_ci_cmp(name, db->name) == 0) {
                if (print_output) printf("Database changed to '%s'.\n\n", db->name);
                return true;
            }
        }
        char err[400] = "";
        if (!q_allowed(db, statement, err, sizeof(err))) {
            q_print_error(print_output, err, "Nothing was changed.");
            return false;
        }
    }
    char* line = strdup(statement);
    if (!line) { q_print_error(print_output, "out of memory while reading the statement", ""); return false; }
    int kind = q_stmt_kind(statement);
    enlngdb_change_hook = q_jr_hook;
    enlngdb_journal_free = q_jr_free;
    enlngdb_txn_hooks = &q_txn_hooks;
    enlngdb_value_hash = q_val_hash;
    /* a statement that can be undone keeps records of what it changes (statements inside it add to them) */
    bool top = q_depth == 0;
    QJournal* jr = NULL;
    unsigned long long mut_at_start = enlngdb_mutations;
    if (top && kind != 0) {
        jr = (QJournal*)calloc(1, sizeof(QJournal));
        if (jr) { jr->db = db; jr->session = q_session_id; q_jr = jr; }
    }
    static int undo_check = -1;
    if (undo_check < 0) { const char* e = getenv("ENLNGDB_UNDO_CHECK"); undo_check = e && e[0] == '1'; }
    int check_n = 0;
    EnlngTable* check_before = jr && undo_check ? enlngdb_copy_tables(db, &check_n) : NULL;
    q_depth++;
    q_idx_kept = false;
    /* with triggers, the tables are kept as they were, to find the rows the statement changed (and to take it back) */
    EnlngTable* tsnap = NULL;
    int tn = 0;
    bool is_upd = false;
    if (db->trigger_count > 0 && kind != 0 && q_fires_triggers(statement)) {
        const char* sw = q_ws(statement);
        is_upd = str_starts_with_ci(sw, "update ") || str_starts_with_ci(sw, "change ") || str_starts_with_ci(sw, "modify ") || str_starts_with_ci(sw, "in ");
        tsnap = enlngdb_copy_tables(db, &tn);
    }
    int was_holding = q_holding;
    size_t hold_from = q_hold_len;
    if (tsnap && print_output && !q_holding) q_holding = 1;   /* the statement's own output waits for its triggers */
    bool ok = q_execute_line(db, line, print_output);
    bool held = tsnap && print_output && !was_holding;
    if (held) q_holding = 0;
    if (held && !ok) { fwrite(q_hold + hold_from, 1, q_hold_len - hold_from, stdout); q_hold_len = hold_from; held = false; }
    if (tsnap) {
        if (ok) {
            char failed[ENLNGDB_MAX_NAME] = "";
            q_last_error[0] = '\0';
            if (!q_fire_triggers(db, tsnap, tn, is_upd, failed, sizeof(failed))) {
                ok = false;
                char why[400];
                snprintf(why, sizeof(why), "%s", q_last_error[0] ? q_last_error : "a statement of the trigger failed");
                enlngdb_restore_tables(db, tsnap, tn);          /* the statement and what the triggers did are taken back */
                tsnap = NULL;
                if (held || was_holding) { q_hold_len = hold_from; held = false; }      /* its "rows changed" line is not shown */
                if (print_output) printf("ERROR: the trigger '%s' stopped this statement: %s.\n       Nothing was changed.\n\n", failed, why);
            }
        }
        if (tsnap) enlngdb_free_tables(tsnap, tn);
    }
    if (held) { fwrite(q_hold + hold_from, 1, q_hold_len - hold_from, stdout); q_hold_len = hold_from; }
    if (kind != 0) enlngdb_mutations++;         /* lookup indexes made earlier are now out of date */
    if (q_just_opened && top) { q_just_opened = false; enlngdb_loaded_at = enlngdb_mutations; }  /* 'use' opened a file: its indexes are good */
    if (q_idx_kept) { q_idx_kept = false; enlngdb_mutations--; }   /* ... except those an update has vouched for */
    free(line);
    q_depth--;
    if (top) q_jr = NULL;
    if (jr && !jr->broken && ok) {
        /* lookup indexes of what the statement did not change stay good */
        QJClass* cls = (QJClass*)malloc(sizeof(QJClass));
        if (cls) { q_jr_classify(jr, false, cls); q_idx_keep_by(cls, jr, db, mut_at_start); free(cls); }
    }
    if (jr && kind == 2) {
        if (check_before && !jr->broken && !jr->no_keep) {
            EnlngDatabase* copy = enlngdb_copy(db);
            char why[200] = "";
            bool fit = copy && q_jr_unwind(jr, copy, 0, false, false);
            if (!fit) snprintf(why, sizeof(why), "a record did not fit");
            else if (!q_tables_same(copy->tables, copy->table_count, check_before, check_n, why, sizeof(why))) fit = false;
            q_undo_log(fit ? "OK" : "FAILED", why, statement);
            enlngdb_free(copy);
        } else if (check_before && ok) {
            q_undo_log("OK", "not followed: indexes are made again", statement);
        }
        if (ok && db->txn_journal) qt_take(db, jr, false);
        q_jr_free(jr);
        jr = NULL;
        if (ok && db->journal) {
            /* a later change: going back past it would lose it */
            q_jr_free(db->journal);
            db->journal = NULL;
        }
    }
    if (jr) {
        if (ok && !jr->broken) {
            if (check_before) {
                /* self-check (ENLNGDB_UNDO_CHECK=1): the records, taken back on a copy, give the tables as they were */
                EnlngDatabase* copy = enlngdb_copy(db);
                char why[200] = "";
                bool fit = copy && q_jr_unwind(jr, copy, 0, false, false);
                if (!fit) snprintf(why, sizeof(why), "a record did not fit");
                else if (!q_tables_same(copy->tables, copy->table_count, check_before, check_n, why, sizeof(why))) fit = false;
                q_undo_log(fit ? "OK" : "FAILED", why, statement);
                enlngdb_free(copy);
            }
            /* the last change that 'undo' takes back */
            if (db->journal) q_jr_free(db->journal);
            db->journal = jr;
            const char* st = statement;
            while (isspace((unsigned char)*st)) st++;
            snprintf(db->undo_what, sizeof(db->undo_what), "%.150s%s", st, strlen(st) > 150 ? "..." : "");
            if (db->txn_journal) {
                /* inside a transaction the records belong to it; 'undo' takes back the last statement from there */
                qt_take(db, jr, true);
                q_jr_free(jr);
                db->journal = NULL;
            }
        } else {
            if (ok && db->txn_journal) qt_take(db, jr, false);      /* a broken record makes the transaction say so */
            if (ok) {
                /* made in a way the records cannot follow: there is nothing to go back to */
                if (check_before) q_undo_log("BROKEN", "", statement);
                if (db->journal) q_jr_free(db->journal);
                db->journal = NULL;
                snprintf(db->undo_what, sizeof(db->undo_what), "!");
            }
            q_jr_free(jr);
        }
    }
    if (check_before) enlngdb_free_tables(check_before, check_n);
    return ok;
}

/* ---- preview <statement>: what it would change, shown, and then nothing kept ---- */

/* the cells of a row with every column, missing ones as null (a copy) */
static EnlngVal* q_full_row(const EnlngRow* r, int ncols) {
    EnlngVal* v = q_row_new(ncols);
    for (int c = 0; c < ncols; c++) v[c] = c < r->cell_count ? enlng_copy_val(&r->cells[c]) : enlng_null();
    return v;
}

static void q_preview_rows(const EnlngTable* t, const char* what, const EnlngRow* rows, const size_t* which, size_t n) {
    printf("%s %lu row(s) of '%s':\n", what, (unsigned long)n, t->name);
    QSet* S = qs_new();
    S->ncols = t->col_count;
    for (int c = 0; c < t->col_count; c++) snprintf(S->names[c], sizeof(S->names[0]), "%s", t->columns[c].name);
    (void)rows;
    for (size_t i = 0; i < n; i++) q_set_add(S, q_full_row(enlngdb_row(t, which[i]), t->col_count));
    q_show_set(S, 0, true);
    q_set_free(S);
}

static bool q_same_columns(const EnlngTable* a, const EnlngTable* b) {
    if (a->col_count != b->col_count) return false;
    for (int c = 0; c < a->col_count; c++) if (strcmp(a->columns[c].name, b->columns[c].name) != 0) return false;
    return true;
}

static bool q_row_cells_same(const EnlngRow* a, const EnlngRow* b, int ncols) {
    for (int c = 0; c < ncols; c++) {
        EnlngVal na = enlng_null(), nb = enlng_null();
        const EnlngVal* x = c < a->cell_count ? &a->cells[c] : &na;
        const EnlngVal* y = c < b->cell_count ? &b->cells[c] : &nb;
        if (!q_rows_same(x, y, 1)) return false;
    }
    return true;
}

static void q_preview_diff(const EnlngDatabase* before, const EnlngDatabase* after) {
    bool any = false;
    for (int i = 0; i < before->table_count; i++) {
        const EnlngTable* b = &before->tables[i];
        const EnlngTable* a = NULL;
        for (int k = 0; k < after->table_count; k++) if (strcmp(after->tables[k].name, b->name) == 0) a = &after->tables[k];
        if (!a) { printf("would drop table '%s' (%lu rows)\n\n", b->name, (unsigned long)b->row_count); any = true; continue; }
        if (!q_same_columns(a, b)) {
            printf("the columns of '%s' would be:", a->name);
            for (int c = 0; c < a->col_count; c++) printf(" %s", a->columns[c].name);
            printf(" (now:");
            for (int c = 0; c < b->col_count; c++) printf(" %s", b->columns[c].name);
            printf(")\n\n");
            any = true;
            continue;
        }
        size_t nb = b->row_count, na = a->row_count;
        size_t* gone = (size_t*)malloc((nb + 1) * sizeof(size_t));
        size_t* changed = (size_t*)malloc((nb + 1) * sizeof(size_t));
        size_t ngone = 0, nchanged = 0, from_new = nb;
        if (na < nb) {
            /* rows were taken away; the rest keep their order */
            size_t j = 0;
            for (size_t r = 0; r < nb; r++) {
                if (j < na && q_row_cells_same(&(*enlngdb_row(b, r)), &(*enlngdb_row(a, j)), b->col_count)) j++;
                else gone[ngone++] = r;
            }
            for (; j < na; j++) changed[nchanged++] = j;      /* left over: rows that are different now */
            from_new = na;
        } else {
            for (size_t r = 0; r < nb; r++) if (!q_row_cells_same(&(*enlngdb_row(b, r)), &(*enlngdb_row(a, r)), b->col_count)) changed[nchanged++] = r;
        }
        if (ngone) { q_preview_rows(b, "would delete", b->rowv, gone, ngone); any = true; }
        if (nchanged) {
            q_preview_rows(b, "would change", b->rowv, changed, nchanged);
            q_preview_rows(a, "  ... into these", a->rowv, changed, nchanged);
            any = true;
        }
        if (na > from_new) {
            size_t* added = (size_t*)malloc((na - from_new + 1) * sizeof(size_t));
            for (size_t r = from_new; r < na; r++) added[r - from_new] = r;
            q_preview_rows(a, "would add", a->rowv, added, na - from_new);
            free(added);
            any = true;
        }
        free(gone);
        free(changed);
    }
    for (int k = 0; k < after->table_count; k++) {
        bool was = false;
        for (int i = 0; i < before->table_count; i++) was = was || strcmp(before->tables[i].name, after->tables[k].name) == 0;
        if (!was) { printf("would create table '%s' (%lu rows)\n\n", after->tables[k].name, (unsigned long)after->tables[k].row_count); any = true; }
    }
    if (!any) printf("nothing would change.\n\n");
}

static bool q_preview(EnlngDatabase* db, const char* stmt, bool print_output) {
    const char* inner = stmt + 8;
    while (isspace((unsigned char)*inner)) inner++;
    static const char* not_these[] = {"use ", "create database ", "drop database ", "backup ", "restore ", "begin", "start transaction", "commit", "end transaction",
                                      "rollback", "savepoint ", "release ", "undo", "preview ", "export ", "create trigger ", "create procedure ", "create user ", "alter user ", "drop user ", "grant ", "revoke ",
                                      "drop trigger ", "drop procedure ", NULL};
    for (int i = 0; not_these[i]; i++) {
        if (str_starts_with_ci(inner, not_these[i])) {
            q_print_error(print_output, "preview works for statements that change rows or tables: insert, update, delete, truncate, alter, drop table, import", "");
            return false;
        }
    }
    if (q_stmt_kind(inner) == 0) {
        q_print_error(print_output, "this statement changes nothing, so there is nothing to preview; run it as it is", "");
        return false;
    }
    EnlngDatabase* before = enlngdb_copy(db);
    if (!before) { q_print_error(print_output, "out of memory", ""); return false; }
    void* kept_undo = db->journal;
    char kept_what[160];
    snprintf(kept_what, sizeof(kept_what), "%s", db->undo_what);
    db->journal = NULL;
    if (print_output) printf("PREVIEW of: %s\n\n", inner);
    bool was_preview = q_in_preview;
    q_in_preview = true;
    bool ok = enlngdb_execute_statement(db, inner, print_output);
    q_in_preview = was_preview;
    if (ok && print_output) q_preview_diff(before, db);
    enlngdb_restore(db, before);
    if (db->journal) q_jr_free(db->journal);
    db->journal = kept_undo;
    snprintf(db->undo_what, sizeof(db->undo_what), "%s", kept_what);
    if (print_output) printf("PREVIEW only: nothing was changed. Run it without 'preview' to do it.\n\n");
    return ok;
}

static bool q_undo(EnlngDatabase* db, bool print_output) {
    if (q_depth > 1) {
        q_print_error(print_output, "'undo' cannot be used inside a trigger or a procedure", "");
        return false;
    }
    if (db->txn_journal) {
        QTxn* t = (QTxn*)db->txn_journal;
        if (!t->stmt_undoable) {
            q_print_error(print_output, "there is nothing to undo. 'undo' takes back the last update, delete, truncate, alter, drop or import, as long as nothing else changed after it", "");
            return false;
        }
        if (t->session != q_session_id) {
            q_print_error(print_output, "the last change was made by another user of the server, so it is not yours to undo", "");
            return false;
        }
        if (!qt_back_to(db, t->stmt_mark)) {
            q_print_error(print_output, "undo could not put every change back; the database may be partly undone", "");
            return false;
        }
        if (print_output) printf("Query OK, undone: %s\n\n", db->undo_what);
        db->undo_what[0] = '\0';
        return true;
    }
    if (!db->journal && db->undo_what[0] == '!') {
        q_print_error(print_output, "the last change cannot be undone: it was made in a way that 'undo' cannot follow", "Use 'begin' ... 'rollback' for it, or 'preview' first");
        return false;
    }
    if (!db->journal) {
        q_print_error(print_output, "there is nothing to undo. 'undo' takes back the last update, delete, truncate, alter, drop or import, as long as nothing else changed after it", "");
        return false;
    }
    QJournal* j = (QJournal*)db->journal;
    if (j->session != q_session_id) {
        q_print_error(print_output, "the last change was made by another user of the server, so it is not yours to undo", "");
        return false;
    }
    db->journal = NULL;
    QJClass* cls = (QJClass*)malloc(sizeof(QJClass));
    if (cls) q_jr_classify(j, true, cls);
    unsigned long long valid_at = enlngdb_mutations;
    bool fit = q_jr_unwind(j, db, 0, true, true);
    if (cls && fit) q_idx_keep_by(cls, NULL, db, valid_at);
    free(cls);
    q_jr_free(j);
    if (!fit) {
        q_print_error(print_output, "undo could not put every change back; the database may be partly undone", "");
        return false;
    }
    if (print_output) printf("Query OK, undone: %s\n\n", db->undo_what);
    db->undo_what[0] = '\0';
    return true;
}


/* ---- backup and restore ----
 *   backup database to "shop-2026-11-12.edb" [confirmed]       (confirmed: when that file is there already)
 *   restore database from "shop-2026-11-12.edb" [with password "..."] confirmed
 * A backup is a whole database file of its own, made from the database as it is now. A restore makes the open
 * database what the file holds; the database's file is written at the end of the script, as after any change. */
static bool q_same_file_name(const char* a, const char* b) {
    while (a[0] == '.' && (a[1] == '/' || a[1] == '\\')) a += 2;
    while (b[0] == '.' && (b[1] == '/' || b[1] == '\\')) b += 2;
    return str_ci_cmp(a, b) == 0;
}

/* the path in quotes after 'to' or 'from'; *rest is what comes after it */
static bool q_backup_path(const char* stmt, const char* word, char* path, size_t n, const char** rest) {
    const char* w = q_find_word(stmt, word);
    return w && q_quoted_path(w + strlen(word), path, n, rest);
}

static bool q_backup(EnlngDatabase* db, const char* stmt, bool print_output) {
    char path[512], err[700];
    const char* rest = NULL;
    if (!q_backup_path(stmt, "to", path, sizeof(path), &rest)) {
        q_print_error(print_output, "write the file in quotes after 'to': backup database to \"shop-backup.edb\"", "");
        return false;
    }
    while (isspace((unsigned char)*rest)) rest++;
    bool confirmed = false;
    if (str_starts_with_ci(rest, "confirmed")) { confirmed = true; rest += 9; while (isspace((unsigned char)*rest)) rest++; }
    if (*rest) { snprintf(err, sizeof(err), "I don't understand '%s' after the file name", rest); q_print_error(print_output, err, ""); return false; }
    if (db->locked) { q_print_error(print_output, "this database was not opened, so there is nothing to back up", ""); return false; }
    if (db->txn) { q_print_error(print_output, "a transaction is open; 'commit' or 'rollback' it first, so the backup is of a finished state", ""); return false; }
    char own[300], own_wal[310];
    snprintf(own, sizeof(own), "%s.edb", db->name);
    snprintf(own_wal, sizeof(own_wal), "%s.edb-wal", db->name);
    size_t pl = strlen(path);
    if (q_same_file_name(path, own) || q_same_file_name(path, own_wal) || (pl > 4 && str_ci_cmp(path + pl - 4, ".tmp") == 0) ||
        (pl > 5 && str_ci_cmp(path + pl - 5, ".lock") == 0) || (pl > 4 && str_ci_cmp(path + pl - 4, "-wal") == 0)) {
        snprintf(err, sizeof(err), "'%s' is the database's own file (or one it uses); a backup goes to a file of its own", path);
        q_print_error(print_output, err, "For example: backup database to \"shop-backup.edb\"");
        return false;
    }
    if (q_file_there(path) && !confirmed && !q_in_preview) {
        if (print_output) {
            printf("REFUSED: the file '%s' is there already, and the backup would write over it.\n", path);
            printf("         Nothing was changed. To go ahead, add the word 'confirmed':\n");
            printf("         backup database to \"%s\" confirmed\n\n", path);
        }
        snprintf(q_last_error, sizeof(q_last_error), "the file '%s' is there already", path);
        return false;
    }
    if (!enlngdb_backup_file(db, path)) {
        snprintf(err, sizeof(err), "the backup could not be written to '%s'", path);
        q_print_error(print_output, err, "Nothing was written there; the database is as it was.");
        return false;
    }
    if (print_output) {
        size_t rows = 0;
        int tables = 0;
        for (int t = 0; t < db->table_count; t++) if (!db->tables[t].is_temp) { tables++; rows += db->tables[t].row_count; }
        printf("Query OK, database '%s' backed up to '%s': %d table(s), %zu row(s)%s. (0.02 ms)\n", db->name, path, tables, rows,
               db->encrypted ? ", encrypted with the database's password" : "");
        printf("       To bring it back: restore database from \"%s\" confirmed\n\n", path);
    }
    return true;
}

static bool q_restore(EnlngDatabase* db, const char* stmt, bool print_output) {
    char path[512], err[700];
    const char* rest = NULL;
    if (!q_backup_path(stmt, "from", path, sizeof(path), &rest)) {
        q_print_error(print_output, "write the file in quotes after 'from': restore database from \"shop-backup.edb\" confirmed", "");
        return false;
    }
    bool bad = false;
    char* pw = q_password_part(stmt, &bad);
    if (bad) { q_print_error(print_output, "write the password in quotes: restore database from \"f.edb\" with password \"...\" confirmed", ""); return false; }
    const char* ends = stmt + strlen(stmt);
    while (ends > stmt && isspace((unsigned char)ends[-1])) ends--;
    bool confirmed = ends - stmt >= 9 && str_ci_cmp(ends - 9, "confirmed") == 0;
    if (db->txn) { q_wipe(pw); q_print_error(print_output, "a transaction is open; 'commit' or 'rollback' it before a restore", ""); return false; }
    char own[300];
    snprintf(own, sizeof(own), "%s.edb", db->name);
    if (q_same_file_name(path, own)) { q_wipe(pw); q_print_error(print_output, "that is the database's own file; restore from a backup", ""); return false; }
    if (!q_file_there(path)) {
        q_wipe(pw);
        snprintf(err, sizeof(err), "there is no file '%s'", path);
        q_print_error(print_output, err, "Nothing was changed.");
        return false;
    }
    if (!confirmed) {
        q_wipe(pw);
        if (print_output) {
            printf("REFUSED: a restore replaces everything in database '%s' (its tables, triggers, procedures and users) with what '%s' holds.\n", db->name, path);
            printf("         Nothing was changed. To go ahead, add the word 'confirmed':\n");
            printf("         restore database from \"%s\" confirmed\n", path);
            printf("         (to keep what is there now, make a backup first: backup database to \"%s-before-restore.edb\")\n\n", db->name);
        }
        snprintf(q_last_error, sizeof(q_last_error), "a restore needs the word 'confirmed'");
        return false;
    }
    const char* env = getenv("ENLNGDB_DB_PASSWORD");
    int why = enlngdb_restore_file(db, path, pw ? pw : (env && *env ? env : NULL));
    q_wipe(pw);
    if (why != 0) {
        if (why == 1) snprintf(err, sizeof(err), "'%s' is encrypted, and no password was given", path);
        else if (why == 2) snprintf(err, sizeof(err), "the password of '%s' is wrong (or the file was changed)", path);
        else if (why == -1) snprintf(err, sizeof(err), "there is no file '%s'", path);
        else if (enlngdb_load_newer[0]) snprintf(err, sizeof(err), "'%s' was written by a newer version of enlngdb (%s); update enlngdb to restore it", path, enlngdb_load_newer);
        else snprintf(err, sizeof(err), "'%s' is not a database this program can read (it is cut, damaged, or something else)", path);
        q_print_error(print_output, err, why == 1 ? "Add: with password \"...\"  (before 'confirmed'). Nothing was changed." : "Nothing was changed.");
        return false;
    }
    if (db->journal) { q_jr_free(db->journal); db->journal = NULL; }      /* 'undo' cannot reach back past a restore */
    db->undo_what[0] = '\0';
    q_changed = true;
    if (print_output) {
        size_t rows = 0;
        for (int t = 0; t < db->table_count; t++) rows += db->tables[t].row_count;
        printf("Query OK, database '%s' restored from '%s': %d table(s), %zu row(s). It is written to its file at the end of this script. (0.02 ms)\n\n",
               db->name, path, db->table_count, rows);
    }
    return true;
}

static bool q_execute_line(EnlngDatabase* db, char* line, bool print_output) {
    char* stmt = trim(line);
    // Remove trailing semicolon
    size_t slen = strlen(stmt);
    while (slen > 0 && stmt[slen - 1] == ';') {
        stmt[--slen] = '\0';
    }
    stmt = trim(stmt);
    // "please find ..." / "kindly find ...": the polite word is skipped
    while (str_starts_with_ci(stmt, "please ") || str_starts_with_ci(stmt, "kindly ")) stmt = trim(stmt + 7);
    if (strlen(stmt) == 0) return true;

    if (str_ci_cmp(stmt, "undo") == 0) return q_undo(db, print_output);
    if (str_starts_with_ci(stmt, "create user ")) return q_create_user(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "alter user ")) return q_alter_user(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "drop user ")) return q_drop_user(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "grant ")) return q_grant(db, stmt, print_output, true);
    if (str_starts_with_ci(stmt, "revoke ")) return q_grant(db, stmt, print_output, false);
    if (str_ci_cmp(stmt, "show users") == 0) return q_show_users(db, print_output);
    if (str_ci_cmp(stmt, "show grants") == 0 || str_starts_with_ci(stmt, "show grants ")) return q_show_grants(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "create trigger ")) return q_create_trigger(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "create procedure ")) return q_create_procedure(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "drop trigger ")) return q_drop_trigger(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "drop procedure ")) return q_drop_procedure(db, stmt, print_output);
    if (str_ci_cmp(stmt, "show triggers") == 0) return q_show_triggers(db, print_output);
    if (str_ci_cmp(stmt, "show procedures") == 0) return q_show_procedures(db, print_output);
    if (str_starts_with_ci(stmt, "call ")) return q_call(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "raise ") || str_ci_cmp(stmt, "raise") == 0) return q_raise(stmt, print_output);
    if (str_starts_with_ci(stmt, "preview ")) return q_preview(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "import ")) return q_import_csv(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "export ")) return q_export_csv(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "backup database ") || str_starts_with_ci(stmt, "backup to ")) return q_backup(db, stmt, print_output);
    if (str_starts_with_ci(stmt, "restore database ") || str_starts_with_ci(stmt, "restore from ")) return q_restore(db, stmt, print_output);

    // transactions
    if (str_ci_cmp(stmt, "begin") == 0 || str_ci_cmp(stmt, "begin transaction") == 0 || str_ci_cmp(stmt, "start transaction") == 0) {
        if (db->txn) { q_print_error(print_output, "a transaction is already open; 'commit' or 'rollback' it first", ""); return false; }
        if (!enlngdb_begin(db)) { q_print_error(print_output, "a transaction could not be started (out of memory)", ""); return false; }
        if (print_output) printf("Query OK, transaction started. 'commit' keeps what follows, 'rollback' undoes it.\n\n");
        return true;
    }
    if (str_ci_cmp(stmt, "commit") == 0 || str_ci_cmp(stmt, "commit transaction") == 0 || str_ci_cmp(stmt, "end transaction") == 0) {
        if (!db->txn) { q_print_error(print_output, "there is no open transaction to commit; start one with 'begin'", ""); return false; }
        enlngdb_commit(db);
        if (print_output) printf("Query OK, transaction committed.\n\n");
        return true;
    }
    if (str_starts_with_ci(stmt, "savepoint ") || str_starts_with_ci(stmt, "rollback to ") || str_starts_with_ci(stmt, "release ")) {
        /* savepoint a / rollback to [savepoint] a / release [savepoint] a */
        int what = str_starts_with_ci(stmt, "savepoint ") ? 0 : str_starts_with_ci(stmt, "rollback to ") ? 1 : 2;
        const char* p = stmt + (what == 0 ? 10 : what == 1 ? 12 : 8);
        while (isspace((unsigned char)*p)) p++;
        if (what != 0 && str_starts_with_ci(p, "savepoint ")) { p += 10; while (isspace((unsigned char)*p)) p++; }
        char name[64];
        size_t nl = strcspn(p, " \t");
        if (nl == 0 || nl >= sizeof(name) || p[nl + strspn(p + nl, " \t")] != '\0') {
            q_print_error(print_output, "write one name: savepoint before_fees, rollback to before_fees, release before_fees", "");
            return false;
        }
        memcpy(name, p, nl);
        name[nl] = '\0';
        if (!db->txn) { q_print_error(print_output, "savepoints live inside a transaction; start one with 'begin' first", ""); return false; }
        if (what == 0) {
            if (db->nsaves >= 16) { q_print_error(print_output, "a transaction can have at most 16 savepoints; 'release' one first", ""); return false; }
            if (!enlngdb_savepoint(db, name)) { q_print_error(print_output, "the savepoint could not be made (out of memory)", ""); return false; }
            if (print_output) printf("Query OK, savepoint '%s' made. 'rollback to %s' goes back to here.\n\n", name, name);
            return true;
        }
        bool ok = what == 1 ? enlngdb_rollback_to(db, name) : enlngdb_release(db, name);
        if (!ok) {
            char m[200];
            size_t k = (size_t)snprintf(m, sizeof(m), "there is no savepoint '%s'", name);
            if (db->nsaves) {
                k += (size_t)snprintf(m + k, sizeof(m) - k, "; the savepoints are:");
                for (int i = 0; i < db->nsaves && k < sizeof(m); i++) k += (size_t)snprintf(m + k, sizeof(m) - k, " %s", db->save_names[i]);
            }
            q_print_error(print_output, m, "");
            return false;
        }
        if (print_output) {
            if (what == 1) printf("Query OK, back at savepoint '%s': everything after it is undone. The transaction is still open.\n\n", name);
            else printf("Query OK, savepoint '%s' released; the changes after it are kept in the transaction.\n\n", name);
        }
        return true;
    }
    if (str_ci_cmp(stmt, "rollback") == 0 || str_ci_cmp(stmt, "rollback transaction") == 0) {
        if (!db->txn) { q_print_error(print_output, "there is no open transaction to roll back; start one with 'begin'", ""); return false; }
        enlngdb_rollback(db);
        if (print_output) printf("Query OK, transaction rolled back: everything since 'begin' is undone.\n\n");
        return true;
    }

    // 0. type enlngdb / type enlgdb
    if (str_starts_with_ci(stmt, "type enlngdb") || str_starts_with_ci(stmt, "type enlgdb")) {
        return true;
    }

    // display / print
    if (str_starts_with_ci(stmt, "display ") || str_starts_with_ci(stmt, "print ")) {
        const char* p = stmt + (str_starts_with_ci(stmt, "display ") ? 8 : 6);
        while (isspace((unsigned char)*p)) p++;
        char clean_msg[1024];
        strncpy(clean_msg, p, sizeof(clean_msg) - 1);
        clean_msg[sizeof(clean_msg) - 1] = '\0';
        char* msg = trim(clean_msg);
        size_t mlen = strlen(msg);
        if (mlen >= 2 && ((msg[0] == '"' && msg[mlen - 1] == '"') || (msg[0] == '\'' && msg[mlen - 1] == '\''))) {
            msg[mlen - 1] = '\0';
            msg++;
        }
        if (print_output) {
            printf("%s\n", msg);
        }
        return true;
    }

    // hint
    if (str_starts_with_ci(stmt, "hint ") || str_starts_with_ci(stmt, "hint:")) {
        return true;
    }

    // save database to "<filename>"
    if (str_starts_with_ci(stmt, "save database to ") || str_starts_with_ci(stmt, "save database ")) {
        const char* p = stmt + (str_starts_with_ci(stmt, "save database to ") ? 17 : 14);
        while (isspace((unsigned char)*p)) p++;
        char path_buf[256];
        strncpy(path_buf, p, sizeof(path_buf) - 1);
        path_buf[sizeof(path_buf) - 1] = '\0';
        char* path = trim(path_buf);
        size_t plen = strlen(path);
        if (plen >= 2 && ((path[0] == '"' && path[plen - 1] == '"') || (path[0] == '\'' && path[plen - 1] == '\''))) {
            path[plen - 1] = '\0';
            path++;
        }
        bool ok = enlngdb_save(db, path);
        if (ok && print_output) {
            printf("Database saved to '%s'. (0.02 ms)\n\n", path);
        }
        return ok;
    }

    // open database to "<filename>" / load database from "<filename>"
    if (str_starts_with_ci(stmt, "open database to ") || str_starts_with_ci(stmt, "open database ") || str_starts_with_ci(stmt, "load database from ")) {
        const char* p = stmt;
        if (str_starts_with_ci(p, "open database to ")) p += 17;
        else if (str_starts_with_ci(p, "open database ")) p += 14;
        else if (str_starts_with_ci(p, "load database from ")) p += 19;
        while (isspace((unsigned char)*p)) p++;
        char path_buf[256];
        strncpy(path_buf, p, sizeof(path_buf) - 1);
        path_buf[sizeof(path_buf) - 1] = '\0';
        char* path = trim(path_buf);
        size_t plen = strlen(path);
        if (plen >= 2 && ((path[0] == '"' && path[plen - 1] == '"') || (path[0] == '\'' && path[plen - 1] == '\''))) {
            path[plen - 1] = '\0';
            path++;
        }
        bool ok = enlngdb_load(db, path);
        if (ok && print_output) {
            printf("Database loaded from '%s'. (0.02 ms)\n\n", path);
        }
        if (!ok) {
            char m[400];
            snprintf(m, sizeof(m), "the file '%s' could not be opened as an EnlngDB database (it is missing, or it is not a .edb file)", path);
            q_print_error(print_output, m, "");
        }
        return ok;
    }

    // 1. show tables
    if (str_starts_with_ci(stmt, "show tables")) {
        if (print_output) enlngdb_print_tables(db);
        return true;
    }

    /* the zone in which a moment written without one is read */
    if (str_starts_with_ci(stmt, "set time zone ") || str_starts_with_ci(stmt, "set timezone ")) {
        const char* z = q_ws(stmt + (str_starts_with_ci(stmt, "set time zone ") ? 14 : 13));
        char zone[64];
        size_t k = 0;
        if (*z == '\'' || *z == '"') {
            char q = *z++;
            while (*z && *z != q && k + 1 < sizeof(zone)) zone[k++] = *z++;
        } else {
            while (*z && *z != ';' && k + 1 < sizeof(zone)) zone[k++] = *z++;
        }
        zone[k] = '\0';
        trim(zone);
        int zm;
        bool zl;
        if (!q_parse_zone(zone, &zm, &zl)) {
            char e2[200];
            snprintf(e2, sizeof(e2), "'%s' is not a zone: write UTC, local, or an offset like +05:30", zone);
            q_print_error(print_output, e2, "Names like Asia/Kolkata are not known: there is no list of them on every computer.");
            return false;
        }
        q_zone_min = zm;
        q_zone_local = zl;
        if (print_output) printf("Query OK, moments written without a zone are now read in %s. (0.01 ms)\n\n", zl ? "the computer's zone (local)" : zone);
        return true;
    }
    if (str_ci_cmp(q_ws(stmt), "show time zone") == 0 || str_ci_cmp(q_ws(stmt), "show timezone") == 0) {
        if (print_output) {
            char z[32];
            if (q_zone_local) snprintf(z, sizeof(z), "local");
            else if (q_zone_min == 0) snprintf(z, sizeof(z), "UTC");
            else snprintf(z, sizeof(z), "%c%02d:%02d", q_zone_min < 0 ? '-' : '+', abs(q_zone_min) / 60, abs(q_zone_min) % 60);
            printf("+-----------+\n| Time zone |\n+-----------+\n| %-9s |\n+-----------+\n1 row(s) in set (0.01 ms)\n\n", z);
        }
        return true;
    }

    // 2. show databases
    if (str_starts_with_ci(stmt, "show databases")) {
        /* every database file of this folder (and of tests/, where 'use database' also looks); through the
           server, only the database the client signed in to */
        enum { MAXDB = 512 };
        char (*names)[ENLNGDB_MAX_NAME] = (char (*)[ENLNGDB_MAX_NAME])calloc(MAXDB * 2, ENLNGDB_MAX_NAME);
        long long* sizes = (long long*)calloc(MAXDB * 2, sizeof(long long));
        const char* where[MAXDB * 2];
        int n = 0;
        if (!names || !sizes) { free(names); free(sizes); q_print_error(print_output, "out of memory", ""); return false; }
        if (!q_session_user) {
            n = enlngdb_list_files(".", ".edb", names, sizes, MAXDB);
            for (int i = 0; i < n; i++) where[i] = "";
            int m = enlngdb_list_files("tests", ".edb", names + n, sizes + n, MAXDB - 1);
            for (int i = n; i < n + m; i++) where[i] = "tests/";
            n += m;
        }
        bool open_listed = false;
        for (int i = 0; i < n; i++) if (!where[i][0] && str_ci_cmp(names[i], db->name) == 0) open_listed = true;
        if (!open_listed) {
            /* the open database, also before it was ever saved */
            memmove(names + 1, names, (size_t)n * ENLNGDB_MAX_NAME);
            memmove(sizes + 1, sizes, (size_t)n * sizeof(long long));
            memmove(where + 1, where, (size_t)n * sizeof(where[0]));
            snprintf(names[0], ENLNGDB_MAX_NAME, "%s", db->name);
            sizes[0] = -1;
            where[0] = "";
            n++;
        }
        if (print_output) {
            int w = 8;
            for (int i = 0; i < n; i++) { int l = (int)(strlen(names[i]) + strlen(where[i])); if (l > w) w = l; }
            printf("+-%.*s-+------+-----------+\n", w, "----------------------------------------------------------------------------------------------------------------------------------");
            printf("| %-*s | Open | Size      |\n", w, "Database");
            printf("+-%.*s-+------+-----------+\n", w, "----------------------------------------------------------------------------------------------------------------------------------");
            for (int i = 0; i < n; i++) {
                char full[160], size[32];
                snprintf(full, sizeof(full), "%s%s", where[i], names[i]);
                bool open = !where[i][0] && str_ci_cmp(names[i], db->name) == 0;
                if (sizes[i] < 0) snprintf(size, sizeof(size), "not saved");
                else if (sizes[i] < 1024 * 1024) snprintf(size, sizeof(size), "%.1f KB", sizes[i] / 1024.0);
                else snprintf(size, sizeof(size), "%.1f MB", sizes[i] / 1048576.0);
                printf("| %-*s | %-4s | %-9s |\n", w, full, open ? "yes" : "", size);
            }
            printf("+-%.*s-+------+-----------+\n", w, "----------------------------------------------------------------------------------------------------------------------------------");
            printf("%d row(s) in set (0.01 ms)\n\n", n);
        }
        free(names);
        free(sizes);
        return true;
    }

    // 3. use database <name> / use <name>
    if (str_starts_with_ci(stmt, "use database ")) {
        char dbname[64];
        if (sscanf(stmt + 13, "%63[^; \t\r\n]", dbname) == 1) {
            char* sc = strchr(dbname, ';');
            if (sc) *sc = '\0';
            trim(dbname);
            if (!q_leave_database(db, dbname, print_output)) return false;
            snprintf(db->name, sizeof(db->name), "%s", dbname);
            char edb_file[256];
            snprintf(edb_file, sizeof(edb_file), "%s.edb", dbname);
            FILE* testf = fopen(edb_file, "rb");
            if (!testf) {
                snprintf(edb_file, sizeof(edb_file), "tests/%s.edb", dbname);
                testf = fopen(edb_file, "rb");
            }
            if (!q_open_file(db, edb_file, testf != NULL, stmt, print_output)) return false;
            if (testf) fclose(testf);
            q_changed = false;
            if (print_output) {
                printf("Database changed to '%s'%s. (0.01 ms)\n\n", db->name, db->encrypted ? " (encrypted)" : "");
            }
            return true;
        }
    } else if (str_starts_with_ci(stmt, "use ")) {
        char dbname[64];
        if (sscanf(stmt + 4, "%63[^; \t\r\n]", dbname) == 1) {
            char* sc = strchr(dbname, ';');
            if (sc) *sc = '\0';
            trim(dbname);
            if (!q_leave_database(db, dbname, print_output)) return false;
            snprintf(db->name, sizeof(db->name), "%s", dbname);
            char edb_file[256];
            snprintf(edb_file, sizeof(edb_file), "%s.edb", dbname);
            FILE* testf = fopen(edb_file, "rb");
            if (!testf) {
                snprintf(edb_file, sizeof(edb_file), "tests/%s.edb", dbname);
                testf = fopen(edb_file, "rb");
            }
            if (!q_open_file(db, edb_file, testf != NULL, stmt, print_output)) return false;
            if (testf) fclose(testf);
            q_changed = false;
            if (print_output) {
                printf("Database changed to '%s'%s. (0.01 ms)\n\n", db->name, db->encrypted ? " (encrypted)" : "");
            }
            return true;
        }
    }

    // create database <name> [if not exists]
    if (str_starts_with_ci(stmt, "create database ")) {
        char name[64] = {0};
        bool if_not = strstr(stmt, "if not exist") != NULL || strstr(stmt, "IF NOT EXIST") != NULL;
        const char* p = stmt + 16;
        while (isspace((unsigned char)*p)) p++;
        if (str_starts_with_ci(p, "if not exists ")) p += 14;
        else if (str_starts_with_ci(p, "if not exist ")) p += 13;
        if (sscanf(p, "%63[^; \t\r\n]", name) != 1) { q_print_error(print_output, "expected a name: create database shop", ""); return false; }
        char path[256];
        if (q_db_file_exists(name, path, sizeof(path)) || strcmp(db->name, name) == 0) {
            if (if_not) { if (print_output) printf("Query OK, database '%s' already exists. (0.01 ms)\n\n", name); return true; }
            q_print_error(print_output, "a database with this name already exists", "Open it with: use database <name>");
            return false;
        }
        if (!q_leave_database(db, name, print_output)) return false;
        snprintf(db->name, sizeof(db->name), "%s", name);
        if (print_output) printf("Query OK, database '%s' created and now in use. (0.01 ms)\n\n", name);
        return true;
    }

    // drop database <name> confirmed
    if (str_starts_with_ci(stmt, "drop database ")) {
        char name[64] = {0};
        if (sscanf(stmt + 14, "%63[^; \t\r\n]", name) != 1) { q_print_error(print_output, "expected a name: drop database shop confirmed", ""); return false; }
        bool confirmed = strstr(stmt, " confirmed") != NULL || strstr(stmt, " CONFIRMED") != NULL;
        char path[256];
        bool has_file = q_db_file_exists(name, path, sizeof(path));
        bool is_open = strcmp(db->name, name) == 0;
        if (!has_file && !is_open) { q_print_error(print_output, "there is no database with this name", ""); return false; }
        if (!confirmed) {
            if (print_output) {
                printf("REFUSED: dropping database '%s' deletes all its tables and rows.\n", name);
                printf("         Nothing was changed. To go ahead, add the word 'confirmed':\n");
                printf("         drop database %s confirmed;\n\n", name);
            }
            return false;
        }
        if (has_file) {
            remove(path);
            char wal[300];
            snprintf(wal, sizeof(wal), "%s-wal", path);
            remove(wal);        /* its log of changes goes with it */
        }
        if (is_open) {
            enlngdb_clear(db);
            db->dropped = true;
        }
        if (print_output) printf("Query OK, database '%s' dropped. (0.02 ms)\n\n", name);
        return true;
    }

    // show indexes / show views / show columns from T
    if (str_starts_with_ci(stmt, "show indexes") || str_starts_with_ci(stmt, "show indices") || str_starts_with_ci(stmt, "show index")) {
        char only[64] = {0};
        const char* from = strstr(stmt, " from ");
        if (!from) from = strstr(stmt, " in ");
        if (from) sscanf(from + (from[1] == 'f' ? 6 : 4), "%63[^; \t\r\n]", only);
        return q_show_indexes(db, only, print_output);
    }
    if (str_starts_with_ci(stmt, "show views")) return q_show_views(db, print_output);
    if (str_starts_with_ci(stmt, "show columns ") || str_starts_with_ci(stmt, "show fields ")) {
        char name[64] = {0};
        const char* p = stmt + 13;
        if (str_starts_with_ci(p, "from ")) p += 5;
        else if (str_starts_with_ci(p, "in ")) p += 3;
        if (sscanf(p, "%63[^; \t\r\n]", name) != 1) { q_print_error(print_output, "write it like: show columns from student", ""); return false; }
        return q_describe(db, name, print_output);
    }
    if (str_starts_with_ci(stmt, "describe ") || str_starts_with_ci(stmt, "desc ")) {
        char name[64] = {0};
        const char* p = stmt + (str_starts_with_ci(stmt, "describe ") ? 9 : 5);
        if (str_starts_with_ci(p, "table ")) p += 6;
        if (sscanf(p, "%63[^; \t\r\n]", name) != 1) { q_print_error(print_output, "write it like: describe student", ""); return false; }
        return q_describe(db, name, print_output);
    }

    // 4. create table / view / index
    if (str_starts_with_ci(stmt, "create ")) {
        const char* p = stmt + 7;
        while (isspace((unsigned char)*p)) p++;
        if (str_starts_with_ci(p, "or replace view ") || str_starts_with_ci(p, "view ")) return q_create_view(db, stmt, print_output);
        if (str_starts_with_ci(p, "index ") || str_starts_with_ci(p, "unique index ")) return q_create_index(db, stmt, print_output);
        if (str_starts_with_ci(p, "table ") || str_starts_with_ci(p, "temporary table ") || str_starts_with_ci(p, "temp table ")) return q_create_table(db, stmt, print_output);
    }

    // 5. insert into <name> with ... / values (...) / find ...
    if (str_starts_with_ci(stmt, "insert ")) {
        const char* p = stmt + 7;
        while (isspace((unsigned char)*p)) p++;
        if (str_starts_with_ci(p, "record ")) p += 7;
        else if (str_starts_with_ci(p, "records ")) p += 8;
        else if (str_starts_with_ci(p, "row ")) p += 4;
        else if (str_starts_with_ci(p, "rows ")) p += 5;
        if (str_starts_with_ci(p, "into ")) {
            p += 5;
            while (isspace((unsigned char)*p)) p++;
            if (str_starts_with_ci(p, "table ")) p += 6;
            while (isspace((unsigned char)*p) ) p++;
            while (*p && !isspace((unsigned char)*p) && *p != '(') p++;
            while (isspace((unsigned char)*p)) p++;
            if (str_starts_with_ci(p, "with ") && (str_starts_with_ci(stmt, "insert into ") || str_starts_with_ci(stmt, "insert record into "))) return q_insert_with(db, stmt, print_output);
            return q_insert_values(db, stmt, print_output);
        }
    }

    // 6. find / fetch / select / get / show all records from, count records in, with ... find ..., explain ...
    if (str_starts_with_ci(stmt, "find ") || str_starts_with_ci(stmt, "fetch ") || str_starts_with_ci(stmt, "select ") ||
        str_starts_with_ci(stmt, "get ") || str_starts_with_ci(stmt, "show all ") || str_starts_with_ci(stmt, "count ") ||
        str_starts_with_ci(stmt, "with ")) {
        return run_query(db, stmt, print_output, false);
    }
    if (str_starts_with_ci(stmt, "explain ")) {
        const char* p = stmt + 8;
        while (isspace((unsigned char)*p)) p++;
        if (str_starts_with_ci(p, "plan ")) p += 5;
        return run_query(db, p, print_output, true);
    }

    // alter table <t> add [column] <c> ... / add column <c> to <t> ... / rename / modify
    // alter table <t> drop|delete|remove column <c>
    if (str_starts_with_ci(stmt, "alter table ") || str_starts_with_ci(stmt, "add column ")) {
        bool drop = false;
        bool ok = q_alter(db, stmt, print_output, &drop);
        if (!drop) return ok;
        char tname[64] = {0}, cname[64] = {0};
        char word[16] = {0}, word2[16] = {0};
        sscanf(stmt, "%*s %*s %63s %15s %15s %63s", tname, word, word2, cname);
        if (str_ci_cmp(word2, "column") != 0) snprintf(cname, sizeof(cname), "%s", word2);
        char del_stmt[256];
        snprintf(del_stmt, sizeof(del_stmt), "delete column %s from %s confirmed", cname, tname);   /* alter asked already */
        return enlngdb_execute_statement(db, del_stmt, print_output);
    }
    if (str_starts_with_ci(stmt, "rename table ") || str_starts_with_ci(stmt, "rename ")) {
        char a[64] = {0}, b[64] = {0};
        const char* p = stmt + (str_starts_with_ci(stmt, "rename table ") ? 13 : 7);
        if (sscanf(p, "%63s to %63[^; \t\r\n]", a, b) == 2) {
            char alter[256];
            snprintf(alter, sizeof(alter), "alter table %s rename to %s", a, b);
            bool drop = false;
            return q_alter(db, alter, print_output, &drop);
        }
        q_print_error(print_output, "write it like: rename table student to pupils", "");
        return false;
    }

    // truncate table <name> confirmed
    if (str_starts_with_ci(stmt, "truncate ")) return q_truncate(db, stmt, print_output);

    // drop view / drop index
    if (str_starts_with_ci(stmt, "drop view ")) {
        char name[64] = {0};
        sscanf(stmt + 10, "%63[^; \t\r\n]", name);
        EnlngTable* t = enlngdb_get_table(db, name);
        if (!t || !t->view_sql[0]) { q_print_error(print_output, t ? "this is a table, not a view; use 'drop table ... confirmed'" : "there is no view with this name", ""); return false; }
        enlngdb_drop_table(db, name, true);
        if (print_output) printf("Query OK, view '%s' dropped. (0.02 ms)\n\n", name);
        return true;
    }
    if (str_starts_with_ci(stmt, "drop index ")) {
        char name[64] = {0};
        sscanf(stmt + 11, "%63[^; \t\r\n]", name);
        for (int i = 0; i < db->table_count; i++) {
            EnlngTable* t = &db->tables[i];
            for (int k = 0; k < t->index_count; k++) {
                if (str_ci_cmp(t->indexes[k].name, name) != 0) continue;
                q_jr_meta(t);
                for (int j = k; j < t->index_count - 1; j++) t->indexes[j] = t->indexes[j + 1];
                t->index_count--;
                t->version++;
                if (print_output) printf("Query OK, index '%s' dropped. (0.02 ms)\n\n", name);
                return true;
            }
        }
        q_print_error(print_output, "there is no index with this name", "See them with: show indexes");
        return false;
    }

    // delete table <name> confirmed: another way to say drop table
    if (str_starts_with_ci(stmt, "delete table ") || str_starts_with_ci(stmt, "remove table ")) {
        char drop_stmt[1024];
        snprintf(drop_stmt, sizeof(drop_stmt), "drop table %s", stmt + 13);
        return enlngdb_execute_statement(db, drop_stmt, print_output);
    }

    // delete column <col> from <table>, or just: delete <col> from <table>
    if (str_starts_with_ci(stmt, "delete ") || str_starts_with_ci(stmt, "remove ") || str_starts_with_ci(stmt, "drop column ")) {
        const char* p = stmt + (str_starts_with_ci(stmt, "drop column ") ? 5 : 7);
        while (isspace((unsigned char)*p)) p++;
        bool said_column = str_starts_with_ci(p, "column ");
        if (said_column) p += 7;
        char col_name[64] = {0}, link[16] = {0}, tbl_name[64] = {0}, extra[16] = {0};
        int n = sscanf(p, "%63s %15s %63s %15s", col_name, link, tbl_name, extra);
        bool is_link = str_ci_cmp(link, "from") == 0 || str_ci_cmp(link, "in") == 0;
        bool is_row_word = str_ci_cmp(col_name, "records") == 0 || str_ci_cmp(col_name, "all") == 0 ||
                           str_ci_cmp(col_name, "from") == 0;
        bool ends_right = n == 3 || (n == 4 && str_ci_cmp(extra, "confirmed") == 0);
        if (ends_right && is_link && (said_column || !is_row_word)) {
            EnlngTable* tbl = enlngdb_get_table(db, tbl_name);
            if (!tbl) {
                if (print_output) print_missing_table(db, tbl_name);
                return false;
            }
            bool has_col = false;
            for (int c = 0; c < tbl->col_count; c++) has_col = has_col || str_ci_cmp(tbl->columns[c].name, col_name) == 0;
            if (has_col && n == 3) {
                char what[200], how[300];
                snprintf(what, sizeof(what), "deleting column '%s' takes its value out of every row of '%s'", col_name, tbl->name);
                snprintf(how, sizeof(how), "alter table %s drop column %s confirmed", tbl->name, col_name);
                if (q_mass_refused(print_output, what, how)) return false;
            }
            if (!enlngdb_delete_column(tbl, col_name)) {
                if (print_output) {
                    printf("ERROR: Table '%s' has no column called '%s'.\n", tbl_name, col_name);
                    printf("       Its columns are:");
                    for (int c = 0; c < tbl->col_count; c++) printf(" %s", tbl->columns[c].name);
                    printf("\n\n");
                }
                return false;
            }
            if (print_output) {
                printf("Query OK, column '%s' deleted from table '%s'. (0.02 ms)\n\n", col_name, tbl_name);
            }
            return true;
        }
    }

    // delete / remove records from <table> [where ...] [confirmed]
    if (str_starts_with_ci(stmt, "delete ") || str_starts_with_ci(stmt, "remove ")) return q_delete(db, stmt, print_output);

    // 8. drop table <name> confirmed
    if (str_starts_with_ci(stmt, "drop table ")) {
        char tbl_name[64];
        bool confirmed = (strstr(stmt, " confirmed") != NULL || strstr(stmt, " CONFIRMED") != NULL);
        if (sscanf(stmt + 11, "%63s", tbl_name) == 1) {
            EnlngTable* t = enlngdb_get_table(db, tbl_name);
            if (t && t->view_sql[0]) { q_print_error(print_output, "this is a view, not a table; use 'drop view <name>'", ""); return false; }
            if (!confirmed && t) {
                if (print_output) {
                    printf("REFUSED: dropping table '%s' deletes the table and all its rows.\n", tbl_name);
                    printf("         Nothing was changed. To go ahead, add the word 'confirmed':\n");
                    printf("         drop table %s confirmed;\n\n", tbl_name);
                }
                return false;
            }
            if (t) {
                for (int i = 0; i < db->table_count; i++) {
                    for (int c = 0; c < db->tables[i].col_count; c++) {
                        if (strcmp(db->tables[i].columns[c].ref_table, t->name) == 0 && &db->tables[i] != t) {
                            char msg[200];
                            snprintf(msg, sizeof(msg), "table '%s' cannot be dropped: %s.%s refers to it", tbl_name, db->tables[i].name, db->tables[i].columns[c].name);
                            q_print_error(print_output, msg, "Drop that table first, or the column that refers to it.");
                            return false;
                        }
                    }
                }
            }
            bool ok = enlngdb_drop_table(db, tbl_name, confirmed);
            if (ok && print_output) {
                printf("Query OK, table '%s' dropped successfully. (0.02 ms)\n\n", tbl_name);
            } else if (!ok && print_output && !t) {
                QRun R;
                memset(&R, 0, sizeof(R));
                R.db = db;
                R.print = true;
                q_missing(&R, tbl_name);
            }
            return ok;
        }
    }

    // 9. update / change / in <table_name> update/change/set
    if (str_starts_with_ci(stmt, "update ") || str_starts_with_ci(stmt, "change ") || str_starts_with_ci(stmt, "modify ") || str_starts_with_ci(stmt, "in ")) {
        return q_update(db, stmt, print_output);
    }

    if (print_output) {
        /* to the screen of a local program (its error stream), or into the answer a server sends its client */
#define QSE(...) do { if (q_holding) printf(__VA_ARGS__); else fprintf(stderr, __VA_ARGS__); } while (0)
        QSE("\n-- EnlngDB: statement not understood ----------------------------------\n");
                QSE("    1 | %s\n", stmt);
        QSE("      | ^\n\n");
        if (str_starts_with_ci(stmt, "create table")) {
            QSE("What: Incomplete 'create table' statement.\n");
            QSE("Why:  EnlngDB tables require column definitions after the 'with' keyword.\n\n");
            QSE("Suggestions:\n");
            QSE("  * Specify table columns, e.g.: create table users with id, name, email\n");
        } else if (str_starts_with_ci(stmt, "find") || str_starts_with_ci(stmt, "select")) {
            QSE("What: Malformed query statement.\n");
            QSE("Why:  EnlngDB queries require a target table specified via 'from <table>' or 'in <table>'.\n\n");
            QSE("Suggestions:\n");
            QSE("  * Add the source table, e.g.: find records from users\n");
            QSE("  * Or project columns: find user_id of users from users\n");
        } else if (str_starts_with_ci(stmt, "insert")) {
            QSE("What: Malformed 'insert' statement.\n");
            QSE("Why:  Records require target table and values specified via 'with' or 'values'.\n\n");
            QSE("Suggestions:\n");
            QSE("  * Insert key-value pairs: insert into users with id 1, name \"Aero\"\n");
        } else {
            QSE("What: Unrecognized or malformed database statement: '%s'\n", stmt);
            QSE("Why:  Statement does not match any valid conversational EnlngDB grammar.\n\n");
            QSE("Suggestions:\n");
            {
                static const char* verbs[] = {"find", "select", "insert", "update", "change", "delete", "remove", "truncate", "create", "drop",
                                              "alter", "describe", "show", "begin", "commit", "rollback", "explain", "preview", "undo",
                                              "import", "export", "savepoint", "release", "count", "with", "use", "rename", "call", "raise"};
                char first[64];
                size_t fl = 0;
                while (stmt[fl] && !isspace((unsigned char)stmt[fl]) && fl < sizeof(first) - 1) { first[fl] = stmt[fl]; fl++; }
                first[fl] = '\0';
                const char* guess = q_near(first, verbs, (int)(sizeof(verbs) / sizeof(verbs[0])));
                if (guess) QSE("  * Did you mean '%s'? (the statement starts with '%s')\n", guess, first);
            }
            QSE("  * A statement begins with one of: use database, show, describe, create, alter, drop, insert into, find, count, with, update, change, delete, truncate, preview, undo, import, export, begin, commit, rollback, explain, call\n");
            QSE("  * Comments start with '#' or '--' at the beginning of a line.\n");
            QSE("  * Every statement, with examples, is in the manual: enlngdb_manual.pdf (also at enlangg.site, Docs).\n");
        }
        QSE("------------------------------------------------------------------------\n\n");
    }
#undef QSE
    return false;
}

int enlngdb_execute_script(EnlngDatabase* db, const char* script_content, bool print_output) {
    if (!db || !script_content) return 0;
    char* copy = strdup(script_content);
    int executed = 0;
    int failed = 0;

    char* ptr = copy;
    while (*ptr) {
        while (*ptr && (isspace((unsigned char)*ptr) || *ptr == ';' || *ptr == '\n' || *ptr == '\r')) ptr++;
        if (!*ptr) break;

        // Skip comments starting with '#' or '--'
        if (*ptr == '#' || (ptr[0] == '-' && ptr[1] == '-')) {
            while (*ptr && *ptr != '\n' && *ptr != '\r') ptr++;
            continue;
        }

        char* stmt_start = ptr;
        bool in_q = false;
        char q_char = 0;
        int depth = 0;      /* a statement can go on past the end of a line inside brackets */
        /* a trigger or procedure holds several statements separated by ; and may go on over several lines */
        bool body_stmt = str_starts_with_ci(stmt_start, "create trigger ") || str_starts_with_ci(stmt_start, "create procedure ");

        while (*ptr) {
            if (!in_q && (*ptr == '"' || *ptr == '\'')) {
                in_q = true;
                q_char = *ptr;
            } else if (in_q && *ptr == q_char) {
                in_q = false;
            } else if (!in_q && (*ptr == '#' || (ptr[0] == '-' && ptr[1] == '-')) && (ptr == stmt_start || isspace((unsigned char)ptr[-1]))) {
                /* a comment at the end of a statement line: blanked out, the statement is what came before it */
                while (*ptr && *ptr != '\n' && *ptr != '\r') *ptr++ = ' ';
                continue;
            } else if (!in_q && *ptr == '(') {
                depth++;
            } else if (!in_q && *ptr == ')' && depth > 0) {
                depth--;
            } else if (!in_q && *ptr == ';' && !body_stmt) {
                break;
            } else if (!in_q && (*ptr == '\n' || *ptr == '\r')) {
                /* inside brackets the statement goes on when the line ends with '(' or ',' or the next one starts with ')' */
                bool goes_on = false;
                if (body_stmt) {
                    /* it goes on after a line that ends with ; or with the word as / do / begin */
                    const char* back = ptr;
                    while (back > stmt_start && isspace((unsigned char)back[-1])) back--;
                    if (back > stmt_start && back[-1] == ';') goes_on = true;
                    static const char* enders[] = {"as", "do", "begin", NULL};
                    for (int e = 0; enders[e] && !goes_on; e++) {
                        long el = (long)strlen(enders[e]);
                        if ((back - stmt_start) > el && !(isalnum((unsigned char)back[-el - 1]) || back[-el - 1] == '_')) {
                            long k = 0;
                            while (k < el && tolower((unsigned char)back[-el + k]) == enders[e][k]) k++;
                            if (k == el) goes_on = true;
                        }
                    }
                }
                if (depth > 0) {
                    const char* back = ptr;
                    while (back > stmt_start && isspace((unsigned char)back[-1])) back--;
                    const char* ahead = ptr;
                    while (*ahead && isspace((unsigned char)*ahead)) ahead++;
                    goes_on = (back > stmt_start && (back[-1] == '(' || back[-1] == ',')) || *ahead == ')';
                }
                if (!goes_on && !body_stmt && depth == 0) {
                    /* A statement written over several lines: it goes on when the next line starts with a word that
                       cannot start a statement (from, where, and, order by ...), as in
                           find name
                             from pets
                             where id is 1
                       An empty line always ends it. */
                    static const char* more[] = {"from", "where", "and", "or", "order", "group", "having", "limit", "offset", "join", "inner", "left",
                                                 "right", "full", "cross", "natural", "on", "values", "union", "intersect", "except", NULL};
                    const char* ahead = ptr;
                    if (*ahead == '\r') ahead++;
                    if (*ahead == '\n') ahead++;
                    while (*ahead == ' ' || *ahead == '\t') ahead++;
                    for (int m = 0; more[m] && !goes_on; m++) {
                        size_t ml = strlen(more[m]);
                        size_t k = 0;
                        while (k < ml && tolower((unsigned char)ahead[k]) == more[m][k]) k++;
                        if (k == ml && (ahead[ml] == ' ' || ahead[ml] == '\t' || ahead[ml] == '(' || ahead[ml] == '\r' || ahead[ml] == '\n')) goes_on = true;
                    }
                }
                if (!goes_on) break;
            }
            ptr++;
        }

        if (*ptr) {
            *ptr = '\0';
            ptr++;
        }

        // a newline inside brackets was kept: make it a space
        for (char* c = stmt_start; *c; c++) if (*c == '\n' || *c == '\r') *c = ' ';

        char* trimmed = trim(stmt_start);
        if (*trimmed && *trimmed != '#' && !(trimmed[0] == '-' && trimmed[1] == '-')) {
            if (enlngdb_execute_statement(db, trimmed, print_output)) {
                executed++;
            } else {
                failed++;
                if (q_stop_script) {
                    q_stop_script = false;
                    /* the database could not be opened: the statements after it were written for that database, and
                       must not run on the one that is open now */
                    if (print_output) printf("NOTE: the rest of the script was not run, because its database could not be opened.\n\n");
                    break;
                }
            }
        }
    }
    free(copy);
    return failed > 0 ? -failed : executed;
}

char* enlngdb_script_utf8(char* buf, size_t n) {
    unsigned char* u = (unsigned char*)buf;
    if (n >= 3 && u[0] == 0xEF && u[1] == 0xBB && u[2] == 0xBF) {
        memmove(buf, buf + 3, n - 3 + 1);
        return buf;
    }
    bool le = n >= 2 && u[0] == 0xFF && u[1] == 0xFE, be = n >= 2 && u[0] == 0xFE && u[1] == 0xFF;
    if (!le && !be) return buf;
    char* out = (char*)malloc(n * 2 + 8);
    if (!out) return buf;
    size_t w = 0;
    for (size_t i = 2; i + 1 < n; i += 2) {
        uint32_t c = le ? (uint32_t)(u[i] | (u[i + 1] << 8)) : (uint32_t)((u[i] << 8) | u[i + 1]);
        if (c >= 0xD800 && c < 0xDC00 && i + 3 < n) {               /* two halves of one letter */
            uint32_t d = le ? (uint32_t)(u[i + 2] | (u[i + 3] << 8)) : (uint32_t)((u[i + 2] << 8) | u[i + 3]);
            if (d >= 0xDC00 && d < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00); i += 2; }
        }
        if (c == 0) continue;
        if (c < 0x80) out[w++] = (char)c;
        else if (c < 0x800) { out[w++] = (char)(0xC0 | (c >> 6)); out[w++] = (char)(0x80 | (c & 0x3F)); }
        else if (c < 0x10000) { out[w++] = (char)(0xE0 | (c >> 12)); out[w++] = (char)(0x80 | ((c >> 6) & 0x3F)); out[w++] = (char)(0x80 | (c & 0x3F)); }
        else { out[w++] = (char)(0xF0 | (c >> 18)); out[w++] = (char)(0x80 | ((c >> 12) & 0x3F)); out[w++] = (char)(0x80 | ((c >> 6) & 0x3F)); out[w++] = (char)(0x80 | (c & 0x3F)); }
    }
    out[w] = 0;
    free(buf);
    return out;
}

static int q_run_script_text(char* buffer, const char* dbname, bool inline_run);

int enlngdb_run_inline(const char* text) {
    size_t n = strlen(text);
    char* copy = (char*)malloc(n + 1);
    if (!copy) return 1;
    memcpy(copy, text, n + 1);
    return q_run_script_text(copy, "default", true);
}

int enlngdb_run_file(const char* filepath) {
    FILE* f = fopen(filepath, "rb");
    if (!f) {
        fprintf(stderr, "[ENLNGDB ERROR] Could not open file: %s\n", filepath);
        return 1;
    }

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);

    char* buffer = (char*)malloc(sz + 1);
    if (!buffer) {
        fclose(f);
        return 1;
    }

    size_t actual = fread(buffer, 1, sz, f);
    buffer[actual] = '\0';
    fclose(f);
    buffer = enlngdb_script_utf8(buffer, actual);

    // Derive database name from filename
    char dbname[64];
    const char* base = strrchr(filepath, '/');
    if (!base) base = strrchr(filepath, '\\');
    base = base ? base + 1 : filepath;
    strncpy(dbname, base, sizeof(dbname) - 1);
    dbname[sizeof(dbname) - 1] = '\0';
    char* dot = strrchr(dbname, '.');
    if (dot) *dot = '\0';

    return q_run_script_text(buffer, dbname, false);
}

/* runs a script (buffer is freed here). inline_run: the statements of -e, which have no file of their own: a
   database is opened only by 'use database', and what was changed without one is said, not kept quiet. */
static int q_run_script_text(char* buffer, const char* dbname, bool inline_run) {
    EnlngDatabase* db = enlngdb_create(dbname);
    char lock_err[400];
    if (!inline_run && !enlngdb_lock(db, dbname, lock_err, sizeof(lock_err))) {
        printf("ERROR: %s.\n", lock_err);
        free(buffer);
        enlngdb_free(db);
        return 1;
    }

    // Try auto-loading existing binary database file
    char edb_file[256];
    snprintf(edb_file, sizeof(edb_file), "%s.edb", dbname);
    {
        const char* env = getenv("ENLNGDB_DB_PASSWORD");
        enlngdb_open_password = env && *env ? env : NULL;
        if (!inline_run && !enlngdb_load(db, edb_file) && enlngdb_load_error) { db->locked = true; q_lock_reason = enlngdb_load_error; }   /* said by its first statement */
        enlngdb_open_password = NULL;
    }
    q_changed = false;

    int count = enlngdb_execute_script(db, buffer, true);

    if (db->txn) {
        printf("NOTE: a transaction was still open at the end, so it was rolled back (add 'commit' to keep it).\n\n");
        enlngdb_rollback(db);
    }

    // Auto-save to the database that is active at the end: 'use database X' moves the
    // target from the script-named file to X's file (current folder first, then tests/,
    // the same order 'use database' loads it in). Nothing is saved if any statement failed.
    if (db->dropped) {
        /* 'drop database' on the open database: its file is gone and stays gone */
    } else if (count >= 0 && inline_run && strcmp(db->name, "default") == 0) {
        if (q_changed) {
            printf("NOTE: this was not saved: -e has no database of its own. To keep a change, name the database first:\n");
            printf("      enlngdb -e \"use database shop; ...\"\n");
        }
    } else if (count >= 0) {
        char save_file[256];
        snprintf(save_file, sizeof(save_file), "%s.edb", db->name);
        if (strcmp(db->name, dbname) != 0) {
            FILE* here = fopen(save_file, "rb");
            if (here) {
                fclose(here);
            } else {
                char alt[256];
                snprintf(alt, sizeof(alt), "tests/%s.edb", db->name);
                FILE* there = fopen(alt, "rb");
                if (there) {
                    fclose(there);
                    snprintf(save_file, sizeof(save_file), "%s", alt);
                }
            }
        }
        /* a script that only read the database leaves its file as it was */
        if (q_changed) enlngdb_save(db, save_file);
    } else {
        printf("NOTE: %d statement(s) failed, so nothing from this run was saved to disk.\n", -count);
        printf("      Fix the errors above and run the script again.\n");
    }

    free(buffer);
    enlngdb_free(db);
    return count >= 0 ? 0 : 1;
}
