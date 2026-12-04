<div align="center">

<a href="https://enlangg.site">
  <img src="assets/hero-banner.svg" alt="Enlangg 2026.3 — Programming in Plain English" width="100%" />
</a>

<br />

[![Release](https://img.shields.io/github/v/release/Aero99op/enlang-main?label=Release&style=flat-square&color=F59E0B&labelColor=0F172A)](https://github.com/Aero99op/enlang-main/releases/tag/toolchain-v2026.3)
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

Measured on `Windows-11-10.0.26300-SP0 (AMD64)`, `12th Gen Intel(R) Core(TM) i5-12450H` (12 logical cores), `enlng version 2026.3 (Native C99)`, `gcc.exe (MinGW.org GCC-6.3.0-1) 6.3.0`, and `CPython 3.13.5` (1 warmup + median of 3 runs; 100% identical stdout across all 3 engines):

| Workload | `enlng run` (VM) | `enlng build` (Native) | `enlng build` Compile | Python (CPython) | VM vs Python | Native vs Python |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Recursive Fibonacci (`fib(30)`) | 221.6 ms | 22.0 ms | 13763.4 ms | 296.3 ms | 1.34x | 13.48x |
| 8-Queens Solver (`92 solutions x 25`) | 73.0 ms | 50.2 ms | 14554.8 ms | 168.7 ms | 2.31x | 3.36x |
| Prime Sieve (`limit = 100,000`) | 31.0 ms | 28.1 ms | 14528.0 ms | 132.4 ms | 4.26x | 4.71x |
| Tight Integer Loop (`2,000,000 iters`) | 186.6 ms | 42.9 ms | 13981.3 ms | 645.3 ms | 3.46x | 15.04x |
| String + Map Stress (`30,000 ops`) | 57.7 ms | 44.3 ms | 14081.7 ms | 148.3 ms | 2.57x | 3.35x |

> **5/5 VM and 5/5 Native benchmark wins vs CPython `3.13.5`:** Register bytecode VM fast paths, unboxed `int64_t` AOT C99 lowering (`enlng build`) with automatic `BigInt` overflow fallback, and pooled list/string/map runtime optimizations beat CPython across every scalar and heap workload (`1.34x`–`4.26x` on VM; `3.35x`–`15.04x` on Native) with byte-identical output.

## Key Capabilities

- **True No-GIL Multi-Core Concurrency, `async`/`await`, & OS Event Reactor:** Shared-memory threads (`spawn_task`, `run_pool`, `mutex_*`, `atomic_*`, buffered `channel` + `channel_select`) coordinated via stop-the-world GC safepoints, contextual `async`/`await` + `await_all`/`await_any`, and a native `epoll` / `kqueue` / WSAPoll reactor.
- **Built-In HTTP/1.1 Server, WebSockets, & TLS 1.3:** Multi-threaded `http_server_*` with route params, middleware, static file serving, multipart parsing, SSE, RFC 6455 WebSockets (`ws_upgrade`/`ws_connect`), and optional OpenSSL/Schannel TLS 1.3 (`tls_*`, `http_server_start_tls`).
- **Full C ABI Bridge (FFI v2) & Systems Stack:** Declare shared C functions up to 12 arguments (`function ... from "..."`) with `small float`, `unsigned whole number`, `boolean`, `bytes`, `pointer`, C callbacks (`ffi_callback`), `struct_pack`/`struct_unpack`, and `mem_*`/`ptr_*` helpers alongside native static checking (`enlng check`), `contract`/`implements`, generics (`T?`, `<T>`), and 32B-aligned SIMD `tensor_*` operations (`tensor_matmul`, `tensor_softmax`).
- **Modern Language Ergonomics & Cryptography/Formats:** Mutable closure upvalues, structural `match`/`case`, `yield` generators, `*args`/`...rest`, operator overloading (`__add`, `__eq`, `__str`), typed errors (`fail`/`raise Type(...)`), pure-C99 crypto (`sha512`, `blake2b`, `aes256_gcm_*`, `chacha20_poly1305_*`, `x25519_*`, `ed25519_*`, `argon2id`), RFC 1951 Deflate/Gzip/ZIP, CSV/TOML/YAML, OS signals, raw TTY, and verifiable `enlng.lock` package manifests.
- **Unboxed `int64_t` Native AOT & Register VM:** Same pure-C99 lexer/parser executes directly via the Register Bytecode VM (`enlng run`), compiles to native executables (`enlng build` / `--native`), formats deterministically (`enlng fmt [--check]`), and serves IDE features via `enlng lsp` (`vscode-enlang/enlang-official-2.0.0.vsix`).
- **Continuous Hardening:** Tested under Linux ASan + UBSan CI (`test-asan-ubsan-fuzz`), 602 adversarial parser/CLI fuzz cases, 42 `enlngdb` V5 crash/tamper fault-tolerance tests, 17 pure-Enlng verification suites across VM & native (`gcc`/`clang`), and 282+ VM-vs-native parity programs.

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

## The Enlng Book (Edition 2026.3)

[The Enlng Book](https://enlangg.site/enlangg_the_enlng.pdf) ([PDF in repo](book/enlangg_the_enlng.pdf)) is a 24-chapter, 173-page manual derived directly from the C99 implementation. All runnable program blocks and diagnostic error blocks are executed live against `enlng 2026.3` during the book build ([`book/build_book.py`](book/build_book.py)), covering dual syntax, closures, C3 MRO classes, sockets, `run together:` threads, C FFI, all 12 standard library modules, 328 C built-ins (318 public + 10 internal helpers) + 23 prelude functions, and CLI/migration appendices.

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
book/           The Enlng Book (24 chapters, Edition 2026.3) and EnlngDB manual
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
