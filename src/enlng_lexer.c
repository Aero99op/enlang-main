/*
 * =====================================================================
 *   ENLANG SOVEREIGN PROGRAMMING LANGUAGE COMPILER (Pure C99 Native)
 *   src/enlng_lexer.c - Lexical Scanner, Indentation & Silent Words
 * =====================================================================
 */

#include "enlng_lexer.h"
#include <ctype.h>

void lexer_init(Lexer *lexer, const char *source) {
  lexer->source = source;
  lexer->length = strlen(source);
  lexer->cursor = 0;
  lexer->line = 1;
  lexer->col = 1;

  lexer->indent_stack[0] = 0;
  lexer->indent_level = 0;
  lexer->pending_dedents = 0;
  lexer->at_line_start = true;

  lexer->token_capacity = 256;
  lexer->token_count = 0;
  lexer->tokens = (Token *)malloc(sizeof(Token) * lexer->token_capacity);
}

void token_free(Token *token) {
  if (token->text) {
    free(token->text);
    token->text = NULL;
  }
}

void lexer_free(Lexer *lexer) {
  for (int i = 0; i < lexer->token_count; i++) {
    token_free(&lexer->tokens[i]);
  }
  if (lexer->tokens) {
    free(lexer->tokens);
    lexer->tokens = NULL;
  }
}

static void add_token(Lexer *lexer, EnlngTokenType type, const char *text,
                      int line, int col) {
  if (lexer->token_count >= lexer->token_capacity) {
    lexer->token_capacity *= 2;
    lexer->tokens =
        (Token *)realloc(lexer->tokens, sizeof(Token) * lexer->token_capacity);
  }
  Token *t = &lexer->tokens[lexer->token_count++];
  t->type = type;
  t->text = text ? enlng_strdup(text) : NULL;
  t->int_val = 0;
  t->float_val = 0.0;
  t->line = line;
  t->col = col;
  t->from_at = false;
}

static char peek(Lexer *lexer, int offset) {
  if (lexer->cursor + offset >= lexer->length)
    return '\0';
  return lexer->source[lexer->cursor + offset];
}

static char advance(Lexer *lexer) {
  if (lexer->cursor >= lexer->length)
    return '\0';
  char c = lexer->source[lexer->cursor++];
  if (c == '\n') {
    lexer->line++;
    lexer->col = 1;
  } else {
    lexer->col++;
  }
  return c;
}

static bool match_word(Lexer *lexer, const char *word) {
  size_t len = strlen(word);
  if (lexer->cursor + len > lexer->length)
    return false;
  if (strncmp(&lexer->source[lexer->cursor], word, len) == 0) {
    char next = lexer->source[lexer->cursor + len];
    if (!isalnum((unsigned char)next) && next != '_') {
      for (size_t i = 0; i < len; i++)
        advance(lexer);
      return true;
    }
  }
  return false;
}

static void skip_spaces_only(Lexer *lexer) {
  while (peek(lexer, 0) == ' ' || peek(lexer, 0) == '\t') {
    advance(lexer);
  }
}

/* The text of a string whose opening quote has been read. The closing quote
 * ends it (three in a row for a """ string, which may span lines). */
static char *lex_string_body(Lexer *lexer, char quote, bool triple) {
  size_t cap = 64, len = 0;
  char *buf = (char *)malloc(cap);
  if (triple && peek(lexer, 0) == '\r' && peek(lexer, 1) == '\n') {
    advance(lexer);
    advance(lexer);
  } else if (triple && peek(lexer, 0) == '\n') {
    advance(lexer);
  }
  for (;;) {
    char c = peek(lexer, 0);
    if (c == '\0')
      break;
    if (triple) {
      if (c == quote && peek(lexer, 1) == quote && peek(lexer, 2) == quote) {
        advance(lexer);
        advance(lexer);
        advance(lexer);
        break;
      }
      /* A file saved with Windows line ends gives the same text as one
       * with \n line ends. */
      if (c == '\r' && peek(lexer, 1) == '\n') {
        advance(lexer);
        continue;
      }
    } else {
      if (c == quote) {
        advance(lexer);
        break;
      }
      if (c == '\n')
        break;
    }
    char sc = advance(lexer);
    if (sc == '\\') {
      char esc = advance(lexer);
      if (esc == 'n')
        sc = '\n';
      else if (esc == 't')
        sc = '\t';
      else if (esc == 'r')
        sc = '\r';
      else if (esc == '\\')
        sc = '\\';
      else if (esc == quote)
        sc = quote;
      else
        sc = esc;
    }
    if (len + 2 >= cap) {
      cap *= 2;
      buf = (char *)realloc(buf, cap);
    }
    buf[len++] = sc;
  }
  buf[len] = '\0';
  return buf;
}

