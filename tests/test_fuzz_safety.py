"""Comprehensive fuzz & safety stress-test suite for `enlng` and `enlngdb`.

Usage:
    python tests/test_fuzz_safety.py [enlng_exe] [enlngdb_exe]

Defaults:
    Windows: website/enlng.exe and website/enlngdb.exe
    POSIX:   ./enlng and ./enlngdb

Covers:
  - Empty / whitespace-only / huge-line (64KB+) / huge-identifier (8KB+)
  - Deeply nested parens/brackets ('(' * 2000, '[' * 2000) & blocks ('when true:' x 500)
  - Infinite / deep recursion past stack limit (must produce clean runtime error, never crash)
  - Unclosed strings, unclosed f-strings, invalid escapes, embedded NUL bytes, malformed UTF-8
  - Division/modulo by zero, out-of-bounds indexing, invalid type ops, malformed FFI calls
  - LSP JSON-RPC protocol & incremental malformed-document fuzzing
  - 220+ deterministic seeded pseudo-random mutated `.enlng` and 220+ `.enlngdb` inputs
"""
import json
import os
import random
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CASE_TIMEOUT = 8.0
LSP_TIMEOUT = 15.0

WINDOWS_CRASH_CODES = {
    0xC0000005,  # ACCESS_VIOLATION (3221225477)
    0xC00000FD,  # STACK_OVERFLOW (3221225725)
    0xC0000094,  # INTEGER_DIVIDE_BY_ZERO (3221225620)
    0xC0000095,  # INTEGER_OVERFLOW
    0xC0000096,  # PRIVILEGED_INSTRUCTION
    0xC000001D,  # ILLEGAL_INSTRUCTION
    0xC0000374,  # STATUS_HEAP_CORRUPTION
    0xC0000409,  # STATUS_STACK_BUFFER_OVERRUN
    0xC0000417,  # STATUS_INVALID_CRUNTIME_PARAMETER
    0x80000003,  # STATUS_BREAKPOINT
}


def resolve_defaults():
    pos = [a for a in sys.argv[1:] if not a.startswith("--")]
    flags = {a for a in sys.argv[1:] if a.startswith("--")}
    if os.name == "nt":
        d_enlng = os.path.join(ROOT, "website", "enlng.exe")
        d_enlngdb = os.path.join(ROOT, "website", "enlngdb.exe")
    else:
        d_enlng = os.path.join(ROOT, "enlng")
        d_enlngdb = os.path.join(ROOT, "enlngdb")
    enlng_exe = os.path.abspath(pos[0]) if len(pos) >= 1 else d_enlng
    enlngdb_exe = os.path.abspath(pos[1]) if len(pos) >= 2 else d_enlngdb
    run_enlng = "--enlngdb-only" not in flags
    run_enlngdb = "--enlng-only" not in flags
    return enlng_exe, enlngdb_exe, run_enlng, run_enlngdb


def is_crash_returncode(rc):
    if rc is None:
        return True
    if rc < 0:
        return True
    u32 = rc & 0xFFFFFFFF
    if u32 in WINDOWS_CRASH_CODES:
        return True
    if os.name == "nt" and 0xC0000000 <= u32 <= 0xDFFFFFFF:
        return True
    if os.name != "nt" and rc >= 128:
        # 128 + signal (SIGILL=4, SIGABRT=6, SIGFPE=8, SIGSEGV=11, etc.)
        return rc in (132, 134, 136, 139, 135)
    return False


def format_rc(rc):
    u32 = rc & 0xFFFFFFFF
    return f"{rc} (0x{u32:08X})"


def run_case(cmd, payload_bytes, filename, timeout=CASE_TIMEOUT):
    """Run a single fuzz payload inside an isolated temporary directory."""
    with tempfile.TemporaryDirectory(prefix="enlng-fuzz-") as work:
        fpath = os.path.join(work, filename)
        with open(fpath, "wb") as f:
            f.write(payload_bytes)
        full_cmd = cmd + [fpath]
        try:
            p = subprocess.run(
                full_cmd,
                cwd=work,
                input=b"",
                capture_output=True,
                timeout=timeout,
            )
            return (
                p.returncode,
                p.stdout.decode("utf-8", "replace"),
                p.stderr.decode("utf-8", "replace"),
                False,
            )
        except subprocess.TimeoutExpired:
            return (None, "", "TIMEOUT", True)


