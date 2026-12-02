#!/usr/bin/env python3
"""Zero-dependency benchmark suite for Enlang (`enlng run`, `enlng build`) vs CPython.

Runs 5 nontrivial workloads inside isolated temporary directories:
  1. Recursive Fibonacci (fib(30))
  2. 8-Queens solver (92 solutions x 25 runs)
  3. Prime Sieve of Eratosthenes (up to 100,000)
  4. Tight integer arithmetic loop (2,000,000 iterations)
  5. String + map allocation stress (30,000 ops)

Asserts 100% identical stdout across all 3 engines on every workload,
separates `enlng build` compile time from native executable runtime,
reports the median of N runs (default 3), and prints a clean Markdown table.
"""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import difflib
import os
from pathlib import Path
import platform
import shutil
import statistics
import subprocess
import sys
import tempfile
import time


BENCH_DIR = Path(__file__).resolve().parent
REPO_ROOT = BENCH_DIR.parent
WORKLOADS_DIR = BENCH_DIR / "workloads"


@dataclass(frozen=True)
class WorkloadSpec:
    stem: str
    title: str
    description: str


WORKLOADS: tuple[WorkloadSpec, ...] = (
    WorkloadSpec("01_fib", "Recursive Fibonacci", "fib(30)"),
    WorkloadSpec("02_nqueens", "8-Queens Solver", "92 solutions x 25"),
    WorkloadSpec("03_sieve", "Prime Sieve", "limit = 100,000"),
    WorkloadSpec("04_int_loop", "Tight Integer Loop", "2,000,000 iters"),
    WorkloadSpec("05_str_map", "String + Map Stress", "30,000 ops"),
)


@dataclass(frozen=True)
class WorkloadResult:
    spec: WorkloadSpec
    vm_median_s: float
    native_median_s: float
    compile_median_s: float
    python_median_s: float
    stdout_preview: str


def resolve_enlng_binary(explicit_path: str | None) -> Path:
    """Resolve the enlng CLI binary from --enlng or standard repo/PATH locations."""
    if explicit_path:
        candidate = Path(explicit_path)
        if candidate.is_file():
            return candidate.resolve()
        found = shutil.which(explicit_path)
        if found:
            return Path(found).resolve()
        raise FileNotFoundError(f"Specified --enlng executable not found: {explicit_path}")

    exe_names = ("enlng.exe", "enlng") if os.name == "nt" else ("enlng", "enlng.exe")
    candidates: list[Path] = []
    for base in (REPO_ROOT, Path.cwd()):
        for name in exe_names:
            candidates.append(base / "website" / name)
        for name in exe_names:
            candidates.append(base / name)

    for candidate in candidates:
        if candidate.is_file():
            return candidate.resolve()

    for name in exe_names:
        found = shutil.which(name)
        if found:
            return Path(found).resolve()

    raise FileNotFoundError(
        "Could not locate enlng binary (tried website/enlng.exe, ./enlng, enlng.exe, PATH). "
        "Pass --enlng <path>."
    )


def resolve_python_binary(explicit_path: str | None) -> Path:
    """Resolve the CPython executable."""
    if explicit_path:
        candidate = Path(explicit_path)
        if candidate.is_file():
            return candidate.resolve()
        found = shutil.which(explicit_path)
        if found:
            return Path(found).resolve()
        raise FileNotFoundError(f"Specified --python executable not found: {explicit_path}")

    if sys.executable:
        return Path(sys.executable).resolve()

    for name in ("python3", "python"):
        found = shutil.which(name)
        if found:
            return Path(found).resolve()

    raise FileNotFoundError("Could not locate python/python3 executable.")


def get_cpu_name() -> str:
    """Best-effort CPU model detection using stdlib only."""
    if sys.platform == "win32":
        try:
            import winreg  # stdlib on Windows

            key_path = r"HARDWARE\DESCRIPTION\System\CentralProcessor\0"
            with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, key_path) as key:
                name, _ = winreg.QueryValueEx(key, "ProcessorNameString")
                if isinstance(name, str) and name.strip():
                    return " ".join(name.split())
        except OSError:
            pass
    elif sys.platform.startswith("linux"):
        cpuinfo = Path("/proc/cpuinfo")
        if cpuinfo.is_file():
            try:
                for line in cpuinfo.read_text(encoding="utf-8", errors="replace").splitlines():
                    if line.lower().startswith("model name"):
                        _, _, val = line.partition(":")
                        if val.strip():
                            return " ".join(val.split())
            except OSError:
                pass
    elif sys.platform == "darwin":
        try:
            proc = subprocess.run(
                ["sysctl", "-n", "machdep.cpu.brand_string"],
                capture_output=True,
                text=True,
                timeout=5,
                check=False,
            )
            if proc.returncode == 0 and proc.stdout.strip():
                return " ".join(proc.stdout.split())
        except OSError:
            pass

    proc_name = platform.processor()
    return proc_name.strip() if proc_name and proc_name.strip() else "Unknown CPU"


