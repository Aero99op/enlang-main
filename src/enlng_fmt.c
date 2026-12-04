/*
 * =====================================================================
 *   ENLANG SOVEREIGN PROGRAMMING LANGUAGE (Pure C99 Native)
 *   src/enlng_fmt.c - Deterministic Source Formatter: `enlng fmt`
 * =====================================================================
 */

#include "enlng_lexer.h"
#include "enlng_parser.h"
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  char *s;
  size_t len;
  size_t cap;
} FmtBuf;

static bool fmt_reserve(FmtBuf *b, size_t extra) {
  if (b->len + extra + 1 <= b->cap)
    return true;
  size_t ncap = b->cap ? b->cap : 256;
  while (ncap < b->len + extra + 1)
    ncap *= 2;
  char *ns = (char *)realloc(b->s, ncap);
  if (!ns)
    return false;
  b->s = ns;
  b->cap = ncap;
  return true;
}

static void fmt_putc(FmtBuf *b, char c) {
  if (!fmt_reserve(b, 1))
    return;
  b->s[b->len++] = c;
  b->s[b->len] = '\0';
}

static void fmt_putn(FmtBuf *b, const char *p, size_t n) {
  if (n == 0)
    return;
  if (!fmt_reserve(b, n))
    return;
  memcpy(b->s + b->len, p, n);
  b->len += n;
  b->s[b->len] = '\0';
}

static char *fmt_normalize_crlf(const char *src) {
  size_t n = strlen(src);
  char *out = (char *)malloc(n + 1);
  if (!out)
    return NULL;
  size_t j = 0;
  for (size_t i = 0; i < n; i++) {
    if (src[i] == '\r') {
      if (i + 1 < n && src[i + 1] == '\n')
        i++;
      out[j++] = '\n';
    } else {
      out[j++] = src[i];
    }
  }
  out[j] = '\0';
  return out;
}

static int fmt_raw_indent(const char *line, size_t len, size_t *out_skip) {
  size_t i = 0;
  int ind = 0;
  while (i < len && (line[i] == ' ' || line[i] == '\t')) {
    ind += (line[i] == '\t') ? 4 : 1;
    i++;
  }
  *out_skip = i;
  return ind;
}

static bool fmt_is_ident_char(char c) {
  return isalnum((unsigned char)c) || c == '_';
}

static bool fmt_last_word_is(const char *buf, size_t len, const char *w) {
  size_t wl = strlen(w);
  if (len < wl)
    return false;
  if (strncmp(buf + len - wl, w, wl) != 0)
    return false;
  if (len > wl && fmt_is_ident_char(buf[len - wl - 1]))
    return false;
  return true;
}

static bool fmt_unary_minus_ctx(const FmtBuf *out) {
  size_t n = out->len;
  while (n > 0 && out->s[n - 1] == ' ')
    n--;
  if (n == 0)
    return true;
  char last = out->s[n - 1];
  if (last == '(' || last == '[' || last == '{' || last == ',' ||
      last == ':' || last == '=' || last == '+' || last == '-' ||
      last == '*' || last == '/' || last == '%' || last == '<' ||
      last == '>' || last == '!' || last == '&' || last == '|') {
    return true;
  }
  if (fmt_is_ident_char(last)) {
    static const char *const kw[] = {
        "give",   "return", "as",    "to",      "from", "by",      "step",
        "when",   "if",     "otherwise", "else", "and",  "or",      "not",
        "is",     "than",   "plus",  "minus",   "times","mod",     "modulo",
        "show",   "display","print", "check",   "fail", "at",      "in",
        "with",   "while",  "until", "repeat",  "for",  "divided", "multiplied",
        "await",  "wait",   "yield", "produce", "where","gives",   "giving",
        "follows","implements"};
    for (size_t i = 0; i < sizeof(kw) / sizeof(kw[0]); i++) {
      if (fmt_last_word_is(out->s, n, kw[i]))
        return true;
    }
  }
  return false;
}