def build_enlng_edge_cases():
    cases = []

    # 1. Empty / whitespace-only
    cases.append(("empty", b""))
    cases.append(("spaces_newlines", b"   \n\t\r\n   \n"))
    cases.append(("header_only", b"type enlng\n"))
    cases.append(("comments_only", b"type enlng\n# hello\n// world\n"))

    # 2. Huge line (64KB+) & huge identifier (8KB+)
    huge_line = b"type enlng\nshow \"" + (b"A" * 70000) + b"\"\n"
    cases.append(("huge_line_string_70k", huge_line))
    huge_expr_line = b"type enlng\nshow " + b" + ".join([b"1"] * 18000) + b"\n"
    cases.append(("huge_line_expr_72k", huge_expr_line))
    huge_ident = b"x" * 9000
    cases.append(("huge_ident_9k_decl", b"type enlng\nremember " + huge_ident + b" as 42\nshow " + huge_ident + b"\n"))
    cases.append(("huge_ident_9k_call", b"type enlng\n" + huge_ident + b"(1, 2)\n"))
    huge_num = b"type enlng\nshow " + (b"9" * 9000) + b"\n"
    cases.append(("huge_number_9k", huge_num))

    # 3. Deeply nested parens / brackets / blocks
    cases.append(("unclosed_parens_2000", b"type enlng\nshow " + (b"(" * 2000) + b"1\n"))
    cases.append(("balanced_parens_2000", b"type enlng\nshow " + (b"(" * 2000) + b"1" + (b")" * 2000) + b"\n"))
    cases.append(("unclosed_brackets_2000", b"type enlng\nshow " + (b"[" * 2000) + b"1\n"))
    cases.append(("balanced_brackets_2000", b"type enlng\nshow " + (b"[" * 2000) + b"1" + (b"]" * 2000) + b"\n"))
    cases.append(("balanced_braces_2000", b"type enlng\nshow " + (b"{\"a\":" * 2000) + b"1" + (b"}" * 2000) + b"\n"))
    blocks = ["type enlng"]
    for i in range(500):
        blocks.append(("    " * i) + "when true:")
    blocks.append(("    " * 500) + "show 1")
    cases.append(("deep_when_blocks_500", ("\n".join(blocks) + "\n").encode("utf-8")))
    cases.append(("deep_singleline_when_500", b"type enlng\n" + (b"when true: " * 500) + b"show 1\n"))
    cases.append(("deep_otherwise_when_500", b"type enlng\nwhen false:\n    show 0\n" + (b"otherwise when false:\n    show 0\n" * 500)))
    cases.append(("deep_unary_not_2000", b"type enlng\nshow " + (b"not " * 2000) + b"true\n"))
    cases.append(("deep_of_chain_2000", b"type enlng\nshow " + (b"x of " * 2000) + b"y\n"))
    cases.append(("deep_postfix_dot_2000", b"type enlng\nshow x" + (b".a" * 2000) + b"\n"))
    cases.append(("deep_postfix_idx_2000", b"type enlng\nshow x" + (b"[0]" * 2000) + b"\n"))
    cases.append(("circular_use_self", b'type enlng\nuse "fuzz.enlng" as self_mod\nshow 1\n'))

    # 4. Infinite / deep recursion past stack limit
    cases.append((
        "infinite_recursion_fn",
        b"type enlng\nfunction rec with n:\n    give rec(n + 1)\nshow rec(1)\n",
    ))
    cases.append((
        "infinite_recursion_action",
        b"type enlng\naction loop(n):\n    return loop(n + 1)\nshow loop(1)\n",
    ))
    cases.append((
        "mutual_recursion",
        b"type enlng\nfunction ping with n:\n    give pong(n + 1)\nfunction pong with n:\n    give ping(n + 1)\nshow ping(1)\n",
    ))

    # 5. Unclosed strings, f-strings, invalid escapes, NUL bytes, malformed UTF-8
    cases.append(("unclosed_dquote", b'type enlng\nshow "hello world\n'))
    cases.append(("unclosed_squote", b"type enlng\nshow 'hello world\n"))
    cases.append(("unclosed_fstring_open", b'type enlng\nshow f"hello {1\n'))
    cases.append(("unclosed_fstring_brace", b'type enlng\nshow f"hello {\n'))
    cases.append(("unclosed_fstring_nested", b'type enlng\nshow f"hello {f"inner {1\n'))
    cases.append(("unclosed_lbrace_in_show", b"type enlng\nshow {1\n"))
    cases.append(("fstring_bad_expr_paren", b'type enlng\nwhen 1 < 2:\n    """"""show f"val={(1 \x99 2}"\notherwis Q  show "no"\n'))
    cases.append(("fstring_trailing_rbrace", b'type enlng\nwhen 1 < 2:\n    show f"val={1 + 2}" 2}"\noth 2}"\noth\notherwise:\n  o"\n\xe6'))
    cases.append(("fstring_empty_braces", b'type enlng\nshow f"{}"\n'))
    cases.append(("invalid_escapes", b'type enlng\nshow "\\x\\u12\\q\\"\n'))
    cases.append(("trailing_backslash_str", b'type enlng\nshow "abc\\'))
    cases.append(("embedded_nul_mid", b'type enlng\nremember a as 1\x00\nshow a\n'))
    cases.append(("embedded_nul_string", b'type enlng\nshow "hello\x00world"\n'))
    cases.append(("embedded_nul_header", b'type\x00 enlng\nshow 1\n'))
    cases.append(("malformed_utf8", b"type enlng\nshow \"\xff\xfe\x80\xc0\xed\xa0\x80\"\n"))
    cases.append(("malformed_utf8_raw", b"\xff\xfe\xfd\x80\xc0\xc1type enlng\n\x80\xffshow 1\n"))

    # 6. Div/mod by zero, OOB indexing, invalid type ops, malformed FFI
    cases.append(("div_by_zero_int", b"type enlng\nshow 10 / 0\n"))
    cases.append(("div_by_zero_float", b"type enlng\nshow 10.0 / 0.0\n"))
    cases.append(("mod_by_zero", b"type enlng\nshow 10 % 0\n"))
    cases.append(("int64_min_div_neg1", b"type enlng\nshow (-9223372036854775807 - 1) / -1\n"))
    cases.append(("int64_min_mod_neg1", b"type enlng\nshow (-9223372036854775807 - 1) % -1\n"))
    cases.append(("oob_list_pos", b"type enlng\nremember xs as [1, 2]\nshow xs[999]\n"))
    cases.append(("oob_list_neg", b"type enlng\nremember xs as [1, 2]\nshow xs[-999]\n"))
    cases.append(("oob_list_empty", b"type enlng\nremember xs as []\nshow xs[0]\n"))
    cases.append(("oob_str", b'type enlng\nshow "abc"[99]\n'))
    cases.append(("oob_map", b'type enlng\nremember m as {"a": 1}\nshow m["missing"]\n'))
    cases.append(("invalid_type_sub", b'type enlng\nshow "a" - 1\n'))
    cases.append(("invalid_type_add_null", b"type enlng\nshow null + 1\n"))
    cases.append(("invalid_type_div_str", b'type enlng\nshow true / "x"\n'))
    cases.append(("call_non_callable", b"type enlng\nremember x as 123\nshow x(1, 2)\n"))
    cases.append(("index_non_indexable", b"type enlng\nremember x as 123\nshow x[0]\n"))

    # Malformed FFI calls
    cases.append((
        "ffi_missing_lib",
        b'type enlng\nfunction ghost with x from "nonexistent_lib_fuzz_999.dll":\n    check that x is a whole number\n    give a whole number\nshow ghost(1)\n',
    ))
    cases.append((
        "ffi_empty_lib",
        b'type enlng\nfunction ghost with x from "":\n    give a whole number\nshow ghost(1)\n',
    ))
    cases.append((
        "ffi_bad_type_and_arity",
        b'type enlng\nfunction bad_ffi with a, b, c, d, e, f, g, h from "libm":\n    check that a is a banana\n    give a mystery\nshow bad_ffi(1)\n',
    ))
    cases.append((
        "ffi_missing_give",
        b'type enlng\nfunction no_give with x from "libm":\n    check that x is a whole number\nshow 1\n',
    ))
    cases.append((
        "ffi_null_lib_expr",
        b'type enlng\nfunction bad_from from 123:\n    give nothing\n',
    ))
    return cases


