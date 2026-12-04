/*
 * =====================================================================
 *   ENLANG SOVEREIGN PROGRAMMING LANGUAGE (Pure C99 Native)
 *   src/enlng_lsp.c - Editor help: `enlng lsp`
 * =====================================================================
 *
 * Speaks the Language Server Protocol on standard input and output, so any
 * editor with LSP support can show mistakes while you type, explain a word
 * on hover, finish names, jump to where a name is made and list the
 * functions of a file. The mistakes come from the real parser, so they are
 * exactly the ones `enlng run` reports.
 */

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

/* ----------------------------------------------------------------- JSON */
typedef struct JV {
  int t; /* 0 null, 1 bool, 2 number, 3 text, 4 list, 5 object */
  double num;
  char *str;
  struct JV **items;
  char **keys;
  int n;
} JV;

static void js_ws(const char **p) {
  while (**p == ' ' || **p == '\t' || **p == '\n' || **p == '\r')
    (*p)++;
}

static int js_hex(const char *p) {
  int v = 0;
  for (int i = 0; i < 4; i++) {
    char c = p[i];
    v <<= 4;
    if (c >= '0' && c <= '9') v |= c - '0';
    else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
    else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
    else return -1;
  }
  return v;
}

static int js_utf8(char *out, unsigned cp) {
  if (cp < 0x80) { out[0] = (char)cp; return 1; }
  if (cp < 0x800) { out[0] = (char)(0xC0 | (cp >> 6)); out[1] = (char)(0x80 | (cp & 0x3F)); return 2; }
  if (cp < 0x10000) {
    out[0] = (char)(0xE0 | (cp >> 12)); out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[2] = (char)(0x80 | (cp & 0x3F)); return 3;
  }
  out[0] = (char)(0xF0 | (cp >> 18)); out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
  out[2] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[3] = (char)(0x80 | (cp & 0x3F)); return 4;
}

static char *js_string(const char **p) {
  (*p)++; /* the opening quote */
  size_t cap = 64, n = 0;
  char *out = (char *)malloc(cap);
  while (**p && **p != '"') {
    if (n + 8 >= cap) { cap *= 2; out = (char *)realloc(out, cap); }
    if (**p == '\\') {
      (*p)++;
      switch (**p) {
      case 'n': out[n++] = '\n'; break;
      case 't': out[n++] = '\t'; break;
      case 'r': out[n++] = '\r'; break;
      case 'b': out[n++] = '\b'; break;
      case 'f': out[n++] = '\f'; break;
      case 'u': {
        int cp = js_hex(*p + 1);
        if (cp < 0) { out[n++] = '?'; break; }
        *p += 4;
        if (cp >= 0xD800 && cp < 0xDC00 && (*p)[1] == '\\' && (*p)[2] == 'u') {
          int lo = js_hex(*p + 3);
          if (lo >= 0xDC00 && lo < 0xE000) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
            *p += 6;
          }
        }
        n += (size_t)js_utf8(out + n, (unsigned)cp);
        break;
      }
      default: out[n++] = **p; break;
      }
      if (**p) (*p)++;
    } else {
      out[n++] = *(*p)++;
    }
  }
  if (**p == '"') (*p)++;
  out[n] = '\0';
  return out;
}

static JV *js_parse(const char **p, int depth) {
  JV *v = (JV *)calloc(1, sizeof(JV));
  js_ws(p);
  if (depth > 64) return v;
  if (**p == '"') {
    v->t = 3;
    v->str = js_string(p);
  } else if (**p == '{') {
    v->t = 5;
    (*p)++;
    js_ws(p);
    while (**p && **p != '}') {
      js_ws(p);
      if (**p != '"') break;
      char *key = js_string(p);
      js_ws(p);
      if (**p == ':') (*p)++;
      JV *val = js_parse(p, depth + 1);
      v->items = (JV **)realloc(v->items, sizeof(JV *) * (size_t)(v->n + 1));
      v->keys = (char **)realloc(v->keys, sizeof(char *) * (size_t)(v->n + 1));
      v->items[v->n] = val;
      v->keys[v->n++] = key;
      js_ws(p);
      if (**p == ',') (*p)++;
    }
    if (**p == '}') (*p)++;
  } else if (**p == '[') {
    v->t = 4;
    (*p)++;
    js_ws(p);
    while (**p && **p != ']') {
      JV *val = js_parse(p, depth + 1);
      v->items = (JV **)realloc(v->items, sizeof(JV *) * (size_t)(v->n + 1));
      v->items[v->n++] = val;
      js_ws(p);
      if (**p == ',') (*p)++;
      js_ws(p);
    }
    if (**p == ']') (*p)++;
  } else if (!strncmp(*p, "true", 4)) {
    v->t = 1; v->num = 1; *p += 4;
  } else if (!strncmp(*p, "false", 5)) {
    v->t = 1; *p += 5;
  } else if (!strncmp(*p, "null", 4)) {
    *p += 4;
  } else {
    char *end;
    v->t = 2;
    v->num = strtod(*p, &end);
    *p = end == *p ? *p + 1 : end;
  }
  return v;
}

static void js_free(JV *v) {
  if (!v) return;
  for (int i = 0; i < v->n; i++) {
    js_free(v->items[i]);
    if (v->keys) free(v->keys[i]);
  }
  free(v->items);
  free(v->keys);
  free(v->str);
  free(v);
}

static JV *js_get(JV *v, const char *key) {
  if (!v || v->t != 5) return NULL;
  for (int i = 0; i < v->n; i++)
    if (!strcmp(v->keys[i], key)) return v->items[i];
  return NULL;
}

static const char *js_str(JV *v, const char *key) {
  JV *x = js_get(v, key);
  return x && x->t == 3 ? x->str : NULL;
}

static int js_int(JV *v, const char *key, int dflt) {
  JV *x = js_get(v, key);
  return x && x->t == 2 ? (int)x->num : dflt;
}

/* A growing text for the reply. */
typedef struct {
  char *s;
  size_t n, cap;
} LspBuf;

static void lb_add(LspBuf *b, const char *t) {
  size_t l = strlen(t);
  if (b->n + l + 1 > b->cap) {
    b->cap = (b->n + l + 1) * 2;
    b->s = (char *)realloc(b->s, b->cap);
  }
  memcpy(b->s + b->n, t, l + 1);
  b->n += l;
}

static void lb_quote(LspBuf *b, const char *t) {
  lb_add(b, "\"");
  for (; *t; t++) {
    char tmp[8];
    unsigned char c = (unsigned char)*t;
    if (c == '"') lb_add(b, "\\\"");
    else if (c == '\\') lb_add(b, "\\\\");
    else if (c == '\n') lb_add(b, "\\n");
    else if (c == '\r') lb_add(b, "\\r");
    else if (c == '\t') lb_add(b, "\\t");
    else if (c < 0x20) { snprintf(tmp, sizeof(tmp), "\\u%04x", c); lb_add(b, tmp); }
    else { tmp[0] = (char)c; tmp[1] = '\0'; lb_add(b, tmp); }
  }
  lb_add(b, "\"");
}

static void lb_int(LspBuf *b, long v) {
  char tmp[32];
  snprintf(tmp, sizeof(tmp), "%ld", v);
  lb_add(b, tmp);
}

static void lsp_send(const char *body) {
  printf("Content-Length: %lu\r\n\r\n%s", (unsigned long)strlen(body), body);
  fflush(stdout);
}

/* --------------------------------------------------------------- documents */
typedef struct {
  char *uri;
  char *text;
} LspDoc;

static LspDoc g_docs[64];
static int g_ndocs;

static LspDoc *lsp_doc(const char *uri) {
  for (int i = 0; i < g_ndocs; i++)
    if (!strcmp(g_docs[i].uri, uri)) return &g_docs[i];
  return NULL;
}

static int lsp_count_lines(const char *t) {
  int n = 1;
  for (; *t; t++)
    if (*t == '\n') n++;
  return n;
}

static LspDoc *lsp_store(const char *uri, const char *text) {
  LspDoc *d = lsp_doc(uri);
  if (!d) {
    if (g_ndocs >= 64) { /* too many open: forget the one open longest */
      free(g_docs[0].uri);
      free(g_docs[0].text);
      memmove(&g_docs[0], &g_docs[1], sizeof(LspDoc) * 63);
      g_ndocs--;
    }
    d = &g_docs[g_ndocs++];
    d->uri = enlng_strdup(uri);
    d->text = NULL;
  }
  free(d->text);
  d->text = enlng_strdup(text);
  return d;
}

/* file:///c%3A/dir/a.enlng -> c:/dir/a.enlng */
static void lsp_uri_path(const char *uri, char *out, size_t sz) {
  const char *p = !strncmp(uri, "file://", 7) ? uri + 7 : uri;
  size_t n = 0;
  for (; *p && n + 1 < sz; p++) {
    if (*p == '%' && isxdigit((unsigned char)p[1]) && isxdigit((unsigned char)p[2])) {
      char h[3] = {p[1], p[2], 0};
      out[n++] = (char)strtol(h, NULL, 16);
      p += 2;
    } else {
      out[n++] = *p;
    }
  }
  out[n] = '\0';
  if (out[0] == '/' && isalpha((unsigned char)out[1]) && out[2] == ':')
    memmove(out, out + 1, strlen(out)); /* a Windows drive */
}

/* The start of line `line` (counted from 0), and its length without the newline. */
static const char *lsp_line(const char *t, int line, int *len) {
  const char *p = t;
  for (int l = 0; l < line && *p; p++)
    if (*p == '\n') l++;
  const char *e = p;
  while (*e && *e != '\n' && *e != '\r') e++;
  *len = (int)(e - p);
  return p;
}

/* An editor counts a column in UTF-16 units; the text is UTF-8. */
static int lsp_col_to_byte(const char *line, int len, int col) {
  int b = 0, units = 0;
  while (b < len && units < col) {
    unsigned char c = (unsigned char)line[b];
    int w = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    units += w == 4 ? 2 : 1;
    b += w;
  }
  return b < len ? b : len;
}

static int lsp_byte_to_col(const char *line, int bytes) {
  int b = 0, units = 0;
  while (b < bytes) {
    unsigned char c = (unsigned char)line[b];
    int w = c < 0x80 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4;
    units += w == 4 ? 2 : 1;
    b += w;
  }
  return units;
}

static int lsp_word_char(char c) { return isalnum((unsigned char)c) || c == '_'; }

/* The word at a position, copied into out; false when there is none. */
static bool lsp_word_at(const char *text, int line, int col, char *out, size_t sz) {
  int len;
  const char *l = lsp_line(text, line, &len);
  int b = lsp_col_to_byte(l, len, col);
  int s = b, e = b;
  while (s > 0 && lsp_word_char(l[s - 1])) s--;
  while (e < len && lsp_word_char(l[e])) e++;
  if (e <= s || (size_t)(e - s) >= sz) return false;
  memcpy(out, l + s, (size_t)(e - s));
  out[e - s] = '\0';
  return true;
}