def probe_tool_version(cmd: list[str]) -> str:
    """Run a version command and return the first non-empty output line."""
    try:
        proc = subprocess.run(
            cmd,
            stdin=subprocess.DEVNULL,
            capture_output=True,
            text=True,
            timeout=10,
            check=False,
        )
    except OSError as exc:
        raise RuntimeError(f"Failed to execute {' '.join(cmd)}: {exc}") from exc

    output = (proc.stdout or proc.stderr or "").strip()
    if proc.returncode != 0 or not output:
        raise RuntimeError(
            f"Version check failed for {' '.join(cmd)} (rc={proc.returncode}): {output}"
        )
    return output.splitlines()[0].strip()


def run_timed_cmd(cmd: list[str], cwd: Path, env: dict[str, str], timeout_s: int) -> tuple[float, str]:
    """Execute a subprocess once, assert exit 0, and return (elapsed_seconds, normalized_stdout)."""
    t0 = time.perf_counter()
    proc = subprocess.run(
        cmd,
        cwd=str(cwd),
        env=env,
        stdin=subprocess.DEVNULL,
        capture_output=True,
        timeout=timeout_s,
        check=False,
    )
    elapsed = time.perf_counter() - t0
    stdout = proc.stdout.decode("utf-8", errors="replace").replace("\r\n", "\n")
    stderr = proc.stderr.decode("utf-8", errors="replace").replace("\r\n", "\n")
    if proc.returncode != 0:
        raise RuntimeError(
            f"Command failed (rc={proc.returncode}): {' '.join(cmd)}\n"
            f"--- stdout ---\n{stdout}\n--- stderr ---\n{stderr}"
        )
    return elapsed, stdout


def assert_identical_stdout(workload_name: str, outputs: dict[str, str]) -> str:
    """Verify 100% identical stdout across all engines; raise AssertionError with diff on mismatch."""
    items = list(outputs.items())
    base_engine, base_out = items[0]
    for engine, out in items[1:]:
        if out != base_out:
            diff = "".join(
                difflib.unified_diff(
                    base_out.splitlines(keepends=True),
                    out.splitlines(keepends=True),
                    fromfile=base_engine,
                    tofile=engine,
                )
            )
            raise AssertionError(
                f"Stdout mismatch on workload '{workload_name}' ({base_engine} vs {engine}):\n{diff}"
            )
    return base_out.strip()


def benchmark_workload(
    spec: WorkloadSpec,
    enlng_exe: Path,
    python_exe: Path,
    runs: int,
    warmups: int,
    timeout_s: int,
) -> WorkloadResult:
    """Benchmark a single workload inside an isolated temporary directory."""
    src_enlng = WORKLOADS_DIR / f"{spec.stem}.enlng"
    src_py = WORKLOADS_DIR / f"{spec.stem}.py"
    if not src_enlng.is_file():
        raise FileNotFoundError(f"Missing Enlang workload file: {src_enlng}")
    if not src_py.is_file():
        raise FileNotFoundError(f"Missing Python workload file: {src_py}")

    exe_suffix = ".exe" if os.name == "nt" else ""
    with tempfile.TemporaryDirectory(prefix=f"enlng_bench_{spec.stem}_") as tmp_raw:
        workdir = Path(tmp_raw)
        tmp_build = workdir / "tmp"
        tmp_build.mkdir(parents=True, exist_ok=True)

        env = os.environ.copy()
        env["TEMP"] = str(tmp_build)
        env["TMP"] = str(tmp_build)
        env["TMPDIR"] = str(tmp_build)

        work_enlng = workdir / f"{spec.stem}.enlng"
        work_py = workdir / f"{spec.stem}.py"
        built_exe = workdir / f"{spec.stem}_native{exe_suffix}"
        shutil.copy2(src_enlng, work_enlng)
        shutil.copy2(src_py, work_py)

        # 1. Measure `enlng build` compile time separately (median of `runs` builds)
        compile_times: list[float] = []
        for _ in range(runs):
            if built_exe.exists():
                built_exe.unlink()
            c_elapsed, _ = run_timed_cmd(
                [str(enlng_exe), "build", str(work_enlng), "-o", str(built_exe)],
                cwd=workdir,
                env=env,
                timeout_s=timeout_s,
            )
            if not built_exe.is_file():
                raise RuntimeError(f"enlng build did not produce output binary: {built_exe}")
            compile_times.append(c_elapsed)

        engines: dict[str, list[str]] = {
            "enlng run": [str(enlng_exe), "run", str(work_enlng)],
            "enlng build": [str(built_exe)],
            "python": [str(python_exe), str(work_py)],
        }

        # 2. Untimed warmup run(s) across all engines (avoids cold OS/AV scan bias)
        for _ in range(warmups):
            for cmd in engines.values():
                run_timed_cmd(cmd, cwd=workdir, env=env, timeout_s=timeout_s)

        # 3. Timed runs + strict per-run stdout verification
        timings: dict[str, list[float]] = {name: [] for name in engines}
        outputs: dict[str, str] = {}
        for run_idx in range(runs):
            for name, cmd in engines.items():
                elapsed, stdout = run_timed_cmd(cmd, cwd=workdir, env=env, timeout_s=timeout_s)
                timings[name].append(elapsed)
                if name in outputs and outputs[name] != stdout:
                    raise AssertionError(
                        f"Non-deterministic stdout for {spec.stem} [{name}] on run {run_idx + 1}: "
                        f"{outputs[name]!r} != {stdout!r}"
                    )
                outputs[name] = stdout

        verified_stdout = assert_identical_stdout(spec.stem, outputs)

        return WorkloadResult(
            spec=spec,
            vm_median_s=statistics.median(timings["enlng run"]),
            native_median_s=statistics.median(timings["enlng build"]),
            compile_median_s=statistics.median(compile_times),
            python_median_s=statistics.median(timings["python"]),
            stdout_preview=verified_stdout,
        )