static bool fmt_is_sci_sign(const char *s, size_t len, size_t i) {
  if (i == 0 || i + 1 >= len)
    return false;
  if (s[i] != '+' && s[i] != '-')
    return false;
  if (s[i - 1] != 'e' && s[i - 1] != 'E')
    return false;
  if (!isdigit((unsigned char)s[i + 1]))
    return false;
  if (i >= 2 && isdigit((unsigned char)s[i - 2]))
    return true;
  return false;
}

static void fmt_trim_right_spaces(FmtBuf *out) {
  while (out->len > 0 && (out->s[out->len - 1] == ' ' || out->s[out->len - 1] == '\t')) {
    out->len--;
    out->s[out->len] = '\0';
  }
}

static void fmt_ensure_space(FmtBuf *out) {
  if (out->len > 0 && out->s[out->len - 1] != ' ')
    fmt_putc(out, ' ');
}

static bool fmt_starts_with_decl(const char *s, size_t len) {
  static const char *const decls[] = {
      "class", "blueprint", "contract", "interface", "action",
      "function", "define", "method", "async"};
  size_t k = 0;
  while (k < len && (s[k] == ' ' || s[k] == '\t')) k++;
  for (size_t d = 0; d < sizeof(decls) / sizeof(decls[0]); d++) {
    size_t dl = strlen(decls[d]);
    if (k + dl < len && strncmp(s + k, decls[d], dl) == 0 &&
        (s[k + dl] == ' ' || s[k + dl] == '\t')) {
      return true;
    }
  }
  return false;
}

static bool fmt_has_generic_prefix(const FmtBuf *out) {
  size_t n = out->len;
  while (n > 0 && fmt_is_ident_char(out->s[n - 1])) n--;
  while (n > 0 && out->s[n - 1] == ' ') n--;
  if (n == 0) return false;
  char last = out->s[n - 1];
  if (last == ':' || last == '[' || last == '<' || last == ',') return true;
  if (n >= 2 && out->s[n - 2] == '-' && last == '>') return true;
  if (fmt_is_ident_char(last)) {
    static const char *const type_kw[] = {
        "gives", "giving", "follows", "implements", "a", "an"};
    for (size_t i = 0; i < sizeof(type_kw) / sizeof(type_kw[0]); i++) {
      if (fmt_last_word_is(out->s, n, type_kw[i])) return true;
    }
  }
  return false;
}

static bool fmt_match_generic_close(const char *line_s, size_t len, size_t i,
                                    const FmtBuf *out, size_t *out_gt) {
  if (!out->len || !fmt_is_ident_char(out->s[out->len - 1])) return false;
  int depth = 1;
  size_t j = i + 1;
  while (j < len && depth > 0) {
    char ch = line_s[j];
    if (ch == '<') depth++;
    else if (ch == '>') {
      depth--;
      if (depth == 0) break;
    } else if (!fmt_is_ident_char(ch) && ch != ',' && ch != ' ' && ch != '\t') {
      return false;
    }
    j++;
  }
  if (depth != 0 || j >= len || j == i + 1) return false;
  /* Reject boolean keywords inside <...> to avoid matching binary comparisons */
  size_t k = i + 1;
  while (k < j) {
    if (fmt_is_ident_char(line_s[k])) {
      size_t ws = k;
      while (k < j && fmt_is_ident_char(line_s[k])) k++;
      size_t wl = k - ws;
      if ((wl == 3 && strncmp(line_s + ws, "and", 3) == 0) ||
          (wl == 2 && strncmp(line_s + ws, "or", 2) == 0) ||
          (wl == 3 && strncmp(line_s + ws, "not", 3) == 0)) {
        return false;
      }
    } else {
      k++;
    }
  }
  bool next_paren = (j + 1 < len && line_s[j + 1] == '(');
  if (next_paren || fmt_starts_with_decl(line_s, len) || fmt_has_generic_prefix(out)) {
    *out_gt = j;
    return true;
  }
  return false;
}