/* f"Hello {name}, you are {age plus 1}": the text with each {expression}
 * put in. It becomes ordinary tokens, ("Hello " + to_text(name) + ...), so
 * everything after the lexer sees a plain expression. {{ and }} are braces. */
static void lex_fstring(Lexer *lexer, char quote, int line, int col) {
  char *body = lex_string_body(lexer, quote, false);
  size_t n = strlen(body);
  char *lit = (char *)malloc(n + 1);
  size_t ll = 0;
  add_token(lexer, ENLNG_TOKEN_LPAREN, "(", line, col);
  add_token(lexer, ENLNG_TOKEN_STRING_LITERAL, "", line, col);
  for (size_t i = 0; i <= n;) {
    bool at_end = i == n;
    bool open = !at_end && body[i] == '{' && body[i + 1] != '{';
    if (!at_end && body[i] == '{' && body[i + 1] == '{') {
      lit[ll++] = '{';
      i += 2;
      continue;
    }
    if (!at_end && body[i] == '}' && body[i + 1] == '}') {
      lit[ll++] = '}';
      i += 2;
      continue;
    }
    if (!at_end && !open) {
      lit[ll++] = body[i++];
      continue;
    }
    /* text so far */
    if (ll > 0 || at_end) {
      if (ll > 0) {
        lit[ll] = '\0';
        add_token(lexer, ENLNG_TOKEN_ADD, "+", line, col);
        add_token(lexer, ENLNG_TOKEN_STRING_LITERAL, lit, line, col);
        ll = 0;
      }
    }
    if (at_end)
      break;
    /* find the } that closes this { */
    size_t j = i + 1;
    int depth = 1;
    char q = 0;
    while (j < n && depth > 0) {
      char ch = body[j];
      if (q) {
        if (ch == q)
          q = 0;
      } else if (ch == '"' || ch == '\'') {
        q = ch;
      } else if (ch == '{') {
        depth++;
      } else if (ch == '}') {
        depth--;
        if (depth == 0)
          break;
      }
      j++;
    }
    if (depth != 0 || j == i + 1) { /* no closing } or {}: keep it as text */
      lit[ll++] = '{';
      i++;
      continue;
    }
    size_t elen = j - i - 1;
    char *expr = (char *)malloc(elen + 1);
    memcpy(expr, body + i + 1, elen);
    expr[elen] = '\0';
    Lexer sub;
    lexer_init(&sub, expr);
    lexer_tokenize(&sub);
    add_token(lexer, ENLNG_TOKEN_ADD, "+", line, col);
    add_token(lexer, ENLNG_TOKEN_IDENTIFIER, "to_text", line, col);
    add_token(lexer, ENLNG_TOKEN_LPAREN, "(", line, col);
    for (int k = 0; k < sub.token_count; k++) {
      Token *st = &sub.tokens[k];
      if (st->type == ENLNG_TOKEN_NEWLINE || st->type == ENLNG_TOKEN_INDENT ||
          st->type == ENLNG_TOKEN_DEDENT || st->type == ENLNG_TOKEN_EOF)
        continue;
      add_token(lexer, st->type, st->text, line, col);
      lexer->tokens[lexer->token_count - 1].int_val = st->int_val;
      lexer->tokens[lexer->token_count - 1].float_val = st->float_val;
      lexer->tokens[lexer->token_count - 1].from_at = st->from_at;
    }
    add_token(lexer, ENLNG_TOKEN_RPAREN, ")", line, col);
    lexer_free(&sub);
    free(expr);
    i = j + 1;
  }
  add_token(lexer, ENLNG_TOKEN_RPAREN, ")", line, col);
  free(lit);
  free(body);
}