/* ----------------------------------------------------------- definitions */
typedef struct {
  char name[96];
  int kind; /* LSP symbol kind: 12 function, 5 class, 13 variable */
  int line, col, len;
} LspDef;

/* The functions, classes, methods and names a file makes, found by reading
   its lines. */
static int lsp_defs(const char *text, LspDef *out, int max) {
  int n = 0, line = 0;
  const char *p = text;
  while (*p && n < max) {
    int len;
    const char *l = lsp_line(text, line, &len);
    (void)p;
    int i = 0;
    while (i < len && (l[i] == ' ' || l[i] == '\t')) i++;
    int indent = i;
    int scan_i = i;
    bool is_async = false;
    if (scan_i + 6 < len && strncmp(l + scan_i, "async", 5) == 0 &&
        (l[scan_i + 5] == ' ' || l[scan_i + 5] == '\t')) {
      is_async = true;
      scan_i += 5;
      while (scan_i < len && (l[scan_i] == ' ' || l[scan_i] == '\t')) scan_i++;
    }
    static const struct { const char *w; int kind; } heads[] = {
        {"function", 12}, {"define", 12}, {"action", 12}, {"method", 6},
        {"blueprint", 5}, {"class", 5}, {"contract", 11}, {"interface", 11},
        {"remember", 13}, {"freeze", 14}};
    for (size_t h = 0; h < sizeof(heads) / sizeof(heads[0]); h++) {
      if (is_async && heads[h].kind != 12) continue;
      size_t wl = strlen(heads[h].w);
      if (scan_i + (int)wl >= len || strncmp(l + scan_i, heads[h].w, wl) != 0 || l[scan_i + wl] != ' ') continue;
      int j = scan_i + (int)wl;
      for (;;) { /* skip spaces and the silent words */
        while (j < len && l[j] == ' ') j++;
        if (!strncmp(l + j, "the ", 4)) j += 4;
        else if (!strncmp(l + j, "an ", 3)) j += 3;
        else if (!strncmp(l + j, "a ", 2) && heads[h].kind >= 13) j += 2;
        else break;
      }
      int s = j;
      while (j < len && lsp_word_char(l[j])) j++;
      if (j > s && j - s < 96 && (isalpha((unsigned char)l[s]) || l[s] == '_')) {
        memcpy(out[n].name, l + s, (size_t)(j - s));
        out[n].name[j - s] = '\0';
        out[n].kind = heads[h].kind;
        out[n].line = line;
        out[n].col = s;
        out[n].len = j - s;
        /* names made inside a function are not at the top of the file */
        if (!(heads[h].kind >= 13 && indent > 0)) n++;
      }
      break;
    }
    line++;
    if (!l[len] || (l[len] == '\r' && !l[len + 1])) break;
    p = l + len;
  }
  return n;
}

/* ---------------------------------------------------------- word help */
static const struct { const char *word; const char *doc; } LSP_DOCS[] = {
    {"remember", "`remember name as value`\nMakes a name for a value, or changes it."},
    {"freeze", "`freeze NAME as value`\nMakes a name that cannot be changed, and a list or map that cannot be changed."},
    {"show", "`show value, value`\nPrints the values with a space between them."},
    {"when", "`when condition:`\nRuns the block when the condition holds. `when the color is:` followed by one value per line chooses by a value. `otherwise` takes the rest."},
    {"otherwise", "`otherwise:` / `otherwise when condition:`\nThe block that runs when no earlier `when` held. In `a if c otherwise b` it picks one of two values."},
    {"for", "`for each item in list:` / `for i from 1 to 10:`\nRuns the block once for each item, or for each number."},
    {"repeat", "`repeat 3 times:` / `repeat while condition:` / `repeat until condition:`\nRuns the block again and again."},
    {"function", "`function name with a, b:`\nMakes a function. An input can have a default: `with name, greeting as \"Hello\"`. Call it with inputs by name: `area(width as 3, height as 4)`."},
    {"give", "`give value`\nEnds the function and gives the value back."},
    {"check", "`check that condition`\nStops with a message when the condition does not hold. `check that x is a number` also tells a call that gives a wrong kind before the program runs."},
    {"test", "`test \"name\":`\nA named group of checks. `enlng test` runs the files ending in _test.enlng."},
    {"try", "`try:` ... `on error as problem:`\nRuns the block, and runs the second block if something goes wrong."},
    {"fail", "`fail \"message\"`\nStops with a message that `try` can catch."},
    {"use", "`use \"file.enlng\"` / `use \"package\"`\nBrings in the functions of another file or of a package installed with `enlng add`."},
    {"stop", "`stop the program`\nEnds the program."},
    {"run", "`run together:`\nThe lines inside run at the same time and the program goes on when all are done."},
    {"ask", "`ask name \"question\"`\nReads a line the user types into the name."},
    {"swap", "`swap a with b`\nExchanges two values."},
    {"sort", "`sort list`\nPuts the list in order."},
    {"serve", "`serve handler on port 8080`\nA small web server: the function is called with each request."},
    {"blueprint", "`blueprint Name:`\nDescribes what a kind of object has and can do."},
    {"class", "`class Name:`\nMakes a kind of object."},
    {"method", "`method name with inputs:`\nA function that belongs to a class."},
    {"is", "`x is 5`, `x is a number`, `x is in list`\nCompares, or checks the kind of a value (number, whole number, small number, small float, unsigned whole number, decimal, boolean, text, bytes, list, map, pointer, function, or FFI aliases f32, f64, i32, i64, u64, bool, cstr, ptr)."},
    {"from", "`function name with x from \"libm\" as \"c_sym\":`\nDeclares a C library function via FFI."},
    {"contains", "`list contains value`\nTrue when the value is in the list or text."},
    {"every", "`every n in list where n is greater than 10`\nMakes a list from the items that match. `n times 2 for every n in list` makes a list from every item."},
    {"on_signal", "`on_signal(sig_name, fn)`\nRegisters an async-signal-safe handler for `\"SIGINT\"` or `\"SIGTERM\"` (pass `null` to restore `SIG_DFL`)."},
    {"poll_signals", "`poll_signals()`\nDispatches any pending OS signals queued since the last poll and returns the count dispatched."},
    {"tty_is_terminal", "`tty_is_terminal()`\nReturns `true` when standard input is connected to an interactive terminal."},
    {"tty_size", "`tty_size()`\nReturns a map `{\"cols\": int, \"rows\": int}` with the terminal dimensions (defaults to `80x24` when non-TTY)."},
    {"tty_raw_begin", "`tty_raw_begin()`\nEnables raw non-canonical/no-echo terminal input mode with automatic `atexit` restore. Returns `false` in non-TTY/WASM."},
    {"tty_raw_end", "`tty_raw_end()`\nRestores the terminal mode saved by `tty_raw_begin()`."},
    {"tty_read_key", "`tty_read_key(timeout_ms)`\nWaits up to `timeout_ms` milliseconds for a keypress, returning key name (`\"UP\"`, `\"ENTER\"`, `\"ESC\"`, etc.), UTF-8 char, or `null`."},
    {"bytes_ptr", "`bytes_ptr(bytes)`\nReturns the raw memory address of a non-frozen `bytes` buffer as a whole number pointer."},
    {"mem_alloc", "`mem_alloc(size)`\nAllocates zero-initialized native memory (`0..256 MB`) and returns its pointer."},
    {"mem_free", "`mem_free(ptr)`\nFrees memory allocated with `mem_alloc` (guards against double-free)."},
    {"mem_read_bytes", "`mem_read_bytes(ptr, size)`\nReads `size` bytes from native memory into a `bytes` value."},
    {"mem_write_bytes", "`mem_write_bytes(ptr, data)`\nWrites `bytes` or `text` into native memory at `ptr`."},
    {"struct_pack", "`struct_pack(format, values)`\nPacks a list of values into `bytes` using `<`/`>`/`!`/`=` endianness and format codes (`bBhHiIqQf d?x`)."},
    {"struct_unpack", "`struct_unpack(format, bytes)`\nUnpacks `bytes` into a list of values according to `format`."},
    {"ffi_callback", "`ffi_callback(fn, signature)`\nCreates a C-callable function pointer trampoline for `fn` matching `signature` (e.g. `\"ptr, ptr -> i32\"`)."},
    {"ffi_callback_free", "`ffi_callback_free(cb)`\nReleases a callback trampoline slot allocated by `ffi_callback`."},
    {"sha512", "`sha512(data)`\nComputes the FIPS 180-4 SHA-512 digest as 128 lowercase hex characters."},
    {"blake2b", "`blake2b(data, out_len, key)`\nComputes RFC 7693 BLAKE2b (`out_len` 1..64, optional `key` or `null`) as lowercase hex."},
    {"aes256_gcm_encrypt", "`aes256_gcm_encrypt(key, nonce, plaintext, aad)`\nEncrypts with AES-256-GCM, returning `ciphertext || 16-byte tag`."},
    {"aes256_gcm_decrypt", "`aes256_gcm_decrypt(key, nonce, ciphertext_and_tag, aad)`\nVerifies the 16-byte tag in constant time and decrypts AES-256-GCM."},
    {"chacha20_poly1305_encrypt", "`chacha20_poly1305_encrypt(key, nonce, plaintext, aad)`\nEncrypts with RFC 8439 ChaCha20-Poly1305, returning `ciphertext || 16-byte tag`."},
    {"chacha20_poly1305_decrypt", "`chacha20_poly1305_decrypt(key, nonce, ciphertext_and_tag, aad)`\nVerifies the Poly1305 tag in constant time and decrypts."},
    {"x25519_keypair", "`x25519_keypair()`\nGenerates an X25519 keypair map `{\"private\": bytes(32), \"public\": bytes(32)}`."},
    {"x25519_shared", "`x25519_shared(private_key, peer_public_key)`\nComputes the 32-byte RFC 7748 X25519 shared secret."},
    {"ed25519_keypair", "`ed25519_keypair()`\nGenerates an Ed25519 keypair map `{\"private\": bytes(32), \"public\": bytes(32)}`."},
    {"ed25519_sign", "`ed25519_sign(private_key, message)`\nSigns `message` with RFC 8032 PureEd25519, returning a 64-byte signature."},
    {"ed25519_verify", "`ed25519_verify(public_key, message, signature)`\nVerifies an RFC 8032 Ed25519 signature, returning `true` or `false`."},
    {"argon2id", "`argon2id(password, salt, time_cost, mem_kib, parallelism, hash_len)`\nDerives a key using RFC 9106 Argon2id."},
    {"deflate_compress", "`deflate_compress(data)`\nCompresses `bytes` or `text` into RFC 1951 DEFLATE `bytes`."},
    {"deflate_decompress", "`deflate_decompress(data)`\nDecompresses RFC 1951 DEFLATE `bytes` (up to 64 MiB)."},
    {"gzip_compress", "`gzip_compress(data)`\nCompresses `bytes` or `text` into RFC 1952 gzip `bytes`."},
    {"gzip_decompress", "`gzip_decompress(data)`\nDecompresses RFC 1952 gzip `bytes` with CRC32 and ISIZE verification."},
    {"zip_create", "`zip_create(path, entries_map)`\nCreates a ZIP archive at `path` from a map of `{entry_name: bytes_or_text}`."},
    {"zip_list", "`zip_list(path)`\nReturns a list of entry names inside a ZIP archive."},
    {"zip_read", "`zip_read(path, name)`\nReads and verifies an entry from a ZIP archive as `bytes`."},
    {"parse_toml", "`parse_toml(text)`\nParses TOML text into an Enlang map."},
    {"to_toml", "`to_toml(map)`\nSerializes an Enlang map to deterministic TOML text."},
    {"parse_yaml", "`parse_yaml(text)`\nParses practical YAML text into Enlang values."},
    {"async", "`async function name with params:` / `async action name(params):`\nDefines a concurrent task function that spawns its body via `spawn_task` and returns a task handle."},
    {"await", "`await task`\nWaits for a task handle to complete and returns its result (re-raising any task error)."},
    {"wait", "`wait for task`\nPlain-English form of `await task`: waits for a task handle and returns its result."},
    {"wait for", "`wait for task`\nPlain-English form of `await task`: waits for a task handle and returns its result."},
    {"net_set_nonblocking", "`net_set_nonblocking(conn, enabled)`\nSets or clears non-blocking mode (`O_NONBLOCK` / `FIONBIO`) on a socket handle."},
    {"reactor_new", "`reactor_new()`\nCreates a native OS event-loop reactor (`epoll` on Linux, `kqueue` on macOS/BSD, `WSAPoll` on Windows)."},
    {"reactor_add", "`reactor_add(reactor, conn, events)`\nRegisters `conn` on `reactor` for `\"read\"`, `\"write\"`, or `\"readwrite\"` events."},
    {"reactor_mod", "`reactor_mod(reactor, conn, events)`\nUpdates event interest (`\"read\"`, `\"write\"`, or `\"readwrite\"`) for `conn` on `reactor`."},
    {"reactor_remove", "`reactor_remove(reactor, conn)`\nUnregisters `conn` from `reactor`."},
    {"reactor_wait", "`reactor_wait(reactor, timeout_ms)`\nWaits up to `timeout_ms` ms and returns a list of `{\"conn\", \"readable\", \"writable\", \"closed\"}` event maps."},
    {"reactor_close", "`reactor_close(reactor)`\nCloses a reactor handle and releases its OS resources."},
    /* Wave 3 Ergonomics, Contracts/Generics & SIMD Tensors */
    {"contract", "`contract Name:`\nDeclares an interface/protocol contract listing required method signatures that classes can adopt with `follows` / `implements`."},
    {"interface", "`interface Name:`\nCompact synonym for `contract Name:`."},
    {"follows", "`class C follows ContractName:`\nDeclares that `C` implements `ContractName`, checked statically by `enlng check` and at runtime with `is a`."},
    {"implements", "`class C implements InterfaceName:`\nCompact synonym for `follows`."},
    {"yield", "`yield value`\nSuspends execution of a generator function and produces `value` for the next `next(g)` call."},
    {"produce", "`produce value`\nPlain-English synonym for `yield value` inside a generator function."},
    {"where", "`when expr is:` / `case when ... where guard:`\nAttaches a guard condition to a structural pattern match arm, or filters a comprehension."},
    {"gives", "`action f(x: T) gives R:`\nPlain-English return type annotation in function signatures."},
    {"giving", "`function f with x as <T> giving <R>:`\nAlternate Plain-English return type annotation in function signatures."},
    {"next", "`next(generator)`\nAdvances a generator to its next `yield`/`produce` value, returning `null` when exhausted."},
    {"gen_done", "`gen_done(generator)`\nReturns `true` if the generator has finished running."},
    {"error_type", "`error_type(err)`\nReturns the runtime or custom error type name (e.g. `\"ValueError\"`) caught by `on error`."},
    {"tensor", "`tensor(nested_list)`\nCreates a 32-byte-aligned contiguous `f64` N-dimensional tensor from nested numbers."},
    {"tensor_f32", "`tensor_f32(nested_list)`\nCreates a 32-byte-aligned contiguous `f32` N-dimensional tensor from nested numbers."},
    {"tensor_zeros", "`tensor_zeros(shape)`\nCreates a zero-initialized `f64` tensor of the given shape list."},
    {"tensor_ones", "`tensor_ones(shape)`\nCreates an `f64` tensor filled with `1.0`."},
    {"tensor_full", "`tensor_full(shape, value)`\nCreates an `f64` tensor filled with `value`."},
    {"tensor_arange", "`tensor_arange(start, stop, step)`\nCreates a 1D `f64` tensor with evenly spaced values from `start` up to `< stop`."},
    {"tensor_linspace", "`tensor_linspace(start, stop, count)`\nCreates a 1D `f64` tensor with `count` evenly spaced points from `start` to `stop`."},
    {"tensor_eye", "`tensor_eye(n)`\nCreates an `n x n` `f64` identity matrix tensor."},
    {"tensor_shape", "`tensor_shape(t)`\nReturns the list of axis sizes of tensor `t`."},
    {"tensor_ndim", "`tensor_ndim(t)`\nReturns the number of dimensions (rank) of tensor `t`."},
    {"tensor_size", "`tensor_size(t)`\nReturns the total element count of tensor `t`."},
    {"tensor_dtype", "`tensor_dtype(t)`\nReturns `\"f64\"` or `\"f32\"`."},
    {"tensor_reshape", "`tensor_reshape(t, new_shape)`\nReturns a new tensor with `new_shape` (supports a single `-1` inferred dimension)."},
    {"tensor_transpose", "`tensor_transpose(t)`\nTransposes a 2D matrix or reverses the axes of an N-D tensor."},
    {"tensor_get", "`tensor_get(t, index_or_coords)`\nReads a scalar element by flat index or `[i, j, ...]` coordinates."},
    {"tensor_set", "`tensor_set(t, index_or_coords, value)`\nWrites a scalar element in a non-frozen tensor."},
    {"tensor_to_list", "`tensor_to_list(t)`\nConverts a tensor back into nested Enlang lists."},
    {"tensor_add", "`tensor_add(a, b)`\nElementwise SIMD addition (`tensor + tensor` or `tensor + scalar`)."},
    {"tensor_sub", "`tensor_sub(a, b)`\nElementwise SIMD subtraction."},
    {"tensor_mul", "`tensor_mul(a, b)`\nElementwise SIMD multiplication."},
    {"tensor_div", "`tensor_div(a, b)`\nElementwise SIMD division (rejects division by zero)."},
    {"tensor_scale", "`tensor_scale(t, scalar)`\nMultiplies all tensor elements by `scalar` using SIMD kernels."},
    {"tensor_dot", "`tensor_dot(a, b)`\nComputes the dot product of two 1D tensors of matching size using SIMD FMA/multiply-add."},
    {"tensor_matmul", "`tensor_matmul(a, b)`\nMatrix multiplication supporting 1D@1D, 2D@1D, and 2D@2D tensors via SIMD kernels."},
    {"tensor_sum", "`tensor_sum(t)`\nSums all elements of tensor `t`."},
    {"tensor_mean", "`tensor_mean(t)`\nComputes the arithmetic mean of all elements of tensor `t`."},
    {"tensor_min", "`tensor_min(t)`\nReturns the minimum element of tensor `t`."},
    {"tensor_max", "`tensor_max(t)`\nReturns the maximum element of tensor `t`."},
    {"tensor_relu", "`tensor_relu(t)`\nApplies elementwise ReLU (`max(0, x)`) using SIMD kernels."},
    {"tensor_softmax", "`tensor_softmax(t)`\nApplies numerically stable softmax along the last axis (`1D` or `N-D`) for `f64`/`f32` tensors."},
    {"tensor_norm", "`tensor_norm(t)`\nComputes the Euclidean L2 norm of tensor `t`."},
    {"tensor_simd_backend", "`tensor_simd_backend()`\nReturns the compiled SIMD backend (`\"avx2\"`, `\"neon\"`, or `\"scalar\"`)."},
};