static void fmt_emit_generic_span(FmtBuf *out, const char *s, size_t start_lt,
                                  size_t end_gt) {
  fmt_putc(out, '<');
  size_t k = start_lt + 1;
  while (k < end_gt) {
    char ch = s[k];
    if (ch == ' ' || ch == '\t') {
      while (k < end_gt && (s[k] == ' ' || s[k] == '\t')) k++;
      if (out->len > 0 && k < end_gt && s[k] != ',' && s[k] != '<' && s[k] != '>') {
        char prev = out->s[out->len - 1];
        if (fmt_is_ident_char(prev) || prev == '>') fmt_ensure_space(out);
      }
      continue;
    }
    if (ch == ',') {
      fmt_trim_right_spaces(out);
      fmt_putc(out, ',');
      k++;
      while (k < end_gt && (s[k] == ' ' || s[k] == '\t')) k++;
      if (k < end_gt && s[k] != '>') fmt_putc(out, ' ');
      continue;
    }
    if (ch == '<') {
      fmt_trim_right_spaces(out);
      fmt_putc(out, '<');
      k++;
      while (k < end_gt && (s[k] == ' ' || s[k] == '\t')) k++;
      continue;
    }
    if (ch == '>') {
      fmt_trim_right_spaces(out);
      fmt_putc(out, '>');
      k++;
      continue;
    }
    fmt_putc(out, ch);
    k++;
  }
  fmt_trim_right_spaces(out);
  fmt_putc(out, '>');
}

/* Format code portion of a single line (outside triple-quoted body), updating
 * triple-string state across lines cleanly. */