def build_enlngdb_edge_cases():
    cases = []
    cases.append(("db_empty", b""))
    cases.append(("db_whitespace", b"   \n\t\r\n"))
    cases.append(("db_header_only", b"type enlngdb\n"))
    cases.append(("db_huge_line_70k", b'type enlngdb\ncreate table t (id integer, name text);\ninsert into t with id 1, name "' + (b"A" * 70000) + b'";\n'))
    cases.append(("db_huge_ident_9k", b"type enlngdb\ncreate table " + (b"t" * 9000) + b" (id integer);\n"))
    cases.append(("db_deep_parens_2000", b"type enlngdb\nfind all from t where " + (b"(" * 2000) + b"id == 1" + (b")" * 2000) + b";\n"))
    cases.append(("db_unclosed_parens_2000", b"type enlngdb\nfind all from t where " + (b"(" * 2000) + b"id == 1;\n"))
    cases.append(("db_deep_brackets_2000", b"type enlngdb\n" + (b"[" * 2000) + b"1" + (b"]" * 2000) + b";\n"))
    cases.append(("db_unclosed_string", b'type enlngdb\ninsert into t with id 1, name "unterminated;\n'))
    cases.append(("db_invalid_escapes", b'type enlngdb\ninsert into t with id 1, name "\\x\\q\\";\n'))
    cases.append(("db_embedded_nul", b"type enlngdb\ncreate table t (id integer);\x00insert into t with id 1;\n"))
    cases.append(("db_malformed_utf8", b"type enlngdb\ninsert into t with id 1, name \"\xff\xfe\x80\xc0\";\n"))
    cases.append(("db_div_zero", b"type enlngdb\ncreate table t (id integer, v integer);\ninsert into t with id 1, v 10 / 0;\nfind all from t where v / 0 == 1;\n"))
    cases.append(("db_mod_zero", b"type enlngdb\ncreate table t (id integer, v integer);\ninsert into t with id 1, v 10 % 0;\n"))
    cases.append(("db_missing_table_query", b"type enlngdb\nfind all records from nonexistent_tbl where a == 1 and b == 2;\n"))
    cases.append(("db_many_semicolons", b"type enlngdb\n" + (b";" * 5000) + b"\n"))
    cases.append(("db_recursive_join_or_sub", b"type enlngdb\ncreate table a (id integer);\njoin a with a on id == id;\n"))
    return cases


