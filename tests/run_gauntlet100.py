"""Gauntlet-100 cross-mode differential & GC-stress test runner.

    python tests/run_gauntlet100.py [<enlng_exe>] [--jobs N] [--filter SUBSTR]

Runs each discovered tests/gauntlet100/g*.enlng program in 4 modes:
  (a) <exe> run <file>                           (VM)
  (b) <exe> run --native <file>                  (gcc native)
  (c) ENLNG_GC_STRESS=1 <exe> run <file>         (VM + GC stress)
  (d) ENLNG_GC_STRESS=1 <exe> run --native <file>(native + GC stress)
"""
import argparse
from concurrent.futures import ThreadPoolExecutor, as_completed
import difflib
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import time

TIMEOUT_SECONDS = 120
MODES = [
    ("VM", [], False),
    ("--native", ["--native"], False),
    ("VM+GC_STRESS", [], True),
    ("--native+GC_STRESS", ["--native"], True),
]


def run_single_mode(exe: str, file_path: str, cwd: str, env: dict, extra_args: list[str]):
    cmd = [exe, "run"] + extra_args + [file_path]
    t0 = time.perf_counter()
    try:
        proc = subprocess.run(
            cmd,
            cwd=cwd,
            env=env,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            timeout=TIMEOUT_SECONDS,
        )
        elapsed_ms = int((time.perf_counter() - t0) * 1000)
        stdout = proc.stdout.decode("utf-8", "replace").replace("\r\n", "\n")
        stderr = proc.stderr.decode("utf-8", "replace").replace("\r\n", "\n")
        return proc.returncode, stdout, stderr, elapsed_ms, False
    except subprocess.TimeoutExpired as exc:
        elapsed_ms = int((time.perf_counter() - t0) * 1000)
        out_b = exc.stdout if isinstance(exc.stdout, (bytes, bytearray)) else b""
        err_b = exc.stderr if isinstance(exc.stderr, (bytes, bytearray)) else b""
        stdout = out_b.decode("utf-8", "replace").replace("\r\n", "\n")
        stderr = err_b.decode("utf-8", "replace").replace("\r\n", "\n")
        return -999, stdout, stderr, elapsed_ms, True


def run_program(exe: str, file_path: str):
    name = os.path.basename(file_path)
    abs_file = os.path.abspath(file_path)
    work = tempfile.mkdtemp(prefix="gauntlet100_")
    results = []
    try:
        inner_tmp = os.path.join(work, "tmp")
        os.makedirs(inner_tmp, exist_ok=True)
        for label, extra_args, gc_stress in MODES:
            env = os.environ.copy()
            env["TEMP"] = inner_tmp
            env["TMP"] = inner_tmp
            env["TMPDIR"] = inner_tmp
            if gc_stress:
                env["ENLNG_GC_STRESS"] = "1"
            else:
                env.pop("ENLNG_GC_STRESS", None)
            rc, stdout, stderr, elapsed_ms, timed_out = run_single_mode(
                exe, abs_file, work, env, extra_args
            )
            results.append((label, rc, stdout, stderr, elapsed_ms, timed_out))
    finally:
        shutil.rmtree(work, ignore_errors=True)

    issues = []
    for label, rc, stdout, stderr, elapsed_ms, timed_out in results:
        if timed_out:
            issues.append(f"  [{label}] TIMEOUT after {TIMEOUT_SECONDS}s")
        elif rc != 0:
            err_tail = (stderr.strip() or stdout.strip()).splitlines()[-5:]
            err_preview = " | ".join(err_tail) if err_tail else "(no output)"
            issues.append(f"  [{label}] non-zero exit {rc}: {err_preview}")

    base_label, _, base_out, _, _, _ = results[0]
    for label, rc, stdout, stderr, elapsed_ms, timed_out in results[1:]:
        if stdout != base_out:
            diff = list(
                difflib.unified_diff(
                    base_out.splitlines(keepends=True),
                    stdout.splitlines(keepends=True),
                    fromfile=base_label,
                    tofile=label,
                    n=2,
                )
            )
            diff_text = "".join(diff[:40])
            if len(diff) > 40:
                diff_text += f"\n  ... ({len(diff) - 40} more diff lines)"
            issues.append(f"  [DIFF {base_label} vs {label}]\n{diff_text.rstrip()}")

    total_ms = sum(r[4] for r in results)
    passed = len(issues) == 0
    return name, passed, total_ms, results, issues


def parse_args(argv):
    parser = argparse.ArgumentParser(
        description="Run Enlng Gauntlet-100 across VM, --native, VM+GC_STRESS, and --native+GC_STRESS."
    )
    parser.add_argument(
        "enlng_exe",
        nargs="?",
        default="website/enlng.exe",
        help="Path to enlng executable (default: website/enlng.exe)",
    )
    parser.add_argument(
        "--jobs",
        type=int,
        default=4,
        help="Number of parallel test workers (default: 4)",
    )
    parser.add_argument(
        "--filter",
        dest="filter_substr",
        default=None,
        help="Only run tests whose filename contains SUBSTR",
    )
    return parser.parse_args(argv)


def main(argv=None):
    args = parse_args(argv if argv is not None else sys.argv[1:])
    if args.jobs < 1:
        print("Error: --jobs must be >= 1", file=sys.stderr)
        return 2

    exe = os.path.abspath(args.enlng_exe)
    if not os.path.isfile(exe):
        print(f"Error: enlng executable not found: {exe}", file=sys.stderr)
        return 2

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    gauntlet_dir = os.path.join(root, "tests", "gauntlet100")
    all_files = sorted(glob.glob(os.path.join(gauntlet_dir, "g*.enlng")))

    if args.filter_substr is None:
        assert len(all_files) == 100, (
            f"Expected 100 gauntlet100 files in {gauntlet_dir}, found {len(all_files)}"
        )
        files = all_files
    else:
        files = [f for f in all_files if args.filter_substr in os.path.basename(f)]

    if not files:
        print(f"No matching gauntlet100 files in {gauntlet_dir} (filter={args.filter_substr!r})")
        print(
            "GAUNTLET100: 0/0 passed across all 4 modes "
            "(VM, --native, VM+GC_STRESS, --native+GC_STRESS) | 0 failed"
        )
        return 1 if args.filter_substr is None else 0

    ordered_results = [None] * len(files)
    with ThreadPoolExecutor(max_workers=args.jobs) as pool:
        future_to_idx = {
            pool.submit(run_program, exe, path): idx for idx, path in enumerate(files)
        }
        for future in as_completed(future_to_idx):
            idx = future_to_idx[future]
            ordered_results[idx] = future.result()

    passed_count = 0
    failed_count = 0
    for name, passed, total_ms, mode_results, issues in ordered_results:
        timings = ", ".join(f"{r[0]}={r[4]}ms" for r in mode_results)
        if passed:
            passed_count += 1
            print(f"PASS  {name:<42} ({total_ms}ms: {timings})")
        else:
            failed_count += 1
            print(f"FAIL  {name:<42} ({total_ms}ms: {timings})")
            for issue in issues:
                print(issue)

    total = len(ordered_results)
    print(
        f"GAUNTLET100: {passed_count}/{total} passed across all 4 modes "
        f"(VM, --native, VM+GC_STRESS, --native+GC_STRESS) | {failed_count} failed"
    )
    return 0 if failed_count == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