static void fmt_format_line_body(const char *s, size_t len, char *triple_quote,
                                 FmtBuf *out) {
  size_t i = 0;
  /* Trim trailing horizontal whitespace if not ending inside a triple string,
     or defer trimming until we know line-end triple_quote state. */
  while (i < len) {
    char c = s[i];

    /* Continuation or start of string literal */
    if (*triple_quote != '\0') {
      char tq = *triple_quote;
      if (c == tq && i + 2 < len && s[i + 1] == tq && s[i + 2] == tq) {
        fmt_putn(out, s + i, 3);
        i += 3;
        *triple_quote = '\0';
      } else {
        if (c == '\\' && i + 1 < len) {
          fmt_putn(out, s + i, 2);
          i += 2;
        } else {
          fmt_putc(out, c);
          i++;
        }
      }
      continue;
    }

    /* Inline whitespace outside string/comment */
    if (c == ' ' || c == '\t') {
      while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
      if (out->len > 0 && i < len) {
        char prev = out->s[out->len - 1];
        char next = s[i];
        if (prev != '(' && prev != '[' && next != ',' && next != ')' &&
            next != ']' && next != ':') {
          fmt_ensure_space(out);
        }
      }
      continue;
    }

    /* Comment to end of line */
    if (c == '#') {
      if (out->len > 0)
        fmt_ensure_space(out);
      size_t end = len;
      while (end > i && (s[end - 1] == ' ' || s[end - 1] == '\t'))
        end--;
      fmt_putn(out, s + i, end - i);
      break;
    }

    /* f"..." / f'...' interpolated string */
    if (c == 'f' && i + 1 < len && (s[i + 1] == '"' || s[i + 1] == '\'')) {
      bool sep_before = (i == 0 || !fmt_is_ident_char(s[i - 1]));
      if (sep_before) {
        char q = s[i + 1];
        fmt_putc(out, 'f');
        fmt_putc(out, q);
        i += 2;
        while (i < len) {
          if (s[i] == '\\' && i + 1 < len) {
            fmt_putn(out, s + i, 2);
            i += 2;
          } else if (s[i] == q) {
            fmt_putc(out, q);
            i++;
            break;
          } else {
            fmt_putc(out, s[i]);
            i++;
          }
        }
        continue;
      }
    }

    /* String literals "..." / '...' / """...""" / '''...''' */
    if (c == '"' || c == '\'') {
      char q = c;
      if (i + 2 < len && s[i + 1] == q && s[i + 2] == q) {
        fmt_putn(out, s + i, 3);
        i += 3;
        *triple_quote = q;
        while (i < len) {
          if (s[i] == '\\' && i + 1 < len) {
            fmt_putn(out, s + i, 2);
            i += 2;
          } else if (s[i] == q && i + 2 < len && s[i + 1] == q && s[i + 2] == q) {
            fmt_putn(out, s + i, 3);
            i += 3;
            *triple_quote = '\0';
            break;
          } else {
            fmt_putc(out, s[i]);
            i++;
          }
        }
        continue;
      }
      fmt_putc(out, q);
      i++;
      while (i < len) {
        if (s[i] == '\\' && i + 1 < len) {
          fmt_putn(out, s + i, 2);
          i += 2;
        } else if (s[i] == q) {
          fmt_putc(out, q);
          i++;
          break;
        } else {
          fmt_putc(out, s[i]);
          i++;
        }
      }
      continue;
    }

    /* @identifier */
    if (c == '@' && i + 1 < len &&
        (isalpha((unsigned char)s[i + 1]) || s[i + 1] == '_')) {
      fmt_putc(out, '@');
      i++;
      while (i < len && fmt_is_ident_char(s[i])) {
        fmt_putc(out, s[i]);
        i++;
      }
      continue;
    }

    /* Punctuation */
    if (c == ',') {
      fmt_trim_right_spaces(out);
      fmt_putc(out, ',');
      i++;
      /* Skip following spaces and emit single space unless closing/EOL */
      while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
      if (i < len && s[i] != ')' && s[i] != ']' && s[i] != '}' && s[i] != '\n')
        fmt_putc(out, ' ');
      continue;
    }

    if (c == ':' ) {
      fmt_trim_right_spaces(out);
      fmt_putc(out, ':');
      i++;
      continue;
    }

    if (c == '(' || c == '[') {
      fmt_putc(out, c);
      i++;
      while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
      continue;
    }

    if (c == ')' || c == ']') {
      fmt_trim_right_spaces(out);
      fmt_putc(out, c);
      i++;
      continue;
    }

    /* Variadic / rest ellipsis (...) */
    if (c == '.' && i + 2 < len && s[i + 1] == '.' && s[i + 2] == '.') {
      fmt_putn(out, "...", 3);
      i += 3;
      continue;
    }

    /* Generic parameter / type argument list (<T>, <K, V>) */
    if (c == '<') {
      size_t gt_pos = 0;
      if (fmt_match_generic_close(s, len, i, out, &gt_pos)) {
        fmt_emit_generic_span(out, s, i, gt_pos);
        i = gt_pos + 1;
        continue;
      }
    }

    /* Two-character operators (and ** kwarg splat vs binary **) */
    if (c == '*' && i + 1 < len && s[i + 1] == '*') {
      if (fmt_unary_minus_ctx(out)) {
        fmt_putn(out, "**", 2);
        i += 2;
        while (i < len && (s[i] == ' ' || s[i] == '\t'))
          i++;
      } else {
        if (out->len > 0)
          fmt_ensure_space(out);
        fmt_putn(out, "**", 2);
        i += 2;
        while (i < len && (s[i] == ' ' || s[i] == '\t'))
          i++;
        if (i < len)
          fmt_putc(out, ' ');
      }
      continue;
    }

    if (i + 1 < len &&
        ((c == '=' && s[i + 1] == '=') || (c == '!' && s[i + 1] == '=') ||
         (c == '<' && s[i + 1] == '=') || (c == '>' && s[i + 1] == '=') ||
         (c == '+' && s[i + 1] == '=') || (c == '-' && s[i + 1] == '=') ||
         (c == '-' && s[i + 1] == '>') ||
         (c == '&' && s[i + 1] == '&') || (c == '|' && s[i + 1] == '|'))) {
      if (out->len > 0)
        fmt_ensure_space(out);
      fmt_putn(out, s + i, 2);
      i += 2;
      while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
      if (i < len)
        fmt_putc(out, ' ');
      continue;
    }

    /* Single-character binary/unary operators */
    if (c == '+' || c == '-' || c == '*' || c == '/' || c == '%' ||
        c == '=' || c == '<' || c == '>') {
      if (fmt_is_sci_sign(s, len, i)) {
        fmt_putc(out, c);
        i++;
        continue;
      }
      if ((c == '-' || c == '*') && fmt_unary_minus_ctx(out)) {
        fmt_putc(out, c);
        i++;
        while (i < len && (s[i] == ' ' || s[i] == '\t'))
          i++;
        continue;
      }
      if (out->len > 0)
        fmt_ensure_space(out);
      fmt_putc(out, c);
      i++;
      while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
      if (i < len)
        fmt_putc(out, ' ');
      continue;
    }

    if (c == '!') {
      fmt_putc(out, '!');
      i++;
      while (i < len && (s[i] == ' ' || s[i] == '\t'))
        i++;
      continue;
    }

    fmt_putc(out, c);
    i++;
  }

  if (*triple_quote == '\0')
    fmt_trim_right_spaces(out);
}