def mutate_corpus(seeds, count, rng):
    """Generate `count` deterministic seeded pseudo-random mutated byte payloads."""
    mutations = []
    tokens = [
        b"type enlng\n", b"type enlngdb\n", b"function ", b"when ", b"otherwise:\n",
        b"remember ", b" as ", b"give ", b"show ", b"from ", b"check that ",
        b"create table ", b"insert into ", b"find all from ", b"where ", b"update ",
        b"delete from ", b"(", b")", b"[", b"]", b"{", b"}", b":", b";", b",",
        b'"', b"'", b'f"{', b"\\", b"\x00", b"\xff\xfe", b"\n    ", b" / 0 ", b" % 0 ",
        b"99999999999999999999", b"-1", b"null", b"true", b"false",
    ]
    for idx in range(count):
        base = bytearray(rng.choice(seeds))
        ops = rng.randint(1, 5)
        for _ in range(ops):
            choice = rng.randint(0, 6)
            if choice == 0 and len(base) > 0:
                pos = rng.randint(0, len(base) - 1)
                base[pos] = rng.randint(0, 255)
            elif choice == 1:
                pos = rng.randint(0, len(base))
                frag = rng.choice(tokens)
                base[pos:pos] = frag
            elif choice == 2 and len(base) > 2:
                a = rng.randint(0, len(base) - 1)
                b = rng.randint(a, min(len(base), a + 24))
                del base[a:b]
            elif choice == 3 and len(base) > 0:
                a = rng.randint(0, len(base) - 1)
                b = rng.randint(a, min(len(base), a + 16))
                chunk = bytes(base[a:b]) * rng.randint(2, 8)
                pos = rng.randint(0, len(base))
                base[pos:pos] = chunk
            elif choice == 4:
                pos = rng.randint(0, len(base))
                base[pos:pos] = bytes([0])
            elif choice == 5:
                pos = rng.randint(0, len(base))
                base[pos:pos] = b"(" * rng.randint(10, 120)
            else:
                pos = rng.randint(0, len(base))
                base[pos:pos] = bytes([rng.randint(0x80, 0xFF) for _ in range(4)])
        mutations.append((f"mut_{idx:03d}", bytes(base)))
    return mutations