def format_ms(seconds: float) -> str:
    """Format duration in milliseconds with 1 decimal place."""
    return f"{seconds * 1000.0:.1f} ms"


def format_ratio(baseline_s: float, target_s: float) -> str:
    """Format speedup ratio (baseline / target) where >1.00x means target is faster."""
    if target_s <= 0.0:
        return "inf"
    return f"{baseline_s / target_s:.2f}x"


def build_markdown_table(results: list[WorkloadResult]) -> str:
    """Render a clean Markdown benchmark table."""
    lines = [
        "| Workload | `enlng run` (VM) | `enlng build` (Native) | `enlng build` Compile | Python (CPython) | VM vs Python | Native vs Python |",
        "| --- | ---: | ---: | ---: | ---: | ---: | ---: |",
    ]
    for r in results:
        label = f"{r.spec.title} (`{r.spec.description}`)"
        lines.append(
            f"| {label} "
            f"| {format_ms(r.vm_median_s)} "
            f"| {format_ms(r.native_median_s)} "
            f"| {format_ms(r.compile_median_s)} "
            f"| {format_ms(r.python_median_s)} "
            f"| {format_ratio(r.python_median_s, r.vm_median_s)} "
            f"| {format_ratio(r.python_median_s, r.native_median_s)} |"
        )
    return "\n".join(lines)


def parse_args(argv: list[str] | None = None) -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Benchmark Enlang VM (`enlng run`) and native (`enlng build`) against CPython."
    )
    parser.add_argument(
        "--enlng",
        default=None,
        help="Path to enlng executable (default: website/enlng.exe, ./enlng, or enlng.exe on PATH)",
    )
    parser.add_argument(
        "--python",
        default=None,
        help="Path to Python executable (default: current Python interpreter)",
    )
    parser.add_argument(
        "--runs",
        type=int,
        default=3,
        help="Number of timed runs per engine for median calculation (default: 3)",
    )
    parser.add_argument(
        "--warmups",
        type=int,
        default=1,
        help="Number of untimed warmup runs per engine (default: 1)",
    )
    parser.add_argument(
        "--timeout",
        type=int,
        default=120,
        help="Per-invocation timeout in seconds (default: 120)",
    )
    return parser.parse_args(argv)


def main(argv: list[str] | None = None) -> int:
    args = parse_args(argv)
    if args.runs < 1:
        print("Error: --runs must be >= 1", file=sys.stderr)
        return 2
    if args.warmups < 0:
        print("Error: --warmups must be >= 0", file=sys.stderr)
        return 2

    enlng_exe = resolve_enlng_binary(args.enlng)
    python_exe = resolve_python_binary(args.python)
    gcc_path = shutil.which("gcc")
    if not gcc_path:
        print("Error: gcc not found on PATH (required for enlng build).", file=sys.stderr)
        return 2

    enlng_version = probe_tool_version([str(enlng_exe), "--version"])
    gcc_version = probe_tool_version([gcc_path, "--version"])
    python_version = f"CPython {platform.python_version()} ({platform.architecture()[0]})"
    os_info = f"{platform.platform()} ({platform.machine()})"
    cpu_cores = os.cpu_count() or 1
    cpu_info = f"{get_cpu_name()} ({cpu_cores} logical cores)"

    print("## Environment")
    print(f"- OS: {os_info}")
    print(f"- CPU: {cpu_info}")
    print(f"- enlng: {enlng_version} ({enlng_exe})")
    print(f"- gcc: {gcc_version}")
    print(f"- Python: {python_version} ({python_exe})")
    print(f"- Methodology: {args.warmups} warmup + median of {args.runs} runs in isolated temp dirs; `enlng build` compile time reported separately.")
    print()

    results: list[WorkloadResult] = []
    for spec in WORKLOADS:
        res = benchmark_workload(
            spec=spec,
            enlng_exe=enlng_exe,
            python_exe=python_exe,
            runs=args.runs,
            warmups=args.warmups,
            timeout_s=args.timeout,
        )
        results.append(res)

    print("## Benchmark Results")
    print()
    print(build_markdown_table(results))
    print()
    print("## Verified Stdout Parity (100% identical across `enlng run`, `enlng build`, and CPython)")
    for res in results:
        print(f"- `{res.spec.stem}`: `{res.stdout_preview}`")

    return 0


if __name__ == "__main__":
    sys.exit(main())
