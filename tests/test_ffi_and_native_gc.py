"""End-to-end verification for Stage 2 C FFI (VM, interp, --native, build, LSP)
and exact --native shadow-root GC.

    python tests/test_ffi_and_native_gc.py [<path-to-enlng>]
"""
import ctypes
import json
import os
import shutil
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
EXT = ".exe" if os.name == "nt" else ""
DLL_EXT = ".dll" if os.name == "nt" else (".dylib" if sys.platform == "darwin" else ".so")

failed = []


def check(name, cond, detail=""):
    print(("ok    " if cond else "FAIL  ") + name + ("" if cond else f"\n      {detail}"))
    if not cond:
        failed.append(name)


def resolve_exe():
    if len(sys.argv) > 1 and sys.argv[1].strip():
        return os.path.abspath(sys.argv[1])
    return os.path.join(ROOT, "enlng" + EXT)


def run_cmd(cmd, cwd, env=None, timeout=120):
    p = subprocess.run(cmd, cwd=cwd, stdin=subprocess.DEVNULL,
                       capture_output=True, env=env, timeout=timeout)
    return (
        p.returncode,
        p.stdout.decode("utf-8", "replace").replace("\r\n", "\n"),
        p.stderr.decode("utf-8", "replace").replace("\r\n", "\n"),
    )