typedef struct {
  const char *start;
  size_t len;
} FmtLine;

static bool fmt_is_blank_or_comment(const char *s, size_t len, bool *is_comment) {
  size_t i = 0;
  while (i < len && (s[i] == ' ' || s[i] == '\t'))
    i++;
  if (i == len) {
    *is_comment = false;
    return true;
  }
  if (s[i] == '#') {
    *is_comment = true;
    return true;
  }
  *is_comment = false;
  return false;
}

static char *fmt_format_source(const char *norm_src) {
  size_t slen = strlen(norm_src);
  size_t line_cap = 128, nlines = 0;
  FmtLine *lines = (FmtLine *)malloc(sizeof(FmtLine) * line_cap);
  if (!lines)
    return NULL;

  const char *p = norm_src;
  const char *end = norm_src + slen;
  while (p < end) {
    const char *nl = (const char *)memchr(p, '\n', (size_t)(end - p));
    size_t l = nl ? (size_t)(nl - p) : (size_t)(end - p);
    if (nlines >= line_cap) {
      line_cap *= 2;
      FmtLine *nl_arr = (FmtLine *)realloc(lines, sizeof(FmtLine) * line_cap);
      if (!nl_arr) {
        free(lines);
        return NULL;
      }
      lines = nl_arr;
    }
    lines[nlines].start = p;
    lines[nlines].len = l;
    nlines++;
    if (!nl)
      break;
    p = nl + 1;
  }

  FmtBuf out = {NULL, 0, 0};
  int orig_stack[128];
  orig_stack[0] = 0;
  int level = 0;
  int blank_run = 0;
  char triple_quote = '\0';

  for (size_t li = 0; li < nlines; li++) {
    const char *ls = lines[li].start;
    size_t llen = lines[li].len;

    /* Inside a multi-line triple-quoted string: copy verbatim */
    if (triple_quote != '\0') {
      FmtBuf body = {NULL, 0, 0};
      fmt_format_line_body(ls, llen, &triple_quote, &body);
      if (body.s) {
        fmt_putn(&out, body.s, body.len);
        free(body.s);
      }
      fmt_putc(&out, '\n');
      blank_run = 0;
      continue;
    }

    bool is_comment = false;
    bool blank_or_cmt = fmt_is_blank_or_comment(ls, llen, &is_comment);

    if (blank_or_cmt && !is_comment) {
      if (out.len == 0)
        continue;
      if (blank_run < 2) {
        fmt_putc(&out, '\n');
        blank_run++;
      }
      continue;
    }

    size_t skip = 0;
    int raw_ind = fmt_raw_indent(ls, llen, &skip);

    if (is_comment) {
      int emit_level = 0;
      if (raw_ind > 0) {
        for (int k = level; k >= 0; k--) {
          if (orig_stack[k] <= raw_ind) {
            emit_level = k;
            break;
          }
        }
        if (raw_ind > orig_stack[level]) {
          for (size_t nj = li + 1; nj < nlines; nj++) {
            bool nc = false;
            if (!fmt_is_blank_or_comment(lines[nj].start, lines[nj].len, &nc)) {
              size_t nskip = 0;
              int nind = fmt_raw_indent(lines[nj].start, lines[nj].len, &nskip);
              if (nind > orig_stack[level])
                emit_level = level + 1;
              break;
            }
          }
        }
      }
      for (int sp = 0; sp < emit_level * 4; sp++)
        fmt_putc(&out, ' ');
      size_t end_cmt = llen;
      while (end_cmt > skip &&
             (ls[end_cmt - 1] == ' ' || ls[end_cmt - 1] == '\t'))
        end_cmt--;
      fmt_putn(&out, ls + skip, end_cmt - skip);
      fmt_putc(&out, '\n');
      blank_run = 0;
      continue;
    }

    /* Normal code line: update block stack matching enlng_lexer.c */
    if (raw_ind > orig_stack[level]) {
      if (level < 127)
        orig_stack[++level] = raw_ind;
    } else if (raw_ind < orig_stack[level]) {
      while (level > 0 && orig_stack[level] > raw_ind)
        level--;
    }

    for (int sp = 0; sp < level * 4; sp++)
      fmt_putc(&out, ' ');

    FmtBuf body = {NULL, 0, 0};
    fmt_format_line_body(ls + skip, llen - skip, &triple_quote, &body);
    if (body.s) {
      fmt_putn(&out, body.s, body.len);
      free(body.s);
    }
    fmt_putc(&out, '\n');
    blank_run = 0;
  }

  free(lines);

  /* Trim trailing blank lines, keep single trailing '\n' for non-empty output */
  while (out.len >= 2 && out.s[out.len - 1] == '\n' && out.s[out.len - 2] == '\n') {
    out.len--;
    out.s[out.len] = '\0';
  }
  if (!out.s) {
    out.s = (char *)malloc(1);
    if (out.s)
      out.s[0] = '\0';
  }
  return out.s;
}