/* A few built-in functions, to offer when finishing a word. */
static const char *LSP_BUILTINS[] = {
    "count", "sum", "abs", "round", "floor", "ceil", "sqrt", "pow", "min", "max", "unique",
    "to_number", "to_text", "append", "length", "upper", "lower", "split", "join", "replace",
    "read_file", "write_file", "delete_file", "sleep", "time_now", "random_number", "json_parse",
    "json_text", "run_together", "map", "filter", "range", "reduce", "keys", "values",
    "http_get", "http_post", "http_request", "run_command", "exec_process", "check", "is_kind",
    "print", "type_of", "bytes_new", "bytes_from_text", "bytes_to_text", "bytes_len", "bytes_get",
    "bytes_set", "bytes_slice", "bytes_concat", "bytes_read_file", "bytes_write_file",
    "bytes_to_hex", "bytes_from_hex", "bytes_to_base64", "bytes_from_base64",
    "random_bytes", "hmac_sha256", "pbkdf2_sha256", "secure_equal", "crc32",
    "net_set_timeout", "net_poll", "udp_open", "udp_send", "udp_recv", "udp_close",
    "error_trace",
    "bytes_ptr", "mem_alloc", "mem_free", "mem_read_bytes", "mem_write_bytes",
    "ptr_read_i8", "ptr_read_u8", "ptr_read_i16", "ptr_read_i32", "ptr_read_i64",
    "ptr_read_f32", "ptr_read_f64", "ptr_read_ptr",
    "ptr_write_i8", "ptr_write_u8", "ptr_write_i16", "ptr_write_i32", "ptr_write_i64",
    "ptr_write_f32", "ptr_write_f64", "ptr_write_ptr",
    "struct_pack", "struct_unpack", "ffi_callback", "ffi_callback_free",
    "sha512", "blake2b", "aes256_gcm_encrypt", "aes256_gcm_decrypt",
    "chacha20_poly1305_encrypt", "chacha20_poly1305_decrypt",
    "x25519_keypair", "x25519_shared", "ed25519_keypair", "ed25519_sign", "ed25519_verify",
    "argon2id",
    "deflate_compress", "deflate_decompress", "gzip_compress", "gzip_decompress",
    "zip_create", "zip_list", "zip_read",
    "parse_toml", "to_toml", "parse_yaml",
    "on_signal", "poll_signals",
    "tty_is_terminal", "tty_size", "tty_raw_begin", "tty_raw_end", "tty_read_key",
    /* Wave 2 Concurrency, Reactor, HTTP/WS & TLS builtins */
    "channel", "channel_send", "channel_recv", "channel_try_recv", "channel_close", "channel_select",
    "mutex_new", "mutex_lock", "mutex_unlock",
    "atomic_new", "atomic_load", "atomic_store", "atomic_add", "atomic_cas",
    "spawn_task", "task_join", "task_done", "run_pool", "cpu_count", "await_all", "await_any",
    "net_set_nonblocking", "reactor_new", "reactor_add", "reactor_mod",
    "reactor_remove", "reactor_wait", "reactor_close",
    "sha1", "http_server_new", "http_route", "http_use", "http_serve_static",
    "http_server_start", "http_server_start_tls", "http_server_stop", "http_server_port",
    "parse_multipart", "http_sse_format",
    "ws_upgrade", "ws_connect", "ws_send_text", "ws_send_bytes", "ws_recv", "ws_ping", "ws_close",
    "tls_available", "tls_info", "tls_connect", "tls_listen", "tls_server_port",
    "tls_accept", "tls_send", "tls_recv", "tls_close", "tls_peer_info",
    /* Wave 3 Ergonomics & Tensor SIMD builtins */
    "next", "gen_done", "error_type",
    "tensor", "tensor_f32", "tensor_zeros", "tensor_ones", "tensor_full",
    "tensor_arange", "tensor_linspace", "tensor_eye", "tensor_shape",
    "tensor_ndim", "tensor_size", "tensor_dtype", "tensor_reshape",
    "tensor_transpose", "tensor_get", "tensor_set", "tensor_to_list",
    "tensor_add", "tensor_sub", "tensor_mul", "tensor_div", "tensor_scale",
    "tensor_dot", "tensor_matmul", "tensor_sum", "tensor_mean", "tensor_min",
    "tensor_max", "tensor_relu", "tensor_softmax", "tensor_norm", "tensor_simd_backend"};