def run_and_measure_peak_mb(cmd, cwd, env=None, timeout=120):
    if os.name == "nt":
        import ctypes.wintypes as w

        class PROCESS_MEMORY_COUNTERS(ctypes.Structure):
            _fields_ = [
                ("cb", w.DWORD),
                ("PageFaultCount", w.DWORD),
                ("PeakWorkingSetSize", ctypes.c_size_t),
                ("WorkingSetSize", ctypes.c_size_t),
                ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPagedPoolUsage", ctypes.c_size_t),
                ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
                ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
                ("PagefileUsage", ctypes.c_size_t),
                ("PeakPagefileUsage", ctypes.c_size_t),
            ]

        p = subprocess.Popen(cmd, cwd=cwd, stdin=subprocess.DEVNULL,
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        out_b, err_b = p.communicate(timeout=timeout)
        pmc = PROCESS_MEMORY_COUNTERS()
        pmc.cb = ctypes.sizeof(pmc)
        ok = ctypes.windll.kernel32.K32GetProcessMemoryInfo(
            w.HANDLE(int(p._handle)), ctypes.byref(pmc), pmc.cb
        )
        peak_mb = (pmc.PeakWorkingSetSize / (1024.0 * 1024.0)) if ok else -1.0
        return (
            p.returncode,
            out_b.decode("utf-8", "replace").replace("\r\n", "\n"),
            err_b.decode("utf-8", "replace").replace("\r\n", "\n"),
            peak_mb,
        )
    else:
        with tempfile.TemporaryFile() as out_f, tempfile.TemporaryFile() as err_f:
            p = subprocess.Popen(cmd, cwd=cwd, stdin=subprocess.DEVNULL,
                                 stdout=out_f, stderr=err_f, env=env)
            _, status, ru = os.wait4(p.pid, 0)
            p.returncode = os.waitstatus_to_exitcode(status)
            out_f.seek(0)
            err_f.seek(0)
            out_b = out_f.read()
            err_b = err_f.read()
        peak_mb = (ru.ru_maxrss / (1024.0 * 1024.0)) if sys.platform == "darwin" else (ru.ru_maxrss / 1024.0)
        return (
            p.returncode,
            out_b.decode("utf-8", "replace").replace("\r\n", "\n"),
            err_b.decode("utf-8", "replace").replace("\r\n", "\n"),
            peak_mb,
        )


C_LIB_SOURCE = r"""
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif

static int32_t g_acc = 0;

EXPORT int64_t zero_i64(void) {
    return 5000000007LL;
}

EXPORT void set_acc(int32_t v) {
    g_acc = v;
}

EXPORT int32_t get_acc(void) {
    return g_acc;
}

EXPORT void *make_box(int32_t v) {
    int32_t *p = (int32_t *)malloc(sizeof(int32_t));
    if (p) *p = v;
    return (void *)p;
}

EXPORT int32_t read_box(void *p) {
    return p ? *(int32_t *)p : 0;
}

EXPORT void free_box(void *p) {
    free(p);
}

EXPORT const char *echo_cstr(const char *s) {
    return s ? s : "null";
}

EXPORT double mix_five(int64_t a, int32_t b, double c, const char *s, void *p) {
    int32_t pv = p ? *(int32_t *)p : 0;
    size_t sl = s ? strlen(s) : 0;
    return (double)a + (double)b + c + (double)sl + (double)pv;
}
"""


def test_temp_c_library(exe, work):
    c_path = os.path.join(work, "testffi.c")
    dll_path = os.path.join(work, "testffi" + DLL_EXT)
    with open(c_path, "w", encoding="utf-8", newline="\n") as f:
        f.write(C_LIB_SOURCE)

    cmd = ["gcc", "-O2", "-dynamiclib" if sys.platform == "darwin" else "-shared"]
    if os.name != "nt":
        cmd.append("-fPIC")
    cmd += [c_path, "-o", dll_path]
    p = subprocess.run(cmd, cwd=work, capture_output=True, text=True)
    check("compile temp C shared library", p.returncode == 0, p.stderr)
    if p.returncode != 0:
        return

    dll_lit = dll_path.replace("\\", "\\\\")
    enlng_src = f'''type enlng

function zero_i64 from "{dll_lit}":
    give a whole number

function set_acc with v from "{dll_lit}":
    check that v is a small number
    give nothing

function get_acc from "{dll_lit}":
    give a small number

function make_box with v from "{dll_lit}":
    check that v is a small number
    give a pointer

function read_box with p from "{dll_lit}":
    check that p is a pointer
    give a small number

function free_box with p from "{dll_lit}":
    check that p is a pointer
    give nothing

function echo_cstr with s from "{dll_lit}":
    check that s is a text
    give a text

function mix_five with a, b, c, s, p from "{dll_lit}":
    check that a is a whole number
    check that b is a small number
    check that c is a decimal
    check that s is a text
    check that p is a pointer
    give a decimal

show zero_i64()
remember r_void as set_acc(-42)
show r_void
show get_acc()

remember box as make_box(-77)
show read_box(box)
show echo_cstr("ffi-roundtrip")
show mix_five(1000, -25, 1.5, "abcd", box)
free_box(box)

function dyn with x:
    give x

try:
    show mix_five(1, 2, 3.0, dyn(99), nothing)
on error as err:
    show "caught:" (contains(err, "needs text"))
'''
    prog = os.path.join(work, "ffi_lib_test.enlng")
    with open(prog, "w", encoding="utf-8", newline="\n") as f:
        f.write(enlng_src)

    expected = (
        "5000000007\n"
        "null\n"
        "-42\n"
        "-77\n"
        "ffi-roundtrip\n"
        "903.5\n"
        "caught: true\n"
    )

    rc_vm, out_vm, err_vm = run_cmd([exe, "run", prog], work)
    check("temp C DLL via enlng run (VM)", rc_vm == 0 and out_vm == expected, (rc_vm, out_vm, err_vm))

    rc_nat, out_nat, err_nat = run_cmd([exe, "run", "--native", prog], work)
    check("temp C DLL via enlng run --native", rc_nat == 0 and out_nat == expected, (rc_nat, out_nat, err_nat))

    built = os.path.join(work, "ffi_built" + EXT)
    rc_b, out_b, err_b = run_cmd([exe, "build", prog, "-o", built], work)
    check("temp C DLL via enlng build", rc_b == 0, (rc_b, out_b, err_b))
    if rc_b == 0:
        rc_ex, out_ex, err_ex = run_cmd([built], work)
        check("temp C DLL built binary output matches", rc_ex == 0 and out_ex == expected, (rc_ex, out_ex, err_ex))


def test_native_gc_rss_and_stress(exe, work):
    loop_src = '''type enlng

remember keep_head as ["seed"]
remember i as 0
repeat 2000000 times:
    i increases by 1
    remember s as "item-" + to_text(i)
    remember tmp as [s, "pad"]
    when i is 2000000:
        append(keep_head, tmp[0])
show len(keep_head) keep_head[1]
'''
    loop_prog = os.path.join(work, "gc_2m.enlng")
    with open(loop_prog, "w", encoding="utf-8", newline="\n") as f:
        f.write(loop_src)

    built_gc = os.path.join(work, "gc_2m_bin" + EXT)
    rc_b, out_b, err_b = run_cmd([exe, "build", loop_prog, "-o", built_gc], work)
    check("build 2M-iteration string+list loop", rc_b == 0, (rc_b, out_b, err_b))
    if rc_b == 0:
        rc_run, out_run, err_run, peak_mb = run_and_measure_peak_mb([built_gc], work, timeout=120)
        check("2M loop --native output", rc_run == 0 and out_run == "2 item-2000000\n", (rc_run, out_run, err_run))
        check("2M loop --native peak RSS < 64 MB", 0 < peak_mb < 64.0, f"peak_mb={peak_mb:.2f}")

    stress_src = '''type enlng

function make_pair_text with n:
    remember xs as ["a", to_text(n)]
    remember m as {"k": xs[1]}
    when (n mod 3) is 0:
        try:
            when (n mod 6) is 0:
                fail "six"
            give m.k + "-ok"
        on error as e:
            give e + "-" + xs[0]
    give xs[0] + ":" + m.k

remember acc as 0
for i from 1 to 2500 by 1:
    remember txt as make_pair_text(i)
    when (i mod 5) is 0:
        skip
    when i is greater than 2000:
        stop
    acc increases by len(txt)
show acc
'''
    stress_prog = os.path.join(work, "gc_stress.enlng")
    with open(stress_prog, "w", encoding="utf-8", newline="\n") as f:
        f.write(stress_src)

    stress_env = dict(os.environ, ENLNG_GC_STRESS="1")
    rc_s1, out_s1, err_s1 = run_cmd([exe, "run", stress_prog], work, env=stress_env)
    rc_s2, out_s2, err_s2 = run_cmd([exe, "run", "--native", stress_prog], work, env=stress_env)
    check("ENLNG_GC_STRESS=1 VM vs --native clean & identical",
          rc_s1 == 0 and rc_s2 == 0 and out_s1 == out_s2 and len(out_s1.strip()) > 0,
          (rc_s1, out_s1, err_s1, rc_s2, out_s2, err_s2))


def test_c_ffi_demo(exe, work):
    demo = os.path.join(ROOT, "examples", "c_ffi_demo.enlng")
    rc1, out1, err1 = run_cmd([exe, "run", demo], work)
    rc2, out2, err2 = run_cmd([exe, "run", "--native", demo], work)
    check("examples/c_ffi_demo.enlng identical on VM and --native",
          rc1 == 0 and rc2 == 0 and out1 == out2,
          (rc1, out1, err1, rc2, out2, err2))


class LspClient:
    def __init__(self, exe):
        self.p = subprocess.Popen([exe, "lsp"], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.next_id = 1

    def send(self, obj):
        body = json.dumps(obj).encode("utf-8")
        self.p.stdin.write(b"Content-Length: %d\r\n\r\n" % len(body) + body)
        self.p.stdin.flush()

    def read(self):
        length = None
        while True:
            line = self.p.stdout.readline()
            if not line:
                raise EOFError("LSP server stopped")
            line = line.strip()
            if not line:
                break
            if line.lower().startswith(b"content-length:"):
                length = int(line.split(b":")[1])
        return json.loads(self.p.stdout.read(length).decode("utf-8"))

    def request(self, method, params):
        i = self.next_id
        self.next_id += 1
        self.send({"jsonrpc": "2.0", "id": i, "method": method, "params": params})
        while True:
            msg = self.read()
            if msg.get("id") == i:
                return msg

    def notify(self, method, params):
        self.send({"jsonrpc": "2.0", "method": method, "params": params})

    def diagnostics(self):
        while True:
            msg = self.read()
            if msg.get("method") == "textDocument/publishDiagnostics":
                return msg["params"]["diagnostics"]

    def close(self):
        try:
            self.request("shutdown", {})
            self.notify("exit", {})
        except Exception:
            pass
        self.p.terminate()
        self.p.wait(timeout=5)


def test_ffi_lsp(exe):
    src = """type enlng

function c_cos with x from "libm" as "cos":
    check that x is a decimal
    give a decimal

show c_cos(0.0)
"""
    c = LspClient(exe)
    try:
        c.request("initialize", {"capabilities": {}})
        uri = "file:///tmp/ffi_lsp_test.enlng"
        doc = {"textDocument": {"uri": uri}}
        c.notify("textDocument/didOpen", {
            "textDocument": {"uri": uri, "languageId": "enlng", "version": 1, "text": src}
        })
        diags = c.diagnostics()
        check("LSP FFI valid file has 0 diagnostics", diags == [], diags)

        sym = c.request("textDocument/documentSymbol", doc)
        syms = sym.get("result") or []
        check("LSP FFI documentSymbol lists c_cos", any(s.get("name") == "c_cos" for s in syms), syms)

        defn = c.request("textDocument/definition", {**doc, "position": {"line": 6, "character": 6}})
        check("LSP FFI definition jumps to line 2",
              defn.get("result") and defn["result"]["range"]["start"]["line"] == 2, defn)

        hov = c.request("textDocument/hover", {**doc, "position": {"line": 6, "character": 6}})
        hov_val = (hov.get("result") or {}).get("contents", {}).get("value", "")
        check("LSP FFI hover shows from \"libm\"",
              "c_cos" in hov_val and "libm" in hov_val, hov)

        bad_src = src + 'show c_cos("bad")\n'
        c.notify("textDocument/didChange", {
            "textDocument": {"uri": uri, "version": 2},
            "contentChanges": [{"text": bad_src}],
        })
        bad_diags = c.diagnostics()
        check("LSP FFI static KindError diagnostic reported",
              len(bad_diags) >= 1 and bad_diags[0]["range"]["start"]["line"] == 7, bad_diags)
    finally:
        c.close()


def main():
    exe = resolve_exe()
    work = tempfile.mkdtemp(prefix="enlng-ffi-gc-")
    try:
        test_temp_c_library(exe, work)
        test_native_gc_rss_and_stress(exe, work)
        test_c_ffi_demo(exe, work)
        test_ffi_lsp(exe)
    finally:
        shutil.rmtree(work, ignore_errors=True)
    if failed:
        print(f"\nFAILED ({len(failed)}): {failed}")
        sys.exit(1)
    print("\nALL FFI + NATIVE GC TESTS PASSED")


if __name__ == "__main__":
    main()