static bool fmt_is_layout_tok(EnlngTokenType t) {
  return t == ENLNG_TOKEN_NEWLINE || t == ENLNG_TOKEN_EOF;
}

static bool fmt_tokens_match(const Lexer *a, const Lexer *b) {
  int ia = 0, ib = 0;
  for (;;) {
    while (ia < a->token_count && fmt_is_layout_tok(a->tokens[ia].type))
      ia++;
    while (ib < b->token_count && fmt_is_layout_tok(b->tokens[ib].type))
      ib++;
    if (ia >= a->token_count && ib >= b->token_count)
      return true;
    if (ia >= a->token_count || ib >= b->token_count)
      return false;
    const Token *ta = &a->tokens[ia];
    const Token *tb = &b->tokens[ib];
    if (tb->type == ENLNG_TOKEN_BAD_CHAR || tb->type == ENLNG_TOKEN_LONE_AT)
      return false;
    if (ta->type != tb->type || ta->from_at != tb->from_at)
      return false;
    if ((ta->text == NULL) != (tb->text == NULL))
      return false;
    if (ta->text && strcmp(ta->text, tb->text) != 0)
      return false;
    ia++;
    ib++;
  }
}

static bool fmt_verify_safe(const char *orig_norm, const char *formatted,
                            const char *filepath) {
  Lexer la, lb;
  lexer_init(&la, orig_norm);
  lexer_tokenize(&la);
  lexer_init(&lb, formatted);
  lexer_tokenize(&lb);

  bool ok = fmt_tokens_match(&la, &lb);
  if (ok) {
    Parser pa, pb;
    parser_init(&pa, la.tokens, la.token_count);
    parser_set_source_file(filepath);
    g_lift_counter = 0;
    g_hidden_n = 0;
    ASTNode *proga = parser_parse_program(&pa);
    bool orig_parsed = (!pa.has_error && proga != NULL);
    ast_free(proga);

    if (orig_parsed) {
      parser_init(&pb, lb.tokens, lb.token_count);
      parser_set_source_file(filepath);
      g_lift_counter = 0;
      g_hidden_n = 0;
      ASTNode *progb = parser_parse_program(&pb);
      if (pb.has_error || !progb)
        ok = false;
      ast_free(progb);
    }
  }

  lexer_free(&la);
  lexer_free(&lb);

  if (ok) {
    char *second = fmt_format_source(formatted);
    if (!second || strcmp(formatted, second) != 0)
      ok = false;
    free(second);
  }
  return ok;
}