static const char *LSP_KEYWORDS[] = {
    "remember", "freeze", "show", "display", "when", "otherwise", "for each", "for", "repeat",
    "function", "from", "give", "check that", "test", "try", "on error as", "fail", "use", "stop the program",
    "run together:", "ask", "swap", "sort", "serve", "blueprint", "class", "contract", "interface",
    "follows", "implements", "method", "global", "defer", "always do:", "async", "await", "wait for",
    "yield", "produce", "where", "gives", "giving",
    "is a number", "is a whole number", "is a small number", "is a small float",
    "is an unsigned whole number", "is a boolean", "is a bytes",
    "is a text", "is a list", "is a map", "is a pointer", "is a generator", "is a tensor",
    "small float", "unsigned whole number", "boolean", "bytes", "generator", "tensor",
    "f32", "u64", "bool", "i64", "i32", "f64", "cstr", "ptr",
    "is in", "contains", "every", "true",
    "false", "null", "and", "or", "not", "plus", "minus", "times", "divided by", "type enlng"};

static const char *lsp_doc_for(const char *word) {
  for (size_t i = 0; i < sizeof(LSP_DOCS) / sizeof(LSP_DOCS[0]); i++)
    if (!strcmp(LSP_DOCS[i].word, word)) return LSP_DOCS[i].doc;
  return NULL;
}