bool lexer_tokenize(Lexer *lexer) {
  while (lexer->cursor < lexer->length) {
    /* Handle line beginning & indentation */
    if (lexer->at_line_start) {
      int indent = 0;
      size_t temp_cursor = lexer->cursor;
      int temp_line = lexer->line;
      int temp_col = lexer->col;

      while (temp_cursor < lexer->length) {
        char c = lexer->source[temp_cursor];
        if (c == ' ') {
          indent++;
          temp_cursor++;
        } else if (c == '\t') {
          indent += 4;
          temp_cursor++;
        } else
          break;
      }

      /* Blank line or comment line */
      if (temp_cursor < lexer->length && (lexer->source[temp_cursor] == '\n' ||
                                          lexer->source[temp_cursor] == '\r' ||
                                          lexer->source[temp_cursor] == '#')) {
        lexer->cursor = temp_cursor;
        lexer->line = temp_line;
        lexer->col = temp_col;
        while (peek(lexer, 0) != '\n' && peek(lexer, 0) != '\0')
          advance(lexer);
        if (peek(lexer, 0) == '\n')
          advance(lexer);
        continue;
      }

      /* Indentation change */
      lexer->cursor = temp_cursor;
      lexer->col += indent;

      int current_indent = lexer->indent_stack[lexer->indent_level];
      if (indent > current_indent) {
        if (lexer->indent_level < 127) {
          lexer->indent_level++;
          lexer->indent_stack[lexer->indent_level] = indent;
          add_token(lexer, ENLNG_TOKEN_INDENT, "INDENT", lexer->line,
                    lexer->col);
        }
      } else if (indent < current_indent) {
        while (lexer->indent_level > 0 &&
               lexer->indent_stack[lexer->indent_level] > indent) {
          lexer->indent_level--;
          add_token(lexer, ENLNG_TOKEN_DEDENT, "DEDENT", lexer->line,
                    lexer->col);
        }
      }
      lexer->at_line_start = false;
    }

    char c = peek(lexer, 0);

    /* Skip inline spaces */
    if (c == ' ' || c == '\t' || c == '\r') {
      advance(lexer);
      continue;
    }

    /* Comments */
    if (c == '#') {
      while (peek(lexer, 0) != '\n' && peek(lexer, 0) != '\0')
        advance(lexer);
      continue;
    }

    /* Newline */
    if (c == '\n') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_NEWLINE, "NEWLINE", lexer->line - 1,
                lexer->col);
      lexer->at_line_start = true;
      continue;
    }

    int start_line = lexer->line;
    int start_col = lexer->col;

    /* Punctuation & Operators */
    if (c == ':') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_COLON, ":", start_line, start_col);
      continue;
    }
    if (c == ',') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_COMMA, ",", start_line, start_col);
      continue;
    }
    if (c == '(') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_LPAREN, "(", start_line, start_col);
      continue;
    }
    if (c == ')') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_RPAREN, ")", start_line, start_col);
      continue;
    }
    if (c == '[') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_LBRACKET, "[", start_line, start_col);
      continue;
    }
    if (c == ']') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_RBRACKET, "]", start_line, start_col);
      continue;
    }
    if (c == '{') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_LBRACE, "{", start_line, start_col);
      continue;
    }
    if (c == '}') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_RBRACE, "}", start_line, start_col);
      continue;
    }
    if (c == '.') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_DOT, ".", start_line, start_col);
      continue;
    }

    if (c == '=' && peek(lexer, 1) == '=') {
      advance(lexer);
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_EQ, "==", start_line, start_col);
      continue;
    }
    if (c == '!' && peek(lexer, 1) == '=') {
      advance(lexer);
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_NEQ, "!=", start_line, start_col);
      continue;
    }
    if (c == '>' && peek(lexer, 1) == '=') {
      advance(lexer);
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_GTE, ">=", start_line, start_col);
      continue;
    }
    if (c == '<' && peek(lexer, 1) == '=') {
      advance(lexer);
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_LTE, "<=", start_line, start_col);
      continue;
    }
    if (c == '+') {
      if (peek(lexer, 1) == '=') {
        advance(lexer);
        advance(lexer);
        add_token(lexer, ENLNG_TOKEN_INC_BY, "+=", start_line, start_col);
        continue;
      }
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_ADD, "+", start_line, start_col);
      continue;
    }
    if (c == '-') {
      if (peek(lexer, 1) == '=') {
        advance(lexer);
        advance(lexer);
        add_token(lexer, ENLNG_TOKEN_DEC_BY, "-=", start_line, start_col);
        continue;
      }
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_SUB, "-", start_line, start_col);
      continue;
    }
    if (c == '*') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_MUL, "*", start_line, start_col);
      continue;
    }
    if (c == '/') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_DIV, "/", start_line, start_col);
      continue;
    }
    if (c == '%') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_MOD, "%", start_line, start_col);
      continue;
    }
    if (c == '>') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_GT, ">", start_line, start_col);
      continue;
    }
    if (c == '<') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_LT, "<", start_line, start_col);
      continue;
    }
    if (c == '=') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_ASSIGN, "=", start_line, start_col);
      continue;
    }
    if (c == '!') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_NOT, "!", start_line, start_col);
      continue;
    }
    if (c == '&' && peek(lexer, 1) == '&') {
      advance(lexer);
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_AND, "&&", start_line, start_col);
      continue;
    }
    if (c == '|' && peek(lexer, 1) == '|') {
      advance(lexer);
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_OR, "||", start_line, start_col);
      continue;
    }

    /* String Literals: "text", 'text' and """text over several lines""" */
    if (c == '"' || c == '\'') {
      char quote = advance(lexer);
      bool triple = peek(lexer, 0) == quote && peek(lexer, 1) == quote;
      if (triple) {
        advance(lexer);
        advance(lexer);
      }
      char *str_buf = lex_string_body(lexer, quote, triple);
      add_token(lexer, ENLNG_TOKEN_STRING_LITERAL, str_buf, start_line,
                start_col);
      free(str_buf);
      continue;
    }

    /* Number Literals: 42, 3.5, 1e3, 2.5e-3, 1_000_000, 0xFF, 0b1010 */
    if (isdigit((unsigned char)c)) {
      char num_buf[1100]; /* a big whole number keeps up to 1000 digits */
      int nlen = 0;
      bool is_float = false;
      int radix = 0;
      if (c == '0' && (peek(lexer, 1) == 'x' || peek(lexer, 1) == 'X') &&
          isxdigit((unsigned char)peek(lexer, 2)))
        radix = 16;
      else if (c == '0' && (peek(lexer, 1) == 'b' || peek(lexer, 1) == 'B') &&
               (peek(lexer, 2) == '0' || peek(lexer, 2) == '1'))
        radix = 2;
      if (radix) {
        advance(lexer);
        advance(lexer);
        unsigned long long v = 0;
        bool too_big = false;
        for (;;) {
          char d = peek(lexer, 0);
          int dv;
          if (d == '_' && peek(lexer, 1) != '\0') {
            advance(lexer);
            continue;
          }
          if (d >= '0' && d <= '9')
            dv = d - '0';
          else if (radix == 16 && d >= 'a' && d <= 'f')
            dv = d - 'a' + 10;
          else if (radix == 16 && d >= 'A' && d <= 'F')
            dv = d - 'A' + 10;
          else
            break;
          if (dv >= radix)
            break;
          if (v > ((unsigned long long)INT64_MAX - dv) / radix)
            too_big = true;
          else
            v = v * radix + dv;
          advance(lexer);
        }
        if (too_big)
          snprintf(num_buf, sizeof(num_buf), "radix");
        else
          snprintf(num_buf, sizeof(num_buf), "%llu", v);
        add_token(lexer, ENLNG_TOKEN_INT_LITERAL, num_buf, start_line,
                  start_col);
        lexer->tokens[lexer->token_count - 1].int_val = (int64_t)v;
        continue;
      }
      while (
          isdigit((unsigned char)peek(lexer, 0)) ||
          (peek(lexer, 0) == '_' && isdigit((unsigned char)peek(lexer, 1)) &&
           nlen > 0) ||
          (peek(lexer, 0) == '.' && isdigit((unsigned char)peek(lexer, 1)))) {
        if (peek(lexer, 0) == '_') {
          advance(lexer);
          continue;
        }
        if (peek(lexer, 0) == '.')
          is_float = true;
        if (nlen < 1000)
          num_buf[nlen++] = advance(lexer);
        else
          advance(lexer);
      }
      /* an exponent: 1e3, 2.5E-3 */
      if ((peek(lexer, 0) == 'e' || peek(lexer, 0) == 'E') &&
          (isdigit((unsigned char)peek(lexer, 1)) ||
           ((peek(lexer, 1) == '+' || peek(lexer, 1) == '-') &&
            isdigit((unsigned char)peek(lexer, 2))))) {
        is_float = true;
        num_buf[nlen++] = advance(lexer);
        if (peek(lexer, 0) == '+' || peek(lexer, 0) == '-')
          num_buf[nlen++] = advance(lexer);
        while (isdigit((unsigned char)peek(lexer, 0))) {
          if (nlen < 1090)
            num_buf[nlen++] = advance(lexer);
          else
            advance(lexer);
        }
      }
      num_buf[nlen] = '\0';

      if (is_float) {
        add_token(lexer, ENLNG_TOKEN_FLOAT_LITERAL, num_buf, start_line,
                  start_col);
        lexer->tokens[lexer->token_count - 1].float_val = atof(num_buf);
      } else {
        add_token(lexer, ENLNG_TOKEN_INT_LITERAL, num_buf, start_line,
                  start_col);
        lexer->tokens[lexer->token_count - 1].int_val = atoll(num_buf);
      }
      continue;
    }

    /* Silent Words Absorption (Articles, Fillers: 'the', 'a', 'an', 'that',
     * 'it') */
    if (match_word(lexer, "the") || match_word(lexer, "that") ||
        match_word(lexer, "it")) {
      /* Silently absorbed! */
      continue;
    }

    /* Multi-Word Compound Keywords */
    if (match_word(lexer, "increases")) {
      skip_spaces_only(lexer);
      if (match_word(lexer, "by")) {
        add_token(lexer, ENLNG_TOKEN_INC_BY, "increases by", start_line,
                  start_col);
        continue;
      }
      add_token(lexer, ENLNG_TOKEN_IDENTIFIER, "increases", start_line,
                start_col);
      continue;
    }
    if (match_word(lexer, "decreases")) {
      skip_spaces_only(lexer);
      if (match_word(lexer, "by")) {
        add_token(lexer, ENLNG_TOKEN_DEC_BY, "decreases by", start_line,
                  start_col);
        continue;
      }
      add_token(lexer, ENLNG_TOKEN_IDENTIFIER, "decreases", start_line,
                start_col);
      continue;
    }
    if (match_word(lexer, "repeat")) {
      skip_spaces_only(lexer);
      if (match_word(lexer, "while")) {
        add_token(lexer, ENLNG_TOKEN_WHILE, "repeat while", start_line,
                  start_col);
        continue;
      }
      if (match_word(lexer, "until")) {
        add_token(lexer, ENLNG_TOKEN_UNTIL, "repeat until", start_line,
                  start_col);
        continue;
      }
      add_token(lexer, ENLNG_TOKEN_REPEAT, "repeat", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "count")) {
      skip_spaces_only(lexer);
      if (match_word(lexer, "of")) {
        add_token(lexer, ENLNG_TOKEN_COUNT_OF, "count of", start_line,
                  start_col);
        continue;
      }
      add_token(lexer, ENLNG_TOKEN_IDENTIFIER, "count", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "length")) {
      skip_spaces_only(lexer);
      if (match_word(lexer, "of")) {
        add_token(lexer, ENLNG_TOKEN_COUNT_OF, "length of", start_line,
                  start_col);
        continue;
      }
      add_token(lexer, ENLNG_TOKEN_IDENTIFIER, "length", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "for")) {
      skip_spaces_only(lexer);
      if (match_word(lexer, "each") || match_word(lexer, "every")) {
        add_token(lexer, ENLNG_TOKEN_FOR, "for", start_line, start_col);
        add_token(lexer, ENLNG_TOKEN_EACH, "each", start_line, start_col);
        continue;
      }
      add_token(lexer, ENLNG_TOKEN_FOR, "for", start_line, start_col);
      continue;
    }

    /* Comparison Dual Operators */
    if (match_word(lexer, "is")) {
      skip_spaces_only(lexer);
      if (match_word(lexer, "greater")) {
        skip_spaces_only(lexer);
        if (match_word(lexer, "than")) {
          skip_spaces_only(lexer);
          size_t save_c = lexer->cursor;
          int save_l = lexer->line, save_col = lexer->col;
          if (match_word(lexer, "or")) {
            skip_spaces_only(lexer);
            if (match_word(lexer, "equal")) {
              skip_spaces_only(lexer);
              if (match_word(lexer, "to")) {
                add_token(lexer, ENLNG_TOKEN_GTE, ">=", start_line, start_col);
                continue;
              }
            }
            lexer->cursor = save_c;
            lexer->line = save_l;
            lexer->col = save_col;
          }
          add_token(lexer, ENLNG_TOKEN_GT, ">", start_line, start_col);
          continue;
        }
      }
      if (match_word(lexer, "less")) {
        skip_spaces_only(lexer);
        if (match_word(lexer, "than")) {
          skip_spaces_only(lexer);
          size_t save_c = lexer->cursor;
          int save_l = lexer->line, save_col = lexer->col;
          if (match_word(lexer, "or")) {
            skip_spaces_only(lexer);
            if (match_word(lexer, "equal")) {
              skip_spaces_only(lexer);
              if (match_word(lexer, "to")) {
                add_token(lexer, ENLNG_TOKEN_LTE, "<=", start_line, start_col);
                continue;
              }
            }
            lexer->cursor = save_c;
            lexer->line = save_l;
            lexer->col = save_col;
          }
          add_token(lexer, ENLNG_TOKEN_LT, "<", start_line, start_col);
          continue;
        }
      }
      if (match_word(lexer, "at")) {
        skip_spaces_only(lexer);
        if (match_word(lexer, "least")) {
          add_token(lexer, ENLNG_TOKEN_GTE, ">=", start_line, start_col);
          continue;
        }
        if (match_word(lexer, "most")) {
          add_token(lexer, ENLNG_TOKEN_LTE, "<=", start_line, start_col);
          continue;
        }
      }
      if (match_word(lexer, "not")) {
        skip_spaces_only(lexer);
        size_t save_c = lexer->cursor;
        int save_l = lexer->line, save_col = lexer->col;
        if (match_word(lexer, "equal")) {
          skip_spaces_only(lexer);
          if (match_word(lexer, "to")) {
            add_token(lexer, ENLNG_TOKEN_NEQ, "!=", start_line, start_col);
            continue;
          }
          lexer->cursor = save_c;
          lexer->line = save_l;
          lexer->col = save_col;
        }
        add_token(lexer, ENLNG_TOKEN_NEQ, "!=", start_line, start_col);
        continue;
      }
      if (match_word(lexer, "equal")) {
        skip_spaces_only(lexer);
        if (match_word(lexer, "to")) {
          add_token(lexer, ENLNG_TOKEN_EQ, "==", start_line, start_col);
          continue;
        }
        add_token(lexer, ENLNG_TOKEN_EQ, "==", start_line, start_col);
        continue;
      }
      /* Lone 'is' -> ENLNG_TOKEN_EQ */
      add_token(lexer, ENLNG_TOKEN_EQ, "==", start_line, start_col);
      continue;
    }

    if (match_word(lexer, "at")) {
      skip_spaces_only(lexer);
      if (match_word(lexer, "least")) {
        add_token(lexer, ENLNG_TOKEN_GTE, ">=", start_line, start_col);
        continue;
      }
      if (match_word(lexer, "most")) {
        add_token(lexer, ENLNG_TOKEN_LTE, "<=", start_line, start_col);
        continue;
      }
      add_token(lexer, ENLNG_TOKEN_AT, "at", start_line, start_col);
      continue;
    }

    if (match_word(lexer, "of")) {
      add_token(lexer, ENLNG_TOKEN_OF, "of", start_line, start_col);
      continue;
    }

    if (match_word(lexer, "on")) {
      add_token(lexer, ENLNG_TOKEN_ON, "on", start_line, start_col);
      continue;
    }

    /* Arithmetic Words */
    if (match_word(lexer, "plus")) {
      add_token(lexer, ENLNG_TOKEN_ADD, "+", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "minus")) {
      add_token(lexer, ENLNG_TOKEN_SUB, "-", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "times")) {
      size_t save = lexer->cursor;
      skip_spaces_only(lexer);
      if (lexer->source[lexer->cursor] == ':') {
        lexer->cursor = save;
        add_token(lexer, ENLNG_TOKEN_TIMES, "times", start_line, start_col);
        continue;
      }
      lexer->cursor = save;
      add_token(lexer, ENLNG_TOKEN_MUL, "*", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "multiplied")) {
      skip_spaces_only(lexer);
      if (match_word(lexer, "by")) {
        add_token(lexer, ENLNG_TOKEN_MUL, "*", start_line, start_col);
        continue;
      }
      add_token(lexer, ENLNG_TOKEN_IDENTIFIER, "multiplied", start_line,
                start_col);
      continue;
    }
    if (match_word(lexer, "divided")) {
      skip_spaces_only(lexer);
      if (match_word(lexer, "by")) {
        add_token(lexer, ENLNG_TOKEN_DIV, "/", start_line, start_col);
        continue;
      }
      add_token(lexer, ENLNG_TOKEN_IDENTIFIER, "divided", start_line,
                start_col);
      continue;
    }
    if (match_word(lexer, "mod") || match_word(lexer, "modulo")) {
      add_token(lexer, ENLNG_TOKEN_MOD, "%", start_line, start_col);
      continue;
    }

    /* Standard Keywords */
    if (match_word(lexer, "type")) {
      add_token(lexer, ENLNG_TOKEN_KW_TYPE, "type", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "enlng")) {
      add_token(lexer, ENLNG_TOKEN_DOMAIN_ENLNG, "enlng", start_line,
                start_col);
      continue;
    }
    if (match_word(lexer, "remember")) {
      add_token(lexer, ENLNG_TOKEN_REMEMBER, "remember", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "freeze")) {
      add_token(lexer, ENLNG_TOKEN_FREEZE, "freeze", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "as")) {
      add_token(lexer, ENLNG_TOKEN_AS, "as", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "change")) {
      add_token(lexer, ENLNG_TOKEN_CHANGE, "change", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "to")) {
      add_token(lexer, ENLNG_TOKEN_TO, "to", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "forget")) {
      add_token(lexer, ENLNG_TOKEN_FORGET, "forget", start_line, start_col);
      continue;
    }

    if (match_word(lexer, "when") || match_word(lexer, "if")) {
      add_token(lexer, ENLNG_TOKEN_WHEN, "when", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "otherwise") || match_word(lexer, "else")) {
      add_token(lexer, ENLNG_TOKEN_OTHERWISE, "otherwise", start_line,
                start_col);
      continue;
    }
    if (match_word(lexer, "stop") || match_word(lexer, "break")) {
      add_token(lexer, ENLNG_TOKEN_STOP, "stop", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "skip") || match_word(lexer, "continue")) {
      add_token(lexer, ENLNG_TOKEN_SKIP, "skip", start_line, start_col);
      continue;
    }

    if (match_word(lexer, "each")) {
      add_token(lexer, ENLNG_TOKEN_EACH, "each", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "in")) {
      add_token(lexer, ENLNG_TOKEN_IN, "in", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "from")) {
      add_token(lexer, ENLNG_TOKEN_FROM, "from", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "by") || match_word(lexer, "step")) {
      add_token(lexer, ENLNG_TOKEN_BY, "by", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "while")) {
      add_token(lexer, ENLNG_TOKEN_WHILE, "while", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "until")) {
      add_token(lexer, ENLNG_TOKEN_UNTIL, "until", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "pair")) {
      add_token(lexer, ENLNG_TOKEN_PAIR, "pair", start_line, start_col);
      continue;
    }

    /* the token keeps the word written, so an error can name it */
    if (match_word(lexer, "function")) {
      add_token(lexer, ENLNG_TOKEN_FUNCTION, "function", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "define")) {
      add_token(lexer, ENLNG_TOKEN_FUNCTION, "define", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "action")) {
      add_token(lexer, ENLNG_TOKEN_FUNCTION, "action", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "with") || match_word(lexer, "needs")) {
      add_token(lexer, ENLNG_TOKEN_WITH, "with", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "give") || match_word(lexer, "return")) {
      add_token(lexer, ENLNG_TOKEN_GIVE, "give", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "use") || match_word(lexer, "import")) {
      add_token(lexer, ENLNG_TOKEN_USE, "use", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "defer")) {
      add_token(lexer, ENLNG_TOKEN_DEFER, "defer", start_line, start_col);
      continue;
    }

    if (match_word(lexer, "swap")) {
      add_token(lexer, ENLNG_TOKEN_SWAP, "swap", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "slc")) {
      add_token(lexer, ENLNG_TOKEN_SLC, "slc", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "reverse")) {
      add_token(lexer, ENLNG_TOKEN_REVERSE, "reverse", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "sort")) {
      add_token(lexer, ENLNG_TOKEN_SORT, "sort", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "arrange")) {
      add_token(lexer, ENLNG_TOKEN_ARRANGE, "arrange", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "keep")) {
      add_token(lexer, ENLNG_TOKEN_KEEP, "keep", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "discard")) {
      add_token(lexer, ENLNG_TOKEN_DISCARD, "discard", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "where")) {
      add_token(lexer, ENLNG_TOKEN_WHERE, "where", start_line, start_col);
      continue;
    }

    if (match_word(lexer, "show") || match_word(lexer, "display") ||
        match_word(lexer, "print")) {
      add_token(lexer, ENLNG_TOKEN_SHOW, "show", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "ask") || match_word(lexer, "input")) {
      add_token(lexer, ENLNG_TOKEN_ASK, "ask", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "len")) {
      add_token(lexer, ENLNG_TOKEN_COUNT_OF, "count of", start_line, start_col);
      continue;
    }

    if (match_word(lexer, "and")) {
      add_token(lexer, ENLNG_TOKEN_AND, "and", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "or")) {
      add_token(lexer, ENLNG_TOKEN_OR, "or", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "not")) {
      add_token(lexer, ENLNG_TOKEN_NOT, "not", start_line, start_col);
      continue;
    }
    if (match_word(lexer, "true")) {
      add_token(lexer, ENLNG_TOKEN_BOOL_LITERAL, "true", start_line, start_col);
      lexer->tokens[lexer->token_count - 1].int_val = 1;
      continue;
    }
    if (match_word(lexer, "false")) {
      add_token(lexer, ENLNG_TOKEN_BOOL_LITERAL, "false", start_line,
                start_col);
      lexer->tokens[lexer->token_count - 1].int_val = 0;
      continue;
    }
    if (match_word(lexer, "null") || match_word(lexer, "none") ||
        match_word(lexer, "nothing")) {
      add_token(lexer, ENLNG_TOKEN_NULL, "null", start_line, start_col);
      continue;
    }

    /* @word: any word, even a word of the language, used as a plain name.
     * @times is the name "times"; times without @ is still the operator. */
    if (c == '@' && (isalpha((unsigned char)peek(lexer, 1)) || peek(lexer, 1) == '_')) {
      advance(lexer); /* '@' */
      char id_buf[128];
      int id_len = 0;
      while (isalnum((unsigned char)peek(lexer, 0)) || peek(lexer, 0) == '_') {
        if (id_len < 127)
          id_buf[id_len++] = advance(lexer);
        else
          advance(lexer);
      }
      id_buf[id_len] = '\0';
      add_token(lexer, ENLNG_TOKEN_IDENTIFIER, id_buf, start_line, start_col);
      lexer->tokens[lexer->token_count - 1].from_at = true;
      continue;
    }

    if (c == '@') {
      advance(lexer);
      add_token(lexer, ENLNG_TOKEN_LONE_AT, "@", start_line, start_col);
      continue;
    }

    /* General Identifier */
    if (isalpha((unsigned char)c) || c == '_') {
      char id_buf[128];
      int id_len = 0;
      while (isalnum((unsigned char)peek(lexer, 0)) || peek(lexer, 0) == '_') {
        if (id_len < 127)
          id_buf[id_len++] = advance(lexer);
        else
          advance(lexer);
      }
      id_buf[id_len] = '\0';
      /* f"..." (the f touching the quote) is text with {expressions} in it */
      if (id_len == 1 && id_buf[0] == 'f' &&
          (peek(lexer, 0) == '"' || peek(lexer, 0) == '\'')) {
        char fq = advance(lexer);
        lex_fstring(lexer, fq, start_line, start_col);
        continue;
      }
      add_token(lexer, ENLNG_TOKEN_IDENTIFIER, id_buf, start_line, start_col);
      continue;
    }

    /* A character with no meaning in the language must not vanish quietly
     * (5 & 3 would otherwise read as 5 3). Other bytes, such as the byte
     * order mark of a file, are skipped. */
    if (strchr("&|^~$?`\\", c)) {
      char bad[2] = {advance(lexer), '\0'};
      add_token(lexer, ENLNG_TOKEN_BAD_CHAR, bad, start_line, start_col);
      continue;
    }
    advance(lexer);
  }

  /* Trailing Dedents */
  while (lexer->indent_level > 0) {
    lexer->indent_level--;
    add_token(lexer, ENLNG_TOKEN_DEDENT, "DEDENT", lexer->line, lexer->col);
  }

  add_token(lexer, ENLNG_TOKEN_EOF, "EOF", lexer->line, lexer->col);
  return true;
}
