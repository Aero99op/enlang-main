# Contributing to Enlangg

Thank you for your interest in contributing to Enlangg. The toolchain is written in portable ANSI C99 and split into seven native executables (`enlangg`, `enlng`, `enlngdb`, `enlngf`, `enlngd`, `enlngs`, `enlngm`) with zero runtime dependencies on Python or Node.js.

## 1. Building from Source

### Linux and macOS

Requires a C99 compiler (`gcc` or `clang`) and `make`:

```bash
make
make install PREFIX=$HOME/.local
```

This builds all seven binaries into `build/bin/`, stages the standard library (`lib_*.enlng`) and runtime headers (`src/enlng_runtime.h`, `enlng/c/enlng_mem.h`) into `build/`, and installs them under `PREFIX` (default `/usr/local/enlangg`, symlinks in `BINDIR`). Note that `gcc` is required at runtime only for `enlng build` and `enlng run --native`.

### Windows

Requires MinGW (`gcc` and `windres`) on `PATH`. Optionally install LLVM `clang` (or set `ENLANGG_CC64`) so `enlangg.exe` and `enlngdb.exe` are built as 64-bit binaries:

```cmd
installer\build_installer.cmd
```

This compiles all seven executables into `installer\stage\bin\` and produces `installer\enlangg-setup.exe`.

## 2. Running the Test Suites

### Core Enlng Language & Runtime

Pass the path to your built `enlng` binary (for example `website/enlng.exe` on Windows or `build/bin/enlng` on Linux/macOS):

```bash
# 100-program 4-mode differential & GC-stress gauntlet (VM, --native, VM+GC_STRESS, --native+GC_STRESS)
python tests/run_gauntlet100.py website/enlng.exe --jobs 4

# VM vs gcc --native output parity across tests/ and examples/
python tests/test_interp_parity.py website/enlng.exe

# C FFI and shadow-root GC tests
python tests/test_ffi_and_native_gc.py website/enlng.exe

# Language Server Protocol (enlng lsp), CLI tools, and diagnostics
python tests/test_lsp.py website/enlng.exe
python tests/test_tools.py website/enlng.exe
python tests/test_friendly_errors.py
```

### EnlngDB Database Engine

The EnlngDB test suites compile `enlngdb/c/` from source using `ENLNGDB_TEST_CC` (defaults to `gcc`):

```bash
for suite in sql queries confirmed more limits storage types server firstrun; do
  ENLNGDB_TEST_CC=gcc python tests/test_enlngdb_${suite}.py
done

# Crash / checksum / fault-tolerance suite
python tests/test_enlngdb_fault_tolerance.py ./enlngdb_test.exe
```

### Fuzz & Safety Tests

Run the fuzzer across `enlng` (`run`, `emit-c`, `lsp`) and `enlngdb`:

```bash
python tests/test_fuzz_safety.py website/enlng.exe website/enlngdb.exe
```

On POSIX systems, `tests/test_fuzz_safety.py` defaults to `./enlng` and `./enlngdb` if no arguments are supplied.

### Platform & WebAssembly Checks

- **Windows installer tests:** `powershell -ExecutionPolicy Bypass -File tests/test_installer.ps1`
- **WebAssembly parity check:** `python sync_wasm.py --no-build`

## 3. Pull Request Guidelines

- Keep `src/` and `enlngdb/c/` portable ANSI C99 and preserve `gcc` support for `enlng build` / `enlng run --native`.
- Ensure `enlng run` (bytecode VM) and `enlng run --native` (`gcc` codegen) produce identical output (`tests/test_interp_parity.py` and `tests/run_gauntlet100.py`).
- Add focused regression tests under `tests/` for bug fixes or new syntax.
- Run the relevant test suites above before opening a pull request, and keep commits free of temporary `.edb`, `.exe`, or log artifacts.

## 4. Reporting Bugs

Open an issue at <https://github.com/Aero99op/enlang-main/issues> with:

1. Your OS, architecture, and compiler version (`gcc --version` or `clang --version`).
2. Output of `enlng --version` and/or `enlngdb --version`.
3. A minimal `.enlng` or `.enlngdb` snippet that reproduces the problem.
4. Whether the issue occurs in `enlng run`, `enlng run --native`, `enlng build`, or `enlngdb`, along with the full error output.