/* ---------------------------------------------------------------- reply */
static void lsp_reply(JV *id, const char *result_json) {
  LspBuf b = {0};
  lb_add(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
  if (id && id->t == 3) lb_quote(&b, id->str);
  else if (id && id->t == 2) lb_int(&b, (long)id->num);
  else lb_add(&b, "null");
  lb_add(&b, ",\"result\":");
  lb_add(&b, result_json);
  lb_add(&b, "}");
  lsp_send(b.s);
  free(b.s);
}

static void lsp_error(JV *id, int code, const char *msg) {
  LspBuf b = {0};
  lb_add(&b, "{\"jsonrpc\":\"2.0\",\"id\":");
  if (id && id->t == 3) lb_quote(&b, id->str);
  else if (id && id->t == 2) lb_int(&b, (long)id->num);
  else lb_add(&b, "null");
  lb_add(&b, ",\"error\":{\"code\":");
  lb_int(&b, code);
  lb_add(&b, ",\"message\":");
  lb_quote(&b, msg);
  lb_add(&b, "}}");
  lsp_send(b.s);
  free(b.s);
}

/* Reads the file as the parser does and publishes what it finds wrong. */
static void lsp_diagnose(LspDoc *d) {
  LspBuf b = {0};
  lb_add(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
  lb_quote(&b, d->uri);
  lb_add(&b, ",\"diagnostics\":[");
  Lexer lx;
  lexer_init(&lx, d->text);
  lexer_tokenize(&lx);
  Parser ps;
  parser_init(&ps, lx.tokens, lx.token_count);
  char path[1024];
  lsp_uri_path(d->uri, path, sizeof(path));
  parser_set_source_file(path);
  g_lift_counter = 0;
  g_hidden_n = 0;
  ASTNode *prog = parser_parse_program(&ps);
  if (ps.has_error || !prog) {
    int line = ps.error_line > 0 ? ps.error_line - 1 : 0, len;
    const char *l = lsp_line(d->text, line, &len);
    int s = 0;
    while (s < len && (l[s] == ' ' || l[s] == '\t')) s++;
    lb_add(&b, "{\"range\":{\"start\":{\"line\":");
    lb_int(&b, line);
    lb_add(&b, ",\"character\":");
    lb_int(&b, lsp_byte_to_col(l, s));
    lb_add(&b, "},\"end\":{\"line\":");
    lb_int(&b, line);
    lb_add(&b, ",\"character\":");
    lb_int(&b, lsp_byte_to_col(l, len));
    lb_add(&b, "}},\"severity\":1,\"source\":\"enlng\",\"message\":");
    lb_quote(&b, ps.error_msg);
    lb_add(&b, "}");
  } else {
    EnlngCheckDiag *diags = NULL;
    int ndiags = 0;
    enlng_check_program(prog, &diags, &ndiags);
    for (int i = 0; i < ndiags; i++) {
      int line = diags[i].line > 0 ? diags[i].line - 1 : 0, len = 0;
      const char *l = lsp_line(d->text, line, &len);
      int s = 0;
      while (s < len && (l[s] == ' ' || l[s] == '\t')) s++;
      if (i > 0) lb_add(&b, ",");
      lb_add(&b, "{\"range\":{\"start\":{\"line\":");
      lb_int(&b, line);
      lb_add(&b, ",\"character\":");
      lb_int(&b, lsp_byte_to_col(l, s));
      lb_add(&b, "},\"end\":{\"line\":");
      lb_int(&b, line);
      lb_add(&b, ",\"character\":");
      lb_int(&b, lsp_byte_to_col(l, len));
      lb_add(&b, "}},\"severity\":");
      lb_int(&b, diags[i].severity);
      lb_add(&b, ",\"code\":");
      lb_quote(&b, diags[i].code);
      lb_add(&b, ",\"source\":\"enlng\",\"message\":");
      lb_quote(&b, diags[i].message);
      lb_add(&b, "}");
    }
    free(diags);
    ast_free(prog);
  }
  lexer_free(&lx);
  lb_add(&b, "]}}");
  lsp_send(b.s);
  free(b.s);
}

typedef struct {
  bool is_ffi;
  char name[96];
  char lib[128];
  char sym[128];
  char params[16][64];
  char param_kinds[16][32];
  int param_count;
  char ret_kind[32];
} LspFfiInfo;

static int lsp_line_indent(const char *s, int len) {
  int ind = 0;
  for (int i = 0; i < len; i++) {
    if (s[i] == ' ') ind++;
    else if (s[i] == '\t') ind += 4;
    else break;
  }
  return ind;
}

static bool lsp_tok_eq(const Token *t, const char *w) {
  return t && t->type == ENLNG_TOKEN_IDENTIFIER && t->text && !strcmp(t->text, w);
}

static int lsp_read_kind(const Token *toks, int ntok, int idx, char *out, size_t sz) {
  if (idx < ntok && (lsp_tok_eq(&toks[idx], "a") || lsp_tok_eq(&toks[idx], "an")))
    idx++;
  if (idx + 2 < ntok && lsp_tok_eq(&toks[idx], "unsigned") &&
      lsp_tok_eq(&toks[idx + 1], "whole") && lsp_tok_eq(&toks[idx + 2], "number")) {
    snprintf(out, sz, "unsigned whole number");
    return idx + 3;
  }
  if (idx + 1 < ntok && lsp_tok_eq(&toks[idx], "whole") && lsp_tok_eq(&toks[idx + 1], "number")) {
    snprintf(out, sz, "whole number");
    return idx + 2;
  }
  if (idx + 1 < ntok && lsp_tok_eq(&toks[idx], "small") && lsp_tok_eq(&toks[idx + 1], "number")) {
    snprintf(out, sz, "small number");
    return idx + 2;
  }
  if (idx + 1 < ntok && lsp_tok_eq(&toks[idx], "small") && lsp_tok_eq(&toks[idx + 1], "float")) {
    snprintf(out, sz, "small float");
    return idx + 2;
  }
  if (idx < ntok && (lsp_tok_eq(&toks[idx], "number") || lsp_tok_eq(&toks[idx], "decimal") ||
                     lsp_tok_eq(&toks[idx], "text") || lsp_tok_eq(&toks[idx], "pointer") ||
                     lsp_tok_eq(&toks[idx], "boolean") || lsp_tok_eq(&toks[idx], "bool") ||
                     lsp_tok_eq(&toks[idx], "bytes") || lsp_tok_eq(&toks[idx], "f32") ||
                     lsp_tok_eq(&toks[idx], "u64") || lsp_tok_eq(&toks[idx], "i64") ||
                     lsp_tok_eq(&toks[idx], "i32") || lsp_tok_eq(&toks[idx], "f64") ||
                     lsp_tok_eq(&toks[idx], "cstr") || lsp_tok_eq(&toks[idx], "ptr"))) {
    snprintf(out, sz, "%s", toks[idx].text);
    return idx + 1;
  }
  return -1;
}

/* Inspect a function definition at def_line to extract C FFI signature metadata. */
static bool lsp_get_ffi_info(const char *text, int def_line, LspFfiInfo *info) {
  memset(info, 0, sizeof(*info));
  int hdr_len = 0;
  const char *start = lsp_line(text, def_line, &hdr_len);
  int hdr_ind = lsp_line_indent(start, hdr_len);
  const char *end = start + hdr_len;
  const char *cur = end;
  while (*cur) {
    if (*cur == '\r') cur++;
    if (*cur == '\n') cur++;
    else break;
    if (!*cur) break;
    const char *ls = cur;
    const char *le = ls;
    while (*le && *le != '\n' && *le != '\r') le++;
    int ll = (int)(le - ls);
    int ind = lsp_line_indent(ls, ll);
    int k = 0;
    while (k < ll && (ls[k] == ' ' || ls[k] == '\t')) k++;
    bool blank_or_comment = (k == ll || ls[k] == '#');
    if (!blank_or_comment && ind <= hdr_ind) break;
    end = le;
    cur = le;
  }
  size_t slen = (size_t)(end - start);
  char *snip = (char *)malloc(slen + 2);
  memcpy(snip, start, slen);
  snip[slen] = '\n';
  snip[slen + 1] = '\0';

  Lexer lx;
  lexer_init(&lx, snip);
  lexer_tokenize(&lx);

  int i = 0, n = lx.token_count;
  while (i < n && (lx.tokens[i].type == ENLNG_TOKEN_NEWLINE || lx.tokens[i].type == ENLNG_TOKEN_INDENT))
    i++;
  if (i >= n || lx.tokens[i].type != ENLNG_TOKEN_FUNCTION) {
    lexer_free(&lx); free(snip); return false;
  }
  i++;
  if (i >= n || lx.tokens[i].type != ENLNG_TOKEN_IDENTIFIER) {
    lexer_free(&lx); free(snip); return false;
  }
  snprintf(info->name, sizeof(info->name), "%s", lx.tokens[i].text);
  i++;
  if (i < n && lx.tokens[i].type == ENLNG_TOKEN_WITH) {
    i++;
    while (i < n && lx.tokens[i].type == ENLNG_TOKEN_IDENTIFIER) {
      if (info->param_count < 16) {
        snprintf(info->params[info->param_count], 64, "%s", lx.tokens[i].text);
        snprintf(info->param_kinds[info->param_count], 32, "unknown");
        info->param_count++;
      }
      i++;
      if (i < n && lx.tokens[i].type == ENLNG_TOKEN_COMMA) i++;
      else break;
    }
  } else if (i < n && lx.tokens[i].type == ENLNG_TOKEN_LPAREN) {
    i++;
    while (i < n && lx.tokens[i].type == ENLNG_TOKEN_IDENTIFIER) {
      if (info->param_count < 16) {
        snprintf(info->params[info->param_count], 64, "%s", lx.tokens[i].text);
        snprintf(info->param_kinds[info->param_count], 32, "unknown");
        info->param_count++;
      }
      i++;
      if (i < n && lx.tokens[i].type == ENLNG_TOKEN_COMMA) i++;
      else break;
    }
    if (i < n && lx.tokens[i].type == ENLNG_TOKEN_RPAREN) i++;
  }
  if (i >= n || lx.tokens[i].type != ENLNG_TOKEN_FROM) {
    lexer_free(&lx); free(snip); return false;
  }
  i++;
  if (i >= n || lx.tokens[i].type != ENLNG_TOKEN_STRING_LITERAL) {
    lexer_free(&lx); free(snip); return false;
  }
  snprintf(info->lib, sizeof(info->lib), "%s", lx.tokens[i].text);
  i++;
  if (i + 1 < n && lx.tokens[i].type == ENLNG_TOKEN_AS &&
      lx.tokens[i + 1].type == ENLNG_TOKEN_STRING_LITERAL) {
    snprintf(info->sym, sizeof(info->sym), "%s", lx.tokens[i + 1].text);
    i += 2;
  }
  info->is_ffi = true;
  snprintf(info->ret_kind, sizeof(info->ret_kind), "nothing");

  while (i < n && lx.tokens[i].type != ENLNG_TOKEN_COLON) i++;
  if (i < n && lx.tokens[i].type == ENLNG_TOKEN_COLON) i++;
  while (i < n && lx.tokens[i].type != ENLNG_TOKEN_EOF) {
    while (i < n && (lx.tokens[i].type == ENLNG_TOKEN_NEWLINE ||
                     lx.tokens[i].type == ENLNG_TOKEN_INDENT ||
                     lx.tokens[i].type == ENLNG_TOKEN_DEDENT))
      i++;
    if (i >= n || lx.tokens[i].type == ENLNG_TOKEN_EOF) break;
    if (lsp_tok_eq(&lx.tokens[i], "check") && i + 2 < n &&
        lx.tokens[i + 1].type == ENLNG_TOKEN_IDENTIFIER &&
        lx.tokens[i + 2].type == ENLNG_TOKEN_EQ) {
      const char *pname = lx.tokens[i + 1].text;
      char kind_buf[32];
      int next = lsp_read_kind(lx.tokens, n, i + 3, kind_buf, sizeof(kind_buf));
      if (next > 0) {
        for (int p = 0; p < info->param_count; p++) {
          if (!strcmp(info->params[p], pname)) {
            snprintf(info->param_kinds[p], 32, "%s", kind_buf);
            break;
          }
        }
        i = next;
      }
    } else if (lx.tokens[i].type == ENLNG_TOKEN_GIVE) {
      i++;
      if (i < n && (lx.tokens[i].type == ENLNG_TOKEN_NULL || lsp_tok_eq(&lx.tokens[i], "void"))) {
        snprintf(info->ret_kind, sizeof(info->ret_kind), "nothing");
        i++;
      } else {
        char kind_buf[32];
        int next = lsp_read_kind(lx.tokens, n, i, kind_buf, sizeof(kind_buf));
        if (next > 0) {
          snprintf(info->ret_kind, sizeof(info->ret_kind), "%s", kind_buf);
          i = next;
        }
      }
    }
    while (i < n && lx.tokens[i].type != ENLNG_TOKEN_NEWLINE && lx.tokens[i].type != ENLNG_TOKEN_EOF)
      i++;
  }

  lexer_free(&lx);
  free(snip);
  return true;
}

static void lsp_hover(JV *id, JV *params) {
  JV *td = js_get(params, "textDocument"), *pos = js_get(params, "position");
  LspDoc *d = lsp_doc(js_str(td, "uri") ? js_str(td, "uri") : "");
  char word[96];
  if (!d || !lsp_word_at(d->text, js_int(pos, "line", 0), js_int(pos, "character", 0), word, sizeof(word))) {
    lsp_reply(id, "null");
    return;
  }
  LspDef defs[512];
  int nd = lsp_defs(d->text, defs, 512);
  LspBuf b = {0};
  for (int i = 0; i < nd; i++)
    if (!strcmp(defs[i].name, word) && defs[i].kind != 13) {
      LspFfiInfo fi;
      if (defs[i].kind == 12 && lsp_get_ffi_info(d->text, defs[i].line, &fi)) {
        LspBuf md = {0};
        lb_add(&md, "```enlng\nfunction ");
        lb_add(&md, fi.name);
        if (fi.param_count > 0) {
          lb_add(&md, " with ");
          for (int p = 0; p < fi.param_count; p++) {
            if (p > 0) lb_add(&md, ", ");
            lb_add(&md, fi.params[p]);
          }
        }
        lb_add(&md, " from \"");
        lb_add(&md, fi.lib);
        lb_add(&md, "\"");
        if (fi.sym[0] && strcmp(fi.sym, fi.name) != 0) {
          lb_add(&md, " as \"");
          lb_add(&md, fi.sym);
          lb_add(&md, "\"");
        }
        lb_add(&md, "\n```\n");
        if (fi.param_count > 0) {
          lb_add(&md, "Parameters: ");
          for (int p = 0; p < fi.param_count; p++) {
            if (p > 0) lb_add(&md, ", ");
            lb_add(&md, "`");
            lb_add(&md, fi.params[p]);
            lb_add(&md, "` (");
            lb_add(&md, fi.param_kinds[p]);
            lb_add(&md, ")");
          }
          lb_add(&md, "\n\n");
        } else {
          lb_add(&md, "Parameters: none\n\n");
        }
        lb_add(&md, "Returns: ");
        lb_add(&md, fi.ret_kind);
        lb_add(&md, "\n\nMade on line ");
        lb_int(&md, defs[i].line + 1);
        lb_add(&md, ".");
        lb_add(&b, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
        lb_quote(&b, md.s);
        lb_add(&b, "}}");
        free(md.s);
        lsp_reply(id, b.s);
        free(b.s);
        return;
      }
      int len;
      const char *l = lsp_line(d->text, defs[i].line, &len);
      while (len > 0 && (*l == ' ' || *l == '\t')) { l++; len--; }
      char head[300];
      snprintf(head, sizeof(head), "%.*s", len > 280 ? 280 : len, l);
      char md[600];
      snprintf(md, sizeof(md), "```enlng\n%s\n```\nMade on line %d.", head, defs[i].line + 1);
      lb_add(&b, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
      lb_quote(&b, md);
      lb_add(&b, "}}");
      lsp_reply(id, b.s);
      free(b.s);
      return;
    }
  const char *doc = lsp_doc_for(word);
  if (doc) {
    lb_add(&b, "{\"contents\":{\"kind\":\"markdown\",\"value\":");
    lb_quote(&b, doc);
    lb_add(&b, "}}");
    lsp_reply(id, b.s);
  } else {
    lsp_reply(id, "null");
  }
  free(b.s);
}

static void lsp_item(LspBuf *b, int *first, const char *label, int kind, const char *detail) {
  if (!*first) lb_add(b, ",");
  *first = 0;
  lb_add(b, "{\"label\":");
  lb_quote(b, label);
  lb_add(b, ",\"kind\":");
  lb_int(b, kind);
  if (detail) {
    lb_add(b, ",\"detail\":");
    lb_quote(b, detail);
  }
  lb_add(b, "}");
}

static void lsp_complete(JV *id, JV *params) {
  JV *td = js_get(params, "textDocument");
  LspDoc *d = lsp_doc(js_str(td, "uri") ? js_str(td, "uri") : "");
  LspBuf b = {0};
  int first = 1;
  lb_add(&b, "[");
  if (d) {
    LspDef defs[512];
    int nd = lsp_defs(d->text, defs, 512);
    for (int i = 0; i < nd; i++) {
      char detail[160];
      const char *det = defs[i].kind == 12 ? "function" : defs[i].kind == 5 ? "class" : "name";
      if (defs[i].kind == 12) {
        LspFfiInfo fi;
        if (lsp_get_ffi_info(d->text, defs[i].line, &fi)) {
          snprintf(detail, sizeof(detail), "C function from \"%s\"", fi.lib);
          det = detail;
        }
      }
      lsp_item(&b, &first, defs[i].name, defs[i].kind == 12 ? 3 : defs[i].kind == 6 ? 2 : defs[i].kind == 5 ? 7 : 6,
               det);
    }
  }
  for (size_t i = 0; i < sizeof(LSP_BUILTINS) / sizeof(LSP_BUILTINS[0]); i++)
    lsp_item(&b, &first, LSP_BUILTINS[i], 3, "built-in");
  for (size_t i = 0; i < sizeof(LSP_KEYWORDS) / sizeof(LSP_KEYWORDS[0]); i++)
    lsp_item(&b, &first, LSP_KEYWORDS[i], 14, NULL);
  lb_add(&b, "]");
  lsp_reply(id, b.s);
  free(b.s);
}

static void lsp_range(LspBuf *b, const char *text, const LspDef *d) {
  int len;
  const char *l = lsp_line(text, d->line, &len);
  lb_add(b, "{\"start\":{\"line\":");
  lb_int(b, d->line);
  lb_add(b, ",\"character\":");
  lb_int(b, lsp_byte_to_col(l, d->col));
  lb_add(b, "},\"end\":{\"line\":");
  lb_int(b, d->line);
  lb_add(b, ",\"character\":");
  lb_int(b, lsp_byte_to_col(l, d->col + d->len));
  lb_add(b, "}}");
}

static void lsp_definition(JV *id, JV *params) {
  JV *td = js_get(params, "textDocument"), *pos = js_get(params, "position");
  LspDoc *d = lsp_doc(js_str(td, "uri") ? js_str(td, "uri") : "");
  char word[96];
  if (!d || !lsp_word_at(d->text, js_int(pos, "line", 0), js_int(pos, "character", 0), word, sizeof(word))) {
    lsp_reply(id, "null");
    return;
  }
  LspDef defs[512];
  int nd = lsp_defs(d->text, defs, 512);
  for (int i = 0; i < nd; i++)
    if (!strcmp(defs[i].name, word)) {
      LspBuf b = {0};
      lb_add(&b, "{\"uri\":");
      lb_quote(&b, d->uri);
      lb_add(&b, ",\"range\":");
      lsp_range(&b, d->text, &defs[i]);
      lb_add(&b, "}");
      lsp_reply(id, b.s);
      free(b.s);
      return;
    }
  lsp_reply(id, "null");
}

static void lsp_symbols(JV *id, JV *params) {
  JV *td = js_get(params, "textDocument");
  LspDoc *d = lsp_doc(js_str(td, "uri") ? js_str(td, "uri") : "");
  LspBuf b = {0};
  lb_add(&b, "[");
  if (d) {
    LspDef defs[512];
    int nd = lsp_defs(d->text, defs, 512), first = 1;
    for (int i = 0; i < nd; i++) {
      if (!first) lb_add(&b, ",");
      first = 0;
      lb_add(&b, "{\"name\":");
      lb_quote(&b, defs[i].name);
      if (defs[i].kind == 12) {
        LspFfiInfo fi;
        if (lsp_get_ffi_info(d->text, defs[i].line, &fi)) {
          char det[160];
          snprintf(det, sizeof(det), "from \"%s\"", fi.lib);
          lb_add(&b, ",\"detail\":");
          lb_quote(&b, det);
        }
      }
      lb_add(&b, ",\"kind\":");
      lb_int(&b, defs[i].kind);
      lb_add(&b, ",\"range\":");
      lsp_range(&b, d->text, &defs[i]);
      lb_add(&b, ",\"selectionRange\":");
      lsp_range(&b, d->text, &defs[i]);
      lb_add(&b, "}");
    }
  }
  lb_add(&b, "]");
  lsp_reply(id, b.s);
  free(b.s);
}

static void lsp_range_span(LspBuf *b, const char *l, int line0, int sb, int eb) {
  lb_add(b, "{\"start\":{\"line\":");
  lb_int(b, line0);
  lb_add(b, ",\"character\":");
  lb_int(b, lsp_byte_to_col(l, sb));
  lb_add(b, "},\"end\":{\"line\":");
  lb_int(b, line0);
  lb_add(b, ",\"character\":");
  lb_int(b, lsp_byte_to_col(l, eb));
  lb_add(b, "}}");
}

static bool lsp_tok_span(const char *text, const Token *t, const char **line_ptr,
                         int *line0_out, int *sb_out, int *eb_out) {
  if (!t || t->type != ENLNG_TOKEN_IDENTIFIER || !t->text || !t->text[0])
    return false;
  int line0 = t->line - 1;
  if (line0 < 0)
    return false;
  int llen = 0;
  const char *l = lsp_line(text, line0, &llen);
  int sb = (t->col - 1) + (t->from_at ? 1 : 0);
  int idlen = (int)strlen(t->text);
  if (sb < 0 || sb + idlen > llen)
    return false;
  if (strncmp(l + sb, t->text, (size_t)idlen) != 0)
    return false;
  if (t->from_at && (t->col < 2 || l[t->col - 2] != '@'))
    return false;
  *line_ptr = l;
  *line0_out = line0;
  *sb_out = sb;
  *eb_out = sb + idlen;
  return true;
}

static bool lsp_ident_at(const char *text, int line0, int char0, char *out,
                         size_t sz) {
  int llen = 0;
  const char *l = lsp_line(text, line0, &llen);
  int b_pos = lsp_col_to_byte(l, llen, char0);
  Lexer lx;
  lexer_init(&lx, text);
  lexer_tokenize(&lx);
  bool found = false;
  for (int i = 0; i < lx.token_count; i++) {
    const Token *t = &lx.tokens[i];
    if (t->line != line0 + 1)
      continue;
    const char *lp = NULL;
    int l0 = 0, sb = 0, eb = 0;
    if (!lsp_tok_span(text, t, &lp, &l0, &sb, &eb))
      continue;
    int hit_start = t->from_at ? (sb - 1) : sb;
    if (b_pos >= hit_start && b_pos <= eb) {
      if (strlen(t->text) < sz) {
        snprintf(out, sz, "%s", t->text);
        found = true;
      }
      break;
    }
  }
  lexer_free(&lx);
  return found;
}

static bool lsp_is_decl_site(const Lexer *lx, int idx, const LspDef *defs, int nd,
                             const char *target, int line0, int sb) {
  for (int k = 0; k < nd; k++) {
    if (!strcmp(defs[k].name, target) && defs[k].line == line0 && defs[k].col == sb)
      return true;
  }
  if (idx > 0 && (lx->tokens[idx - 1].type == ENLNG_TOKEN_REMEMBER ||
                  lx->tokens[idx - 1].type == ENLNG_TOKEN_FREEZE))
    return true;
  /* Check function parameter declaration on the same line */
  int line = lx->tokens[idx].line;
  int fn_idx = -1;
  for (int j = idx; j >= 0 && lx->tokens[j].line == line; j--) {
    if (lx->tokens[j].type == ENLNG_TOKEN_FUNCTION) {
      fn_idx = j;
      break;
    }
  }
  if (fn_idx >= 0 && idx > fn_idx + 1) {
    bool in_params = false;
    for (int j = fn_idx + 2; j < idx; j++) {
      if (lx->tokens[j].type == ENLNG_TOKEN_COLON ||
          lx->tokens[j].type == ENLNG_TOKEN_FROM) {
        in_params = false;
        break;
      }
      if (lx->tokens[j].type == ENLNG_TOKEN_WITH ||
          lx->tokens[j].type == ENLNG_TOKEN_LPAREN)
        in_params = true;
    }
    if (in_params && (lx->tokens[idx - 1].type == ENLNG_TOKEN_WITH ||
                      lx->tokens[idx - 1].type == ENLNG_TOKEN_LPAREN ||
                      lx->tokens[idx - 1].type == ENLNG_TOKEN_COMMA))
      return true;
  }
  return false;
}

static void lsp_references(JV *id, JV *params) {
  JV *td = js_get(params, "textDocument"), *pos = js_get(params, "position");
  JV *ctx = js_get(params, "context");
  JV *inc = js_get(ctx, "includeDeclaration");
  bool include_decl = !(inc && inc->t == 1 && inc->num == 0);
  LspDoc *d = lsp_doc(js_str(td, "uri") ? js_str(td, "uri") : "");
  char target[96];
  if (!d || !lsp_ident_at(d->text, js_int(pos, "line", 0),
                          js_int(pos, "character", 0), target, sizeof(target))) {
    lsp_reply(id, "[]");
    return;
  }
  LspDef defs[512];
  int nd = lsp_defs(d->text, defs, 512);
  Lexer lx;
  lexer_init(&lx, d->text);
  lexer_tokenize(&lx);

  LspBuf b = {0};
  lb_add(&b, "[");
  int first = 1;
  for (int i = 0; i < lx.token_count; i++) {
    const Token *t = &lx.tokens[i];
    if (t->type != ENLNG_TOKEN_IDENTIFIER || !t->text || strcmp(t->text, target) != 0)
      continue;
    const char *l = NULL;
    int line0 = 0, sb = 0, eb = 0;
    if (!lsp_tok_span(d->text, t, &l, &line0, &sb, &eb))
      continue;
    if (!include_decl && lsp_is_decl_site(&lx, i, defs, nd, target, line0, sb))
      continue;
    if (!first) lb_add(&b, ",");
    first = 0;
    lb_add(&b, "{\"uri\":");
    lb_quote(&b, d->uri);
    lb_add(&b, ",\"range\":");
    lsp_range_span(&b, l, line0, sb, eb);
    lb_add(&b, "}");
  }
  lb_add(&b, "]");
  lexer_free(&lx);
  lsp_reply(id, b.s);
  free(b.s);
}

static bool lsp_valid_rename_ident(const char *name) {
  if (!name || !name[0] || strlen(name) >= 96)
    return false;
  if (!isalpha((unsigned char)name[0]) && name[0] != '_')
    return false;
  for (const char *p = name + 1; *p; p++) {
    if (!isalnum((unsigned char)*p) && *p != '_')
      return false;
  }
  Lexer lx;
  lexer_init(&lx, name);
  lexer_tokenize(&lx);
  bool ok = (lx.token_count == 2 &&
             lx.tokens[0].type == ENLNG_TOKEN_IDENTIFIER &&
             lx.tokens[1].type == ENLNG_TOKEN_EOF &&
             lx.tokens[0].text && strcmp(lx.tokens[0].text, name) == 0);
  lexer_free(&lx);
  return ok;
}

static void lsp_rename(JV *id, JV *params) {
  JV *td = js_get(params, "textDocument"), *pos = js_get(params, "position");
  const char *new_name = js_str(params, "newName");
  if (!lsp_valid_rename_ident(new_name)) {
    lsp_error(id, -32602, "Invalid identifier or reserved keyword for rename.");
    return;
  }
  LspDoc *d = lsp_doc(js_str(td, "uri") ? js_str(td, "uri") : "");
  char target[96];
  if (!d || !lsp_ident_at(d->text, js_int(pos, "line", 0),
                          js_int(pos, "character", 0), target, sizeof(target))) {
    lsp_reply(id, "null");
    return;
  }
  Lexer lx;
  lexer_init(&lx, d->text);
  lexer_tokenize(&lx);

  LspBuf b = {0};
  lb_add(&b, "{\"changes\":{");
  lb_quote(&b, d->uri);
  lb_add(&b, ":[");
  int first = 1;
  for (int i = 0; i < lx.token_count; i++) {
    const Token *t = &lx.tokens[i];
    if (t->type != ENLNG_TOKEN_IDENTIFIER || !t->text || strcmp(t->text, target) != 0)
      continue;
    const char *l = NULL;
    int line0 = 0, sb = 0, eb = 0;
    if (!lsp_tok_span(d->text, t, &l, &line0, &sb, &eb))
      continue;
    if (!first) lb_add(&b, ",");
    first = 0;
    lb_add(&b, "{\"range\":");
    lsp_range_span(&b, l, line0, sb, eb);
    lb_add(&b, ",\"newText\":");
    lb_quote(&b, new_name);
    lb_add(&b, "}");
  }
  lb_add(&b, "]}}");
  lexer_free(&lx);
  lsp_reply(id, b.s);
  free(b.s);
}

static bool lsp_find_user_fn_sig(const char *text, const char *callee,
                                 char params_out[16][64], int *pcount_out) {
  Lexer lx;
  lexer_init(&lx, text);
  lexer_tokenize(&lx);
  bool found = false;
  for (int i = 0; i + 1 < lx.token_count; i++) {
    if (lx.tokens[i].type == ENLNG_TOKEN_FUNCTION &&
        lx.tokens[i + 1].type == ENLNG_TOKEN_IDENTIFIER &&
        lx.tokens[i + 1].text && strcmp(lx.tokens[i + 1].text, callee) == 0) {
      int j = i + 2;
      int cnt = 0;
      if (j < lx.token_count &&
          (lx.tokens[j].type == ENLNG_TOKEN_WITH ||
           lx.tokens[j].type == ENLNG_TOKEN_LPAREN)) {
        bool parens = (lx.tokens[j].type == ENLNG_TOKEN_LPAREN);
        j++;
        while (j < lx.token_count) {
          EnlngTokenType tt = lx.tokens[j].type;
          if (tt == ENLNG_TOKEN_COLON || tt == ENLNG_TOKEN_FROM ||
              tt == ENLNG_TOKEN_NEWLINE || tt == ENLNG_TOKEN_EOF ||
              (parens && tt == ENLNG_TOKEN_RPAREN))
            break;
          if (tt == ENLNG_TOKEN_IDENTIFIER && lx.tokens[j].text) {
            if (cnt < 16) {
              snprintf(params_out[cnt], 64, "%s", lx.tokens[j].text);
              cnt++;
            }
            j++;
            /* Skip optional default value `as <expr>` or `= <expr>` */
            if (j < lx.token_count &&
                (lx.tokens[j].type == ENLNG_TOKEN_AS ||
                 lx.tokens[j].type == ENLNG_TOKEN_ASSIGN)) {
              int pd = 0;
              j++;
              while (j < lx.token_count) {
                EnlngTokenType dt = lx.tokens[j].type;
                if (dt == ENLNG_TOKEN_LPAREN || dt == ENLNG_TOKEN_LBRACKET ||
                    dt == ENLNG_TOKEN_LBRACE)
                  pd++;
                else if ((dt == ENLNG_TOKEN_RPAREN || dt == ENLNG_TOKEN_RBRACKET ||
                          dt == ENLNG_TOKEN_RBRACE) &&
                         pd > 0)
                  pd--;
                else if (pd == 0 &&
                         (dt == ENLNG_TOKEN_COMMA || dt == ENLNG_TOKEN_COLON ||
                          dt == ENLNG_TOKEN_FROM || dt == ENLNG_TOKEN_NEWLINE ||
                          dt == ENLNG_TOKEN_EOF ||
                          (parens && dt == ENLNG_TOKEN_RPAREN)))
                  break;
                j++;
              }
            }
            if (j < lx.token_count && lx.tokens[j].type == ENLNG_TOKEN_COMMA)
              j++;
          } else {
            j++;
          }
        }
      }
      *pcount_out = cnt;
      found = true;
      break;
    }
  }
  lexer_free(&lx);
  return found;
}

static bool lsp_builtin_sig(const char *callee, char params_out[16][64],
                            int *pcount_out) {
  static const struct {
    const char *name;
    const char *p[6];
    int n;
  } tbl[] = {
      {"bytes_new", {"length"}, 1},
      {"bytes_from_text", {"text"}, 1},
      {"bytes_to_text", {"bytes"}, 1},
      {"bytes_len", {"bytes"}, 1},
      {"bytes_get", {"bytes", "index"}, 2},
      {"bytes_set", {"bytes", "index", "byte"}, 3},
      {"bytes_slice", {"bytes", "start", "end"}, 3},
      {"bytes_concat", {"a", "b"}, 2},
      {"bytes_read_file", {"path"}, 1},
      {"bytes_write_file", {"bytes", "path"}, 2},
      {"bytes_to_hex", {"bytes"}, 1},
      {"bytes_from_hex", {"hex"}, 1},
      {"bytes_to_base64", {"bytes"}, 1},
      {"bytes_from_base64", {"base64"}, 1},
      {"random_bytes", {"count"}, 1},
      {"hmac_sha256", {"key", "message"}, 2},
      {"pbkdf2_sha256", {"password", "salt", "iterations", "dk_len"}, 4},
      {"secure_equal", {"a", "b"}, 2},
      {"crc32", {"data"}, 1},
      {"exec_process", {"argv_list", "stdin_text"}, 2},
      {"net_set_timeout", {"conn", "timeout_ms"}, 2},
      {"net_poll", {"sockets", "timeout_ms"}, 2},
      {"udp_open", {"port"}, 1},
      {"udp_send", {"sock", "host", "port", "data"}, 4},
      {"udp_recv", {"sock", "max_bytes"}, 2},
      {"udp_close", {"sock"}, 1},
      {"http_request", {"method", "url", "headers", "body", "timeout_ms"}, 5},
      {"error_trace", {NULL}, 0},
      {"read_file", {"path"}, 1},
      {"write_file", {"path", "text"}, 2},
      {"append_file", {"path", "text"}, 2},
      {"replace", {"text", "old", "new"}, 3},
      {"split", {"text", "sep"}, 2},
      {"join", {"list", "sep"}, 2},
      {"contains", {"container", "item"}, 2},
      {"append", {"list", "item"}, 2},
      {"slc", {"container", "start", "end"}, 3},
      {"check", {"condition", "message"}, 2},
      {"type_of", {"value"}, 1},
      {"to_text", {"value"}, 1},
      {"to_number", {"value"}, 1},
      {"pow", {"base", "exp"}, 2},
      {"min", {"a", "b"}, 2},
      {"max", {"a", "b"}, 2},
      {"random_number", {"low", "high"}, 2},
      /* Wave 1 FFI v2 builtins */
      {"bytes_ptr", {"bytes"}, 1},
      {"mem_alloc", {"size"}, 1},
      {"mem_free", {"ptr"}, 1},
      {"mem_read_bytes", {"ptr", "size"}, 2},
      {"mem_write_bytes", {"ptr", "data"}, 2},
      {"ptr_read_i8", {"ptr", "offset"}, 2},
      {"ptr_read_u8", {"ptr", "offset"}, 2},
      {"ptr_read_i16", {"ptr", "offset"}, 2},
      {"ptr_read_i32", {"ptr", "offset"}, 2},
      {"ptr_read_i64", {"ptr", "offset"}, 2},
      {"ptr_read_f32", {"ptr", "offset"}, 2},
      {"ptr_read_f64", {"ptr", "offset"}, 2},
      {"ptr_read_ptr", {"ptr", "offset"}, 2},
      {"ptr_write_i8", {"ptr", "offset", "value"}, 3},
      {"ptr_write_u8", {"ptr", "offset", "value"}, 3},
      {"ptr_write_i16", {"ptr", "offset", "value"}, 3},
      {"ptr_write_i32", {"ptr", "offset", "value"}, 3},
      {"ptr_write_i64", {"ptr", "offset", "value"}, 3},
      {"ptr_write_f32", {"ptr", "offset", "value"}, 3},
      {"ptr_write_f64", {"ptr", "offset", "value"}, 3},
      {"ptr_write_ptr", {"ptr", "offset", "value"}, 3},
      {"struct_pack", {"format", "values"}, 2},
      {"struct_unpack", {"format", "bytes"}, 2},
      {"ffi_callback", {"fn", "signature"}, 2},
      {"ffi_callback_free", {"callback"}, 1},
      /* Wave 1 Crypto v2 builtins */
      {"sha512", {"data"}, 1},
      {"blake2b", {"data", "out_len", "key"}, 3},
      {"aes256_gcm_encrypt", {"key", "nonce", "plaintext", "aad"}, 4},
      {"aes256_gcm_decrypt", {"key", "nonce", "ciphertext_and_tag", "aad"}, 4},
      {"chacha20_poly1305_encrypt", {"key", "nonce", "plaintext", "aad"}, 4},
      {"chacha20_poly1305_decrypt", {"key", "nonce", "ciphertext_and_tag", "aad"}, 4},
      {"x25519_keypair", {NULL}, 0},
      {"x25519_shared", {"private_key", "peer_public_key"}, 2},
      {"ed25519_keypair", {NULL}, 0},
      {"ed25519_sign", {"private_key", "message"}, 2},
      {"ed25519_verify", {"public_key", "message", "signature"}, 3},
      {"argon2id", {"password", "salt", "time_cost", "mem_kib", "parallelism", "hash_len"}, 6},
      /* Wave 1 Compression & Formats builtins */
      {"deflate_compress", {"data"}, 1},
      {"deflate_decompress", {"data"}, 1},
      {"gzip_compress", {"data"}, 1},
      {"gzip_decompress", {"data"}, 1},
      {"zip_create", {"path", "entries_map"}, 2},
      {"zip_list", {"path"}, 1},
      {"zip_read", {"path", "name"}, 2},
      {"parse_toml", {"text"}, 1},
      {"to_toml", {"map"}, 1},
      {"parse_yaml", {"text"}, 1},
      /* Wave 1 OS Signals & Raw TTY builtins */
      {"on_signal", {"sig_name", "handler"}, 2},
      {"poll_signals", {NULL}, 0},
      {"tty_is_terminal", {NULL}, 0},
      {"tty_size", {NULL}, 0},
      {"tty_raw_begin", {NULL}, 0},
      {"tty_raw_end", {NULL}, 0},
      {"tty_read_key", {"timeout_ms"}, 1},
      /* Wave 2 Concurrency builtins */
      {"channel", {"capacity"}, 1},
      {"channel_send", {"ch", "value"}, 2},
      {"channel_recv", {"ch"}, 1},
      {"channel_try_recv", {"ch"}, 1},
      {"channel_close", {"ch"}, 1},
      {"channel_select", {"channels", "timeout_ms"}, 2},
      {"mutex_new", {NULL}, 0},
      {"mutex_lock", {"mutex"}, 1},
      {"mutex_unlock", {"mutex"}, 1},
      {"atomic_new", {"initial"}, 1},
      {"atomic_load", {"atomic"}, 1},
      {"atomic_store", {"atomic", "value"}, 2},
      {"atomic_add", {"atomic", "delta"}, 2},
      {"atomic_cas", {"atomic", "expected", "desired"}, 3},
      {"spawn_task", {"fn"}, 1},
      {"task_join", {"task"}, 1},
      {"task_done", {"task"}, 1},
      {"run_pool", {"fns", "max_workers"}, 2},
      {"cpu_count", {NULL}, 0},
      {"await_all", {"tasks"}, 1},
      {"await_any", {"tasks"}, 1},
      /* Wave 2 Native Reactor builtins */
      {"net_set_nonblocking", {"conn", "enabled"}, 2},
      {"reactor_new", {NULL}, 0},
      {"reactor_add", {"reactor", "conn", "events"}, 3},
      {"reactor_mod", {"reactor", "conn", "events"}, 3},
      {"reactor_remove", {"reactor", "conn"}, 2},
      {"reactor_wait", {"reactor", "timeout_ms"}, 2},
      {"reactor_close", {"reactor"}, 1},
      /* Wave 2 HTTP/1.1 & WebSocket builtins */
      {"sha1", {"data"}, 1},
      {"http_server_new", {NULL}, 0},
      {"http_route", {"server", "method", "pattern", "handler"}, 4},
      {"http_use", {"server", "middleware"}, 2},
      {"http_serve_static", {"server", "prefix", "dir"}, 3},
      {"http_server_start", {"server", "port"}, 2},
      {"http_server_start_tls", {"server", "port", "cert_pem", "key_pem"}, 4},
      {"http_server_stop", {"server"}, 1},
      {"http_server_port", {"server"}, 1},
      {"parse_multipart", {"content_type", "body"}, 2},
      {"http_sse_format", {"event", "data", "id"}, 3},
      {"ws_upgrade", {"conn", "headers"}, 2},
      {"ws_connect", {"url", "headers"}, 2},
      {"ws_send_text", {"ws", "text"}, 2},
      {"ws_send_bytes", {"ws", "bytes"}, 2},
      {"ws_recv", {"ws"}, 1},
      {"ws_ping", {"ws", "payload"}, 2},
      {"ws_close", {"ws", "code", "reason"}, 3},
      /* Wave 2 TLS builtins */
      {"tls_available", {NULL}, 0},
      {"tls_info", {NULL}, 0},
      {"tls_connect", {"host", "port", "options"}, 3},
      {"tls_listen", {"port", "cert_pem", "key_pem"}, 3},
      {"tls_server_port", {"server"}, 1},
      {"tls_accept", {"server"}, 1},
      {"tls_send", {"conn", "data"}, 2},
      {"tls_recv", {"conn", "max_bytes"}, 2},
      {"tls_close", {"conn"}, 1},
      {"tls_peer_info", {"conn"}, 1},
  };
  for (size_t i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
    if (strcmp(tbl[i].name, callee) == 0) {
      for (int k = 0; k < tbl[i].n && k < 16; k++)
        snprintf(params_out[k], 64, "%s", tbl[i].p[k]);
      *pcount_out = tbl[i].n;
      return true;
    }
  }
  int arity = enlng_builtin_arity(callee);
  if (arity >= 0) {
    if (arity > 16)
      arity = 16;
    for (int k = 0; k < arity; k++)
      snprintf(params_out[k], 64, "arg%d", k + 1);
    *pcount_out = arity;
    return true;
  }
  return false;
}

static void lsp_signature_help(JV *id, JV *params) {
  JV *td = js_get(params, "textDocument"), *pos = js_get(params, "position");
  LspDoc *d = lsp_doc(js_str(td, "uri") ? js_str(td, "uri") : "");
  if (!d) {
    lsp_reply(id, "null");
    return;
  }
  int line0 = js_int(pos, "line", 0);
  int char0 = js_int(pos, "character", 0);
  int llen = 0;
  const char *l = lsp_line(d->text, line0, &llen);
  int b_pos = lsp_col_to_byte(l, llen, char0);

  typedef struct {
    char callee[96];
    int param_idx;
    int inner_br;
  } SigFrame;
  SigFrame stk[32];
  int depth = 0;
  char in_q = '\0';

  for (int i = 0; i < b_pos; i++) {
    char c = l[i];
    if (in_q) {
      if (c == '\\' && i + 1 < b_pos) {
        i++;
        continue;
      }
      if (c == in_q)
        in_q = '\0';
      continue;
    }
    if (c == '#') {
      depth = 0;
      break;
    }
    if (c == '"' || c == '\'') {
      in_q = c;
      continue;
    }
    if (c == '(') {
      if (depth < 32) {
        int e = i;
        while (e > 0 && (l[e - 1] == ' ' || l[e - 1] == '\t'))
          e--;
        int s = e;
        while (s > 0 && lsp_word_char(l[s - 1]))
          s--;
        stk[depth].callee[0] = '\0';
        if (e > s && (size_t)(e - s) < sizeof(stk[depth].callee) &&
            (isalpha((unsigned char)l[s]) || l[s] == '_')) {
          memcpy(stk[depth].callee, l + s, (size_t)(e - s));
          stk[depth].callee[e - s] = '\0';
        }
        stk[depth].param_idx = 0;
        stk[depth].inner_br = 0;
        depth++;
      }
    } else if (c == ')') {
      if (depth > 0)
        depth--;
    } else if (c == '[' || c == '{') {
      if (depth > 0)
        stk[depth - 1].inner_br++;
    } else if (c == ']' || c == '}') {
      if (depth > 0 && stk[depth - 1].inner_br > 0)
        stk[depth - 1].inner_br--;
    } else if (c == ',') {
      if (depth > 0 && stk[depth - 1].inner_br == 0)
        stk[depth - 1].param_idx++;
    }
  }

  int chosen = -1;
  for (int k = depth - 1; k >= 0; k--) {
    if (stk[k].callee[0] != '\0') {
      chosen = k;
      break;
    }
  }
  if (chosen < 0) {
    lsp_reply(id, "null");
    return;
  }

  const char *callee = stk[chosen].callee;
  char sig_params[16][64];
  int pcount = 0;
  bool resolved = lsp_find_user_fn_sig(d->text, callee, sig_params, &pcount);
  if (!resolved)
    resolved = lsp_builtin_sig(callee, sig_params, &pcount);
  if (!resolved) {
    lsp_reply(id, "null");
    return;
  }

  int active_param = stk[chosen].param_idx;
  if (pcount == 0)
    active_param = 0;
  else if (active_param >= pcount)
    active_param = pcount - 1;

  LspBuf lbl = {0};
  lb_add(&lbl, callee);
  lb_add(&lbl, "(");
  for (int p = 0; p < pcount; p++) {
    if (p > 0)
      lb_add(&lbl, ", ");
    lb_add(&lbl, sig_params[p]);
  }
  lb_add(&lbl, ")");

  LspBuf b = {0};
  lb_add(&b, "{\"signatures\":[{\"label\":");
  lb_quote(&b, lbl.s);
  lb_add(&b, ",\"parameters\":[");
  for (int p = 0; p < pcount; p++) {
    if (p > 0)
      lb_add(&b, ",");
    lb_add(&b, "{\"label\":");
    lb_quote(&b, sig_params[p]);
    lb_add(&b, "}");
  }
  lb_add(&b, "]}],\"activeSignature\":0,\"activeParameter\":");
  lb_int(&b, active_param);
  lb_add(&b, "}");
  free(lbl.s);
  lsp_reply(id, b.s);
  free(b.s);
}

static void lsp_handle(JV *msg) {
  const char *method = js_str(msg, "method");
  JV *id = js_get(msg, "id");
  JV *params = js_get(msg, "params");
  if (!method) return;
  if (!strcmp(method, "initialize")) {
    char reply[1024];
    snprintf(reply, sizeof(reply),
             "{\"capabilities\":{\"textDocumentSync\":1,\"hoverProvider\":true,"
             "\"completionProvider\":{},\"definitionProvider\":true,\"documentSymbolProvider\":true,"
             "\"referencesProvider\":true,\"renameProvider\":true,"
             "\"signatureHelpProvider\":{\"triggerCharacters\":[\"(\",\",\",\" \"]}},"
             "\"serverInfo\":{\"name\":\"enlng\",\"version\":\"%s\"}}",
             ENLNG_VERSION);
    lsp_reply(id, reply);
  } else if (!strcmp(method, "shutdown")) {
    lsp_reply(id, "null");
  } else if (!strcmp(method, "exit")) {
    exit(0);
  } else if (!strcmp(method, "textDocument/didOpen")) {
    JV *td = js_get(params, "textDocument");
    const char *uri = js_str(td, "uri"), *text = js_str(td, "text");
    if (uri && text) {
      LspDoc *d = lsp_store(uri, text);
      if (d) lsp_diagnose(d);
    }
  } else if (!strcmp(method, "textDocument/didChange")) {
    JV *td = js_get(params, "textDocument"), *chg = js_get(params, "contentChanges");
    const char *uri = js_str(td, "uri");
    if (uri && chg && chg->t == 4 && chg->n > 0) {
      const char *text = js_str(chg->items[chg->n - 1], "text");
      LspDoc *old = lsp_doc(uri);
      int lines_before = old && old->text ? lsp_count_lines(old->text) : -1;
      if (text) {
        LspDoc *d = lsp_store(uri, text);
        /* every key press would read the whole file again, so a change inside
           a line waits for the next Enter or save */
        if (d && lsp_count_lines(text) != lines_before) lsp_diagnose(d);
      }
    }
  } else if (!strcmp(method, "textDocument/didSave")) {
    JV *td = js_get(params, "textDocument");
    const char *uri = js_str(td, "uri");
    LspDoc *d = uri ? lsp_doc(uri) : NULL;
    const char *text = js_str(params, "text");
    if (d && text) lsp_store(uri, text);
    if (d) lsp_diagnose(lsp_doc(uri));
  } else if (!strcmp(method, "textDocument/didClose")) {
    JV *td = js_get(params, "textDocument");
    const char *uri = js_str(td, "uri");
    if (uri) {
      LspBuf b = {0};
      lb_add(&b, "{\"jsonrpc\":\"2.0\",\"method\":\"textDocument/publishDiagnostics\",\"params\":{\"uri\":");
      lb_quote(&b, uri);
      lb_add(&b, ",\"diagnostics\":[]}}");
      lsp_send(b.s);
      free(b.s);
      for (int i = 0; i < g_ndocs; i++)
        if (!strcmp(g_docs[i].uri, uri)) {
          free(g_docs[i].uri);
          free(g_docs[i].text);
          g_docs[i] = g_docs[--g_ndocs];
          break;
        }
    }
  } else if (!strcmp(method, "textDocument/hover")) {
    lsp_hover(id, params);
  } else if (!strcmp(method, "textDocument/completion")) {
    lsp_complete(id, params);
  } else if (!strcmp(method, "textDocument/definition")) {
    lsp_definition(id, params);
  } else if (!strcmp(method, "textDocument/documentSymbol")) {
    lsp_symbols(id, params);
  } else if (!strcmp(method, "textDocument/references")) {
    lsp_references(id, params);
  } else if (!strcmp(method, "textDocument/rename")) {
    lsp_rename(id, params);
  } else if (!strcmp(method, "textDocument/signatureHelp")) {
    lsp_signature_help(id, params);
  } else if (id) {
    lsp_error(id, -32601, "This request is not supported.");
  }
}

static int lsp_is_length(const char *h) {
  static const char name[] = "content-length:";
  for (size_t i = 0; i < sizeof(name) - 1; i++)
    if (tolower((unsigned char)h[i]) != name[i]) return 0;
  return 1;
}

int enlng_lsp(void) {
#ifdef _WIN32
  _setmode(_fileno(stdin), _O_BINARY);
  _setmode(_fileno(stdout), _O_BINARY);
#endif
  char header[512];
  for (;;) {
    long length = -1;
    while (fgets(header, sizeof(header), stdin)) {
      if (header[0] == '\r' || header[0] == '\n') break;
      if (lsp_is_length(header)) length = atol(header + 15);
    }
    if (length < 0 || feof(stdin)) return 0;
    if (length > 64 * 1024 * 1024) return 1;
    char *body = (char *)malloc((size_t)length + 1);
    size_t got = fread(body, 1, (size_t)length, stdin);
    body[got] = '\0';
    const char *p = body;
    JV *msg = js_parse(&p, 0);
    lsp_handle(msg);
    js_free(msg);
    free(body);
  }
}