def fuzz_lsp(enlng_exe):
    """Stress-test `enlng lsp` with edge documents, malformed JSON-RPC, NULs, and huge payloads."""
    results = []

    def send_raw(proc, raw_bytes):
        proc.stdin.write(raw_bytes)
        proc.stdin.flush()

    def send_msg(proc, obj):
        body = json.dumps(obj).encode("utf-8")
        frame = (f"Content-Length: {len(body)}\r\n\r\n").encode("ascii") + body
        send_raw(proc, frame)

    def read_msg(proc):
        length = None
        while True:
            line = proc.stdout.readline()
            if not line:
                return None
            s = line.strip()
            if not s:
                break
            if s.lower().startswith(b"content-length:"):
                length = int(s.split(b":", 1)[1].strip())
        if length is None or length < 0:
            return None
        data = proc.stdout.read(length)
        if len(data) < length:
            return None
        return json.loads(data.decode("utf-8", "replace"))

    # Session 1: Valid framing + hostile document contents (isolated sessions so a crash doesn't mask later cases)
    hostile_docs = [
        ("lsp_empty", ""),
        ("lsp_huge_line_70k", "type enlng\nshow \"" + ("A" * 70000) + "\"\n"),
        ("lsp_huge_ident_9k", "type enlng\nremember " + ("x" * 9000) + " as 1\n"),
        ("lsp_deep_parens_2000", "type enlng\nshow " + ("(" * 2000) + "1\n"),
        ("lsp_deep_brackets_2000", "type enlng\nshow " + ("[" * 2000) + "1\n"),
        ("lsp_deep_blocks_500", "type enlng\n" + "".join(("    " * i) + "when true:\n" for i in range(500))),
        ("lsp_deep_expr_chain_18k", "type enlng\nshow " + " + ".join(["1"] * 18000) + "\n"),
        ("lsp_unclosed_fstring", 'type enlng\nshow f"hello {1\n'),
        ("lsp_unclosed_str", 'type enlng\nshow "abc\\\n'),
        ("lsp_nul_char", "type enlng\nshow \"a\x00b\"\n"),
        ("lsp_ffi_malformed", 'type enlng\nfunction f with x, y from "missing.dll":\n    check that x is\n'),
        ("lsp_utf8_astral", 'type enlng\nshow "é 😀 🦀"\n'),
    ]

    with tempfile.TemporaryDirectory(prefix="enlng-lsp-fuzz-") as work:
        p = subprocess.Popen(
            [enlng_exe, "lsp"],
            cwd=work,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
        )
        try:
            send_msg(p, {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}})
            init_resp = read_msg(p)
            results.append(("lsp_initialize", init_resp is not None and "result" in init_resp, str(init_resp)))

            for idx, (name, text) in enumerate(hostile_docs):
                uri = f"file:///tmp/fuzz_{idx}.enlng"
                try:
                    send_msg(p, {
                        "jsonrpc": "2.0",
                        "method": "textDocument/didOpen",
                        "params": {"textDocument": {"uri": uri, "languageId": "enlng", "version": 1, "text": text}},
                    })
                    send_msg(p, {
                        "jsonrpc": "2.0",
                        "id": 100 + idx * 4,
                        "method": "textDocument/hover",
                        "params": {"textDocument": {"uri": uri}, "position": {"line": 9999, "character": 9999}},
                    })
                    send_msg(p, {
                        "jsonrpc": "2.0",
                        "id": 101 + idx * 4,
                        "method": "textDocument/completion",
                        "params": {"textDocument": {"uri": uri}, "position": {"line": 1, "character": 0}},
                    })
                    send_msg(p, {
                        "jsonrpc": "2.0",
                        "id": 102 + idx * 4,
                        "method": "textDocument/definition",
                        "params": {"textDocument": {"uri": uri}, "position": {"line": 1, "character": 5}},
                    })
                    send_msg(p, {
                        "jsonrpc": "2.0",
                        "id": 103 + idx * 4,
                        "method": "textDocument/documentSymbol",
                        "params": {"textDocument": {"uri": uri}},
                    })
                    got = False
                    while True:
                        m = read_msg(p)
                        if m is None:
                            break
                        if m.get("id") == 103 + idx * 4:
                            got = True
                            break
                    results.append((name, got, "LSP server stopped or dropped reply"))
                    if not got:
                        raise EOFError("LSP died")
                except (BrokenPipeError, OSError, EOFError) as exc:
                    if not any(r[0] == name for r in results):
                        results.append((name, False, repr(exc)))
                    try:
                        p.kill()
                        p.wait(timeout=2)
                    except Exception:
                        pass
                    p = subprocess.Popen(
                        [enlng_exe, "lsp"],
                        cwd=work,
                        stdin=subprocess.PIPE,
                        stdout=subprocess.PIPE,
                        stderr=subprocess.PIPE,
                    )
                    send_msg(p, {"jsonrpc": "2.0", "id": 1, "method": "initialize", "params": {"capabilities": {}}})
                    read_msg(p)

            send_msg(p, {"jsonrpc": "2.0", "id": 9999, "method": "shutdown", "params": None})
            read_msg(p)
            send_msg(p, {"jsonrpc": "2.0", "method": "exit", "params": None})
            rc = p.wait(timeout=LSP_TIMEOUT)
            results.append(("lsp_clean_shutdown", not is_crash_returncode(rc) and rc == 0, f"rc={format_rc(rc)}"))
        except Exception as exc:
            try:
                p.kill()
                p.wait(timeout=2)
            except Exception:
                pass
            results.append(("lsp_session_1", False, repr(exc)))

    # Session 2: Malformed JSON-RPC framing / bad headers / negative & huge Content-Length / invalid JSON
    malformed_streams = [
        ("lsp_empty_stdin", b""),
        ("lsp_garbage_headers", b"X-Garbage: 1\r\n\r\n{}\r\n"),
        ("lsp_negative_len", b"Content-Length: -5\r\n\r\n"),
        ("lsp_huge_len", b"Content-Length: 99999999999\r\n\r\n{}"),
        ("lsp_zero_len", b"Content-Length: 0\r\n\r\n"),
        ("lsp_bad_json", b"Content-Length: 7\r\n\r\n{bad:::"),
        ("lsp_wrong_types", b'Content-Length: 54\r\n\r\n{"jsonrpc":"2.0","id":1,"method":123,"params":"oops"}'),
        ("lsp_truncated_body", b"Content-Length: 100\r\n\r\n{\"jsonrpc\":\"2.0\"}"),
        ("lsp_nul_in_json", b"Content-Length: 20\r\n\r\n{\"method\":\"x\x00y\",\"id\":1}"),
    ]
    for name, raw in malformed_streams:
        with tempfile.TemporaryDirectory(prefix="enlng-lsp-raw-") as work:
            try:
                p = subprocess.run(
                    [enlng_exe, "lsp"],
                    cwd=work,
                    input=raw,
                    capture_output=True,
                    timeout=CASE_TIMEOUT,
                )
                ok = not is_crash_returncode(p.returncode)
                results.append((name, ok, f"rc={format_rc(p.returncode)}"))
            except subprocess.TimeoutExpired:
                results.append((name, False, "TIMEOUT"))

    return results


