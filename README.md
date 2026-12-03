<div align="center">

<a href="https://enlangg.site">
  <img src="assets/hero-banner.svg" alt="Enlangg 2026.2 — Programming in Plain English" width="100%" />
</a>

<br />

[![Release](https://img.shields.io/github/v/release/Aero99op/enlang-main?label=Release&style=flat-square&color=F59E0B&labelColor=0F172A)](https://github.com/Aero99op/enlang-main/releases/tag/toolchain-v2026.2)
[![Toolchain CI](https://github.com/Aero99op/enlang-main/actions/workflows/ci.yml/badge.svg)](https://github.com/Aero99op/enlang-main/actions/workflows/ci.yml)
[![License: MIT](https://img.shields.io/badge/License-MIT-F59E0B?style=flat-square&labelColor=0F172A)](LICENSE)
[![Implementation: Pure C99](https://img.shields.io/badge/Implementation-Pure%20C99-94A3B8?style=flat-square&labelColor=0F172A)](src/)
[![Live Playground](https://img.shields.io/badge/Playground-WASM%20Live-FBBF24?style=flat-square&labelColor=0F172A)](https://enlangg.site/playground.html)
[![The Enlng Book](https://img.shields.io/badge/The%20Enlng%20Book-173%20Pages%20PDF-F59E0B?style=flat-square&labelColor=0F172A)](https://enlangg.site/enlangg_the_enlng.pdf)

<p>
  <a href="https://enlangg.site">Website (enlangg.site)</a> &middot;
  <a href="https://enlangg.site/playground.html">Live WASM Playground</a> &middot;
  <a href="https://enlangg.site/enlangg_the_enlng.pdf">The Enlng Book (173-page PDF)</a> &middot;
  <a href="docs/SYNTAX_REFERENCE.md">Syntax Reference</a> &middot;
  <a href="https://github.com/Aero99op/enlang-main/releases">Releases</a> &middot;
  <a href="CONTRIBUTING.md">Contributing</a>
</p>

</div>

> *"A programming language shouldn't be a barrier between your idea and a real-world solution — it should be a bridge."*

Enlangg is a programming language whose programs read like sentences, paired with a suite of seven native C99 CLI tools. The core language is Enlng (`.enlng`): programs run directly through a built-in register bytecode VM (`enlng run`), compile through C99 + `gcc` into standalone native binaries (`enlng build`), or execute client-side in WebAssembly.

## Current Status & Honest Limitations

- **Code signing & installers:** Prebuilt Windows (`.exe`) and macOS binaries are currently unsigned, so Windows SmartScreen or macOS Gatekeeper may show a warning on first launch. You can verify SHA-256 checksums on the [install page](https://enlangg.site/install.html) or build directly from source with `make`.
- **Package ecosystem:** The toolchain is young; third-party packages are installed via local folders, files, or Git URLs (`enlng add <git-url>` + `enlng_packages.txt`) rather than a central package registry.
- **Database engine (`enlngdb` V5):** Includes WAL crash recovery, per-256-row checksums, foreign keys, and stored hash equality indexes; B-Tree range indexes are planned for a future release.
- **Best fit today:** Well suited for scripts, CLI utilities, local data apps, automation, and learning — not yet hardened for mission-critical enterprise production workloads.

## Install

**Windows.** Download [`enlangg-setup.exe`](https://enlangg.site/install.html) from `enlangg.site` (no administrator rights required; configures per-user `PATH`).

**Linux and macOS.**

```bash
curl -fsSL https://enlangg.site/install.sh | bash
```

**From source.** Requires a C99 compiler (`gcc` or `clang`) and `make`.

```bash
make
make install PREFIX=$HOME/.local
```

## Dual-Syntax Design (Plain English & Compact Symbolic)

Enlng supports both prose-style English keywords and compact symbolic operators inside the same parser. Both snippets below compile to the same bytecode VM instructions and native `gcc` C99 output (`Higher tier` / `Net pay: 63140`):

<table>
<tr>
<th>Plain English Style</th>
<th>Compact Symbolic Style</th>
</tr>
<tr>
<td>

```enlng
type enlng

remember base_salary as 65000
remember bonus as 12000
freeze TAX_RATE as 0.18

remember gross_pay as base_salary plus bonus
remember net_pay as gross_pay minus gross_pay times TAX_RATE

when net_pay is greater than 50000:
    show "Higher tier"
otherwise:
    show "Standard tier"

show "Net pay:" net_pay
```

</td>
<td>

```enlng
type enlng

base_salary = 65000
bonus = 12000
freeze TAX_RATE = 0.18

gross_pay = base_salary + bonus
net_pay = gross_pay - gross_pay * TAX_RATE

if net_pay > 50000:
    show "Higher tier"
else:
    show "Standard tier"

show "Net pay:" net_pay
```

</td>
</tr>
</table>

<p align="center">
  <img src="assets/terminal-demo.svg" alt="Enlangg terminal session running VM, gcc native build, and EnlngDB query" width="100%" />
</p>

```bash
enlng run hello.enlng             # built-in register bytecode VM, no C compiler needed
enlng run --native hello.enlng    # compile with gcc + shadow-root GC, then run
enlng build hello.enlng -o hello  # compile with gcc to a standalone native executable
```

## How It Works

Every `.enlng` source file passes through one shared C99 lexer and bounded recursive-descent parser into a single AST, which targets the Register Bytecode VM, ANSI C99 codegen via `gcc`, or the browser WebAssembly runtime:

<p align="center">
  <img src="assets/architecture-pipeline.svg" alt="Enlangg architecture pipeline: Source to C99 Lexer/Parser to Register VM, C99 Codegen + gcc, and WebAssembly" width="100%" />
</p>

## Reproducible Benchmarks

Run the zero-dependency benchmark suite locally to reproduce numbers on your own hardware:

```bash
python benchmarks/bench_enlng.py
```

Measured on `Windows-11-10.0.26300-SP0 (AMD64)`, `12th Gen Intel(R) Core(TM) i5-12450H` (12 logical cores), `enlng version 2026.2 (Native C99)`, `gcc.exe (MinGW.org GCC-6.3.0-1) 6.3.0`, and `CPython 3.13.5` (1 warmup + median of 3 runs; 100% identical stdout across all 3 engines):

| Workload | `enlng run` (VM) | `enlng build` (Native) | `enlng build` Compile | Python (CPython) | VM vs Python | Native vs Python |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Recursive Fibonacci (`fib(30)`) | 128.1 ms | 20.0 ms | 2641.6 ms | 205.0 ms | 1.60x | 10.26x |
| 8-Queens Solver (`92 solutions x 25`) | 47.1 ms | 34.2 ms | 2893.5 ms | 95.0 ms | 2.01x | 2.78x |
| Prime Sieve (`limit = 100,000`) | 18.9 ms | 89.6 ms | 2960.1 ms | 80.5 ms | 4.26x | 0.90x |
| Tight Integer Loop (`2,000,000 iters`) | 104.4 ms | 26.0 ms | 2810.3 ms | 328.7 ms | 3.15x | 12.66x |
| String + Map Stress (`30,000 ops`) | 290.4 ms | 311.9 ms | 2923.7 ms | 82.0 ms | 0.28x | 0.26x |

> **Why `enlng build` (Native) now outpaces both VM and CPython on `fib(30)` and tight integer loops:** Starting in `2026.2`, C99 codegen lowers pure integer functions and `for ... from ... to` loops into unboxed `int64_t` C locals and fast arithmetic with automatic `BigInt` overflow fallback, reaching `10.26x` (`20.0 ms`) and `12.66x` (`26.0 ms`) over CPython `3.13.5`. List-, string-, and map-heavy workloads (Prime Sieve, String + Map Stress) still operate on boxed `EnlngVal` values with shadow-root GC frames (`0.90x` and `0.26x` vs CPython).

## Key Capabilities

- **Unboxed `int64_t` Native AOT (`--native` / `build`):** Generates standalone ANSI C99 compiled with `gcc`, using unboxed `int64_t` locals with `BigInt` overflow promotion on numeric loops/recursion and `EnlngRootFrame` shadow-root GC tracking for heap values.
- **Compact Binary `bytes` & Pure-C99 Cryptography:** Fixed-overhead mutable `bytes` buffers (`bytes_new`, hex/Base64, binary file I/O, slice/concat) plus `random_bytes`, `hmac_sha256`, `pbkdf2_sha256`, constant-time `secure_equal`, and IEEE `crc32`.
- **Safe Subprocesses & Upgraded Networking:** Shell-free `exec_process(argv, stdin)` returning `{code, stdout, stderr}`, IPv6 dual-stack TCP, UDP sockets (`udp_open`/`udp_send`/`udp_recv`/`udp_close`), `net_poll`, socket timeouts, and TLS/chunked `http_request`.
- **Resource Safety, Module Isolation & Pure-C Formatting:** Scope cleanup via `defer` / `always do:` (LIFO across returns and `try`/`on error` unwinds), `error_trace()`, `use ... as alias` isolated module maps, and deterministic pure-C99 `enlng fmt [--check]`.
- **Native C FFI (`function ... from "..."`):** Call shared C libraries directly with `check that ... is a <kind>` and `give a <kind>`, cross-platform library aliases (`"libm"`, `"libc"`), optional `as "<c_symbol>"` aliasing, `try`/`on error` handling, and `--native` support. See [examples/c_ffi_demo.enlng](examples/c_ffi_demo.enlng) and [docs/SYNTAX_REFERENCE.md](docs/SYNTAX_REFERENCE.md#16-native-c-library-calls-c-ffi).
- **VS Code Extension `v2.0.0` (`enlng lsp`):** Install `vscode-enlang/enlang-official-2.0.0.vsix` for live diagnostics, hover docs, completions, go-to-definition, document outline, find-references, symbol rename, and signature help powered by `enlng lsp`. See [docs/SYNTAX_REFERENCE.md](docs/SYNTAX_REFERENCE.md#17-vs-code-extension-v200-enlng-lsp-setup-guide).
- **Continuous Hardening:** Tested under Linux ASan + UBSan CI (`test-asan-ubsan-fuzz`), 602 adversarial parser/CLI fuzz cases, 42 `enlngdb` V5 crash/tamper fault-tolerance tests, pure-Enlng `2026.2` suites across VM & native (`gcc`/`clang`), and 282+ VM-vs-native parity programs.

## Tools

| Tool | Files | Purpose |
|---|---|---|
| `enlng` | `.enlng` | Core language: VM, `gcc` AOT compiler, test runner, debugger, package CLI, LSP server |
| `enlngdb` | `.enlngdb` | Embedded V5 database written in C with plain-word statements, WAL recovery, and hash indexes |
| `enlngf` | `.enlngf` | Markup, layout compiler, local HTTP server, and Win32 preview |
| `enlngd` | `.enlngd` | Design token compiler generating CSS custom properties |
| `enlngs` | `.enlngs` | Reactive script engine and JS compiler |
| `enlngm` | `.enlngm` | Mobile screen definition tool and C exporter |
| `enlangg` | any of the above | Unified front-door dispatcher for all six domain file types |

## The Enlng Book (Edition 2026.2)

[The Enlng Book](https://enlangg.site/enlangg_the_enlng.pdf) ([PDF in repo](book/enlangg_the_enlng.pdf)) is a 24-chapter, 173-page manual derived directly from the C99 implementation. All runnable program blocks and diagnostic error blocks are executed live against `enlng 2026.2` during the book build ([`book/build_book.py`](book/build_book.py)), covering dual syntax, closures, C3 MRO classes, sockets, `run together:` threads, C FFI, all 12 standard library modules, 173 C built-ins + 23 prelude functions, and CLI/migration appendices.

## Packages, Debugger & LSP

```bash
enlng add ../shared/geometry        # install a package from a folder, file, or git URL
enlng packages                      # list installed packages
enlng install                       # restore packages listed in enlng_packages.txt
enlng debug program.enlng           # interactive statement-by-statement debugger
enlng lsp                           # Language Server Protocol over stdio
```

Import an installed package by name with `use "geometry"`.

## Try It in the Browser

The browser playground at <https://enlangg.site/playground.html> runs the same C interpreter compiled to WebAssembly (`tools/build_wasm.ps1`) entirely client-side. No code is sent to a server.

## Repository

```text
assets/         official SVG banners and architecture diagrams for documentation
src/            core C99 implementation: lexer, parser, register VM, C codegen, LSP, runtime
enlng.c         enlng executable entrypoint
enlngdb/        embedded V5 database engine (.edb / .edb-wal)
enlngf/ enlngd/ enlngs/ enlngm/   companion domain tools
lib_*.enlng     standard library modules written in Enlng
docs/           syntax reference, pointers guide, and EnlngDB documentation
examples/       runnable sample programs (including C FFI and Log Sentinel)
book/           The Enlng Book (24 chapters, Edition 2026.2) and EnlngDB manual
website/        enlangg.site static pages, WASM playground, installers, and social metadata
desktop/        Enlangg Studio desktop app
installer/      Windows setup compiler and POSIX installer builder
vscode-enlang/  VS Code extension v2.0.0 (enlng lsp client + syntax highlighting)
benchmarks/     reproducible VM, native gcc, and CPython benchmark suite
tools/          WASM build script and developer utilities
hackerrank/     algorithmic challenge solutions in Enlng
tests/          parity, fuzz safety, ASan/UBSan, installer, and fault-tolerance suites
```

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for instructions on building from source, running all test and fuzz suites, and [reporting bugs](.github/ISSUE_TEMPLATE/bug_report.md).
