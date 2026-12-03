/*
 * =====================================================================
 *   ENLANG SOVEREIGN PROGRAMMING LANGUAGE TOOLCHAIN (Pure ANSI C99)
 *   tools/embed_runtime.c - Embeds src/enlng_runtime.h into C string
 *   literal header src/enlng_runtime_embed.h with zero Python deps.
 * =====================================================================
 */

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  unsigned char *data;
  size_t len;
  size_t cap;
} EmbedLineBuf;

static int linebuf_push(EmbedLineBuf *lb, unsigned char ch) {
  if (lb->len >= lb->cap) {
    size_t next_cap = lb->cap ? lb->cap * 2 : 4096;
    if (next_cap < lb->cap)
      return -1;
    unsigned char *next = (unsigned char *)realloc(lb->data, next_cap);
    if (!next)
      return -1;
    lb->data = next;
    lb->cap = next_cap;
  }
  lb->data[lb->len++] = ch;
  return 0;
}

static int emit_escaped_byte(FILE *out, unsigned char c, int prev_q) {
  switch (c) {
  case '\\':
    return fputs("\\\\", out) == EOF ? -1 : 0;
  case '"':
    return fputs("\\\"", out) == EOF ? -1 : 0;
  case '\t':
    return fputs("\\t", out) == EOF ? -1 : 0;
  case '\r':
    return fputs("\\r", out) == EOF ? -1 : 0;
  case '\n':
    return fputs("\\n", out) == EOF ? -1 : 0;
  default:
    if (prev_q && (c == '?' || c == '=' || c == '/' || c == '\'' ||
                   c == '(' || c == ')' || c == '!' || c == '<' ||
                   c == '>' || c == '-')) {
      /* Break potential C99 trigraph sequences inside string literals */
      if (fputs("\" \"", out) == EOF)
        return -1;
    }
    if (c < 0x20 || c == 0x7f) {
      return fprintf(out, "\\%03o", (unsigned int)c) < 0 ? -1 : 0;
    }
    return fputc((int)c, out) == EOF ? -1 : 0;
  }
}

static int emit_line(FILE *out, const unsigned char *line, size_t len,
                     int has_nl, int is_first, int is_last) {
  if (!is_first) {
    if (fputc('\n', out) == EOF)
      return -1;
  }
  if (fputs("    \"", out) == EOF)
    return -1;
  int prev_q = 0;
  int prev2_q = 0;
  for (size_t i = 0; i < len; i++) {
    unsigned char c = line[i];
    if (emit_escaped_byte(out, c, prev_q && prev2_q) != 0)
      return -1;
    prev2_q = prev_q;
    prev_q = (c == '?');
  }
  if (has_nl) {
    if (fputs("\\n", out) == EOF)
      return -1;
  }
  if (fputc('"', out) == EOF)
    return -1;
  if (is_last) {
    if (fputc(';', out) == EOF)
      return -1;
  }
  return 0;
}

static int embed_file(const char *in_path, const char *out_path) {
  FILE *in = fopen(in_path, "rb");
  if (!in) {
    fprintf(stderr, "embed_runtime: cannot open '%s': %s\n", in_path,
            strerror(errno));
    return 1;
  }

  FILE *out = fopen(out_path, "wb");
  if (!out) {
    fprintf(stderr, "embed_runtime: cannot write '%s': %s\n", out_path,
            strerror(errno));
    fclose(in);
    return 1;
  }

  if (fputs("/* Embedded C99 Runtime for Zero-Dependency Portability */\n"
            "#ifndef ENLNG_RUNTIME_EMBED_H\n"
            "#define ENLNG_RUNTIME_EMBED_H\n"
            "\n"
            "static const char* ENLNG_EMBEDDED_RUNTIME =\n",
            out) == EOF) {
    fprintf(stderr, "embed_runtime: write failed on header\n");
    fclose(in);
    fclose(out);
    return 1;
  }

  EmbedLineBuf lb = {NULL, 0, 0};
  int is_first = 1;
  int ch;
  int status = 0;

  for (;;) {
    lb.len = 0;
    int has_nl = 0;
    while ((ch = fgetc(in)) != EOF) {
      if (ch == '\n') {
        has_nl = 1;
        break;
      }
      if (linebuf_push(&lb, (unsigned char)ch) != 0) {
        fprintf(stderr, "embed_runtime: out of memory\n");
        status = 1;
        goto cleanup;
      }
    }

    if (ferror(in)) {
      fprintf(stderr, "embed_runtime: read error on '%s'\n", in_path);
      status = 1;
      goto cleanup;
    }

    if (has_nl && lb.len > 0 && lb.data[lb.len - 1] == '\r') {
      lb.len--;
    }

    if (ch == EOF && lb.len == 0) {
      if (is_first) {
        /* Empty input file still requires a valid C string literal */
        if (emit_line(out, (const unsigned char *)"", 0, 0, 1, 1) != 0) {
          status = 1;
          goto cleanup;
        }
      } else {
        if (fputc(';', out) == EOF) {
          status = 1;
          goto cleanup;
        }
      }
      break;
    }

    int next_ch = (ch == EOF) ? EOF : fgetc(in);
    int is_last = (next_ch == EOF);
    if (next_ch != EOF) {
      if (ungetc(next_ch, in) == EOF) {
        fprintf(stderr, "embed_runtime: ungetc failed\n");
        status = 1;
        goto cleanup;
      }
    }

    if (emit_line(out, lb.data, lb.len, has_nl, is_first, is_last) != 0) {
      fprintf(stderr, "embed_runtime: write error on '%s'\n", out_path);
      status = 1;
      goto cleanup;
    }
    is_first = 0;

    if (is_last)
      break;
  }

  if (fputs("\n#endif /* ENLNG_RUNTIME_EMBED_H */\n", out) == EOF) {
    fprintf(stderr, "embed_runtime: write failed on footer\n");
    status = 1;
  }

cleanup:
  free(lb.data);
  if (fclose(in) != 0 && status == 0) {
    fprintf(stderr, "embed_runtime: close error on '%s'\n", in_path);
    status = 1;
  }
  if (fclose(out) != 0 && status == 0) {
    fprintf(stderr, "embed_runtime: close error on '%s'\n", out_path);
    status = 1;
  }
  return status;
}

int main(int argc, char **argv) {
  const char *in_path = "src/enlng_runtime.h";
  const char *out_path = "src/enlng_runtime_embed.h";

  if (argc == 3) {
    in_path = argv[1];
    out_path = argv[2];
  } else if (argc != 1) {
    fprintf(stderr, "Usage: %s [<input_header> <output_embed_header>]\n",
            argc > 0 ? argv[0] : "embed_runtime");
    return 1;
  }

  return embed_file(in_path, out_path);
}