int enlng_fmt_cmd(int argc, char **argv) {
  bool check_only = false;
  const char *filepath = NULL;

  for (int i = 2; i < argc; i++) {
    if (strcmp(argv[i], "--check") == 0) {
      check_only = true;
    } else if (argv[i][0] == '-') {
      fprintf(stderr,
              "[ENLANG ERROR] Unknown option for fmt: %s\n"
              "Usage: enlng fmt [--check] <file.enlng>\n",
              argv[i]);
      return 1;
    } else if (!filepath) {
      filepath = argv[i];
    } else {
      fprintf(stderr,
              "[ENLANG ERROR] Unexpected argument for fmt: %s\n"
              "Usage: enlng fmt [--check] <file.enlng>\n",
              argv[i]);
      return 1;
    }
  }

  if (!filepath) {
    fprintf(stderr, "Usage: enlng fmt [--check] <file.enlng>\n");
    return 1;
  }

  FILE *f = fopen(filepath, "rb");
  if (!f) {
    fprintf(stderr, "[ENLANG ERROR] Could not open file: %s\n", filepath);
    return 1;
  }
  if (fseek(f, 0, SEEK_END) != 0) {
    fclose(f);
    return 1;
  }
  long fsize = ftell(f);
  if (fsize < 0) {
    fclose(f);
    return 1;
  }
  fseek(f, 0, SEEK_SET);
  char *raw = (char *)malloc((size_t)fsize + 1);
  if (!raw) {
    fclose(f);
    fprintf(stderr, "[ENLANG ERROR] Out of memory reading %s\n", filepath);
    return 1;
  }
  size_t nread = fread(raw, 1, (size_t)fsize, f);
  fclose(f);
  raw[nread] = '\0';

  if (memchr(raw, '\0', nread) != NULL) {
    free(raw);
    fprintf(stderr, "[ENLANG ERROR] Refusing to format binary file: %s\n", filepath);
    return 1;
  }

  char *norm = fmt_normalize_crlf(raw);
  free(raw);
  if (!norm)
    return 1;

  char *formatted = fmt_format_source(norm);
  if (!formatted) {
    free(norm);
    return 1;
  }

  if (!fmt_verify_safe(norm, formatted, filepath)) {
    fprintf(stderr,
            "[ENLANG ERROR] Formatter safety check failed; refusing to modify %s\n",
            filepath);
    free(norm);
    free(formatted);
    return 1;
  }

  bool changed = (strcmp(norm, formatted) != 0);
  free(norm);

  if (check_only) {
    free(formatted);
    if (changed) {
      fprintf(stderr, "Would reformat: %s\n", filepath);
      return 1;
    }
    return 0;
  }

  if (changed) {
    FILE *out = fopen(filepath, "wb");
    if (!out) {
      free(formatted);
      fprintf(stderr, "[ENLANG ERROR] Could not write file: %s\n", filepath);
      return 1;
    }
    size_t flen = strlen(formatted);
    size_t wrote = fwrite(formatted, 1, flen, out);
    fclose(out);
    if (wrote != flen) {
      free(formatted);
      fprintf(stderr, "[ENLANG ERROR] Short write updating: %s\n", filepath);
      return 1;
    }
  }

  free(formatted);
  return 0;
}