def main():
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(line_buffering=True)
    enlng_exe, enlngdb_exe, run_enlng, run_enlngdb = resolve_defaults()
    if run_enlng:
        print(f"Fuzzing enlng   = {enlng_exe}")
    if run_enlngdb:
        print(f"Fuzzing enlngdb = {enlngdb_exe}")

    if run_enlng and not os.path.isfile(enlng_exe):
        print(f"ERROR: enlng executable not found: {enlng_exe}")
        return 2
    if run_enlngdb and not os.path.isfile(enlngdb_exe):
        print(f"ERROR: enlngdb executable not found: {enlngdb_exe}")
        return 2

    failures = []
    total = 0

    def record(suite, name, ok, detail=""):
        nonlocal total
        total += 1
        if not ok:
            failures.append((suite, name, detail))
            print(f"FAIL [{suite}] {name}: {detail}")

    if run_enlng:
        # 1. Targeted edge cases on `enlng run` and `enlng emit-c`
        enlng_edges = build_enlng_edge_cases()
        for name, payload in enlng_edges:
            for mode in ("run", "emit-c"):
                rc, out, err, timed_out = run_case([enlng_exe, mode], payload, "fuzz.enlng")
                ok = (not timed_out) and (not is_crash_returncode(rc))
                if ok and mode == "run" and "recursion" in name:
                    # Must exit cleanly with a runtime error (non-zero, not crash)
                    combined = out + err
                    ok = (rc != 0) and (
                        "too many times" in combined
                        or "RuntimeError" in combined
                        or "recursion" in combined.lower()
                        or "stack" in combined.lower()
                    )
                    if not ok:
                        record(f"enlng:{mode}", name, False, f"expected clean recursion error, got rc={format_rc(rc)} err={err[:200]!r}")
                        continue
                record(f"enlng:{mode}", name, ok, f"timed_out={timed_out} rc={format_rc(rc) if rc is not None else None} err={err[:160]!r}")

        # 2. Seeded mutated .enlng corpus (220 inputs: 110 run + 110 emit-c)
        enlng_seeds = [
            b"type enlng\nremember x as 10\nshow x + 5\n",
            b"type enlng\nfunction f with a, b:\n    check that a is a number\n    give a * b\nshow f(3, 4)\n",
            b'type enlng\nwhen 1 < 2:\n    show f"val={1 + 2}"\notherwise:\n    show "no"\n',
            b'type enlng\nremember xs as [1, 2, 3]\nfor each v in xs:\n    show v\n',
            b'type enlng\nremember m as {"k": [1, 2]}\nshow m["k"][0]\n',
            b'type enlng\nclass Box:\n    method init with v:\n        remember v of self as v\nremember b as new Box with 7\n',
            b'type enlng\nfunction c with x from "libm":\n    check that x is a decimal\n    give a decimal\nshow c(0.0)\n',
        ]
        rng_enlng = random.Random(20261202)
        enlng_muts = mutate_corpus(enlng_seeds, 220, rng_enlng)
        for idx, (name, payload) in enumerate(enlng_muts):
            mode = "run" if idx % 2 == 0 else "emit-c"
            rc, out, err, timed_out = run_case([enlng_exe, mode], payload, "mut.enlng")
            ok = (not timed_out) and (not is_crash_returncode(rc))
            record(f"enlng_mut:{mode}", name, ok, f"timed_out={timed_out} rc={format_rc(rc) if rc is not None else None} payload={payload[:80]!r}")

        # 3. LSP JSON-RPC fuzzing
        for name, ok, detail in fuzz_lsp(enlng_exe):
            record("enlng:lsp", name, ok, detail)

    if run_enlngdb:
        # 4. Targeted edge cases on `enlngdb`
        db_edges = build_enlngdb_edge_cases()
        for name, payload in db_edges:
            rc, out, err, timed_out = run_case([enlngdb_exe], payload, "fuzz.enlngdb")
            ok = (not timed_out) and (not is_crash_returncode(rc))
            record("enlngdb:edge", name, ok, f"timed_out={timed_out} rc={format_rc(rc) if rc is not None else None} err={err[:160]!r}")

        # 5. Seeded mutated .enlngdb corpus (220 inputs)
        db_seeds = [
            b"type enlngdb\nuse database fuzzdb;\ncreate table t (id integer, name text, score float);\ninsert into t with id 1, name \"Alice\", score 9.5;\nfind all records from t where id == 1;\n",
            b"type enlngdb\ncreate table u (id integer, grp text);\ninsert into u with id 1, grp \"a\";\nupdate u set grp \"b\" where id == 1;\ndelete from u where id == 1;\n",
            b"type enlngdb\ncreate table a (id integer, v integer);\ncreate table b (id integer, aid integer);\nfind sum(v), count(*) from a group by id;\n",
        ]
        rng_db = random.Random(20261203)
        db_muts = mutate_corpus(db_seeds, 220, rng_db)
        for name, payload in db_muts:
            rc, out, err, timed_out = run_case([enlngdb_exe], payload, "mut.enlngdb")
            ok = (not timed_out) and (not is_crash_returncode(rc))
            record("enlngdb:mut", name, ok, f"timed_out={timed_out} rc={format_rc(rc) if rc is not None else None} payload={payload[:80]!r}")

    passed = total - len(failures)
    print(f"\nSummary: {passed}/{total} fuzz cases passed, {len(failures)} failed.")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
