[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)

# Enlangg: Programming in Plain English

> *"A programming language shouldn't be a barrier between your idea and a real-world solution — it should be a bridge."*

<p align="center">
  <a href="https://enlangg.vercel.app"><img src="website/logo.svg" alt="Enlangg Logo" width="100" height="100"/></a>
</p>

Enlangg is a programming language whose programs read like sentences, paired with a small suite of native C99 CLI tools. The language is called Enlng (files end in `.enlng`). Programs run directly via the built-in register bytecode VM or compile through C99 + `gcc` into standalone executables.

- Website, playground and manual: <https://enlangg.vercel.app>
- Complete syntax, C FFI & LSP reference: [docs/SYNTAX_REFERENCE.md](docs/SYNTAX_REFERENCE.md)
- License: [MIT](LICENSE)

## Current Status & Honest Limitations

- **Code signing & installers:** Prebuilt Windows (`.exe`) and macOS binaries are currently unsigned, so Windows SmartScreen or macOS Gatekeeper may show a warning on first launch. You can verify checksums on the install page or build directly from source with `make`.
- **Package ecosystem:** The toolchain is young; third-party packages are installed via local folders, files, or Git URLs (`enlng add <git-url>` + `enlng_packages.txt`) rather than a central package registry.
- **Database engine (`enlngdb` V5):** Includes WAL crash recovery, per-256-row checksums, foreign keys, and stored hash equality indexes; B-Tree range indexes are planned for a future release.
- **Best fit today:** Great for scripts, CLI utilities, local data apps, automation, and learning — not yet hardened for mission-critical enterprise production workloads.

## Install

**Windows.** Download `enlangg-setup.exe` from the website. It installs for the current user, with no administrator rights, and adds the tools to `PATH`.

**Linux and macOS.**

```bash
curl -fsSL https://enlangg.vercel.app/install.sh | bash
```

**From source.** You need a C compiler (gcc or clang) and `make`.

```bash
make
make install PREFIX=$HOME/.local
```

## Dual-Syntax Design (Plain English & Compact Symbolic)

Enlng supports both prose-style English keywords and familiar symbolic operators in the same parser. Both snippets below compile to the same bytecode VM instructions and native `gcc` C99 output (`Higher tier` / `Net pay: 63140`):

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

```bash
enlng run hello.enlng             # built-in register bytecode VM, no C compiler needed
enlng run --native hello.enlng    # compile with gcc + shadow-root GC, then run
enlng build hello.enlng -o hello  # compile with gcc to a standalone native executable
```

## Reproducible Benchmarks

Run the zero-dependency benchmark suite locally to reproduce numbers on your own hardware:

```bash
python benchmarks/bench_enlng.py
```

Measured on `Windows-11-10.0.26300-SP0 (AMD64)`, `12th Gen Intel(R) Core(TM) i5-12450H` (12 logical cores), `enlng version 5.7.5 (Native C99)`, `gcc.exe (MinGW.org GCC-6.3.0-1) 6.3.0`, and `CPython 3.13.5` (1 warmup + median of 3 runs; 100% identical stdout across all 3 engines):

| Workload | `enlng run` (VM) | `enlng build` (Native) | `enlng build` Compile | Python (CPython) | VM vs Python | Native vs Python |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| Recursive Fibonacci (`fib(30)`) | 92.7 ms | 879.5 ms | 3478.5 ms | 238.9 ms | 2.58x | 0.27x |
| 8-Queens Solver (`92 solutions x 25`) | 54.0 ms | 34.5 ms | 3633.1 ms | 108.6 ms | 2.01x | 3.15x |
| Prime Sieve (`limit = 100,000`) | 20.6 ms | 65.5 ms | 3621.2 ms | 111.2 ms | 5.40x | 1.70x |
| Tight Integer Loop (`2,000,000 iters`) | 142.8 ms | 1582.6 ms | 3427.6 ms | 505.0 ms | 3.54x | 0.32x |
| String + Map Stress (`30,000 ops`) | 501.2 ms | 485.6 ms | 3413.6 ms | 120.9 ms | 0.24x | 0.25x |

> **Why `enlng run` (VM) beats `enlng build` (Native) on `fib(30)` and tight integer loops:** The register bytecode VM executes unboxed integer fast paths in flat registers, whereas generated C99 currently boxes values (`EnlngVal`) and maintains shadow-root GC frames on each call. `enlng build` produces standalone zero-runtime executables and excels on array/FFI-heavy workloads like 8-Queens (3.15x vs CPython), while unboxed C codegen and map/string allocation overhead are active optimization targets.

## Key Capabilities

- **Native C FFI (`function ... from "..."`):** Call shared C libraries directly with `check that ... is a <kind>` and `give a <kind>`, cross-platform library aliases (`"libm"`, `"libc"`), optional `as "<c_symbol>"` aliasing, `try`/`on error` handling, and `--native` support. See [examples/c_ffi_demo.enlng](examples/c_ffi_demo.enlng) and [docs/SYNTAX_REFERENCE.md](docs/SYNTAX_REFERENCE.md#16-native-c-library-calls-c-ffi).
- **Native Codegen & Shadow-Root GC (`--native` / `build`):** Generates standalone ANSI C99 compiled with `gcc` and shadow-root GC tracking (`EnlngRootFrame`) for long-running loops.
- **VS Code Extension `v2.0.0` (`enlng lsp`):** Install `vscode-enlang/enlang-official-2.0.0.vsix` for live diagnostics, hover docs, completions, go-to-definition, and document outline powered by `enlng lsp`. See [docs/SYNTAX_REFERENCE.md](docs/SYNTAX_REFERENCE.md#17-vs-code-extension-v200-enlng-lsp-setup-guide).

## Tools

| Tool | Files | What it does |
|---|---|---|
| `enlng` | `.enlng` | The language: run, build, test, debug, packages, editor server |
| `enlngdb` | `.enlngdb` | A database written in C, with statements in English |
| `enlngf` | `.enlngf` | Window and page layouts |
| `enlngd` | `.enlngd` | Styles |
| `enlngs` | `.enlngs` | Scripts |
| `enlngm` | `.enlngm` | Mobile screens |
| `enlangg` | any of the above | A front door that picks the right tool for a file |

## Packages, the debugger and editor help

```bash
enlng add ../shared/geometry        # install a package from a folder, a file or a git address
enlng packages                      # list what is installed
enlng install                       # install everything named in enlng_packages.txt
enlng debug program.enlng           # run one statement at a time
enlng lsp                           # editor server (Language Server Protocol)
```

A package is used by name: `use "geometry"`.

## Try it in the browser

The playground at <https://enlangg.vercel.app/playground.html> runs the same interpreter, built to WebAssembly from the same C sources (`tools/build_wasm.ps1`). Nothing is sent to a server.

## Repository

```
src/            the language: lexer, parser, bytecode VM, interpreter, C generator, LSP server
enlng.c         the build of the enlng tool (includes src/)
enlngdb/        the database engine
enlngf/ enlngd/ enlngs/ enlngm/   the other tools
lib_*.enlng     the standard library, written in Enlng
docs/           complete syntax reference, C FFI & VS Code LSP guide
examples/       example programs (including C FFI demo)
book/           the source of the manual (The Enlng Book)
website/        the website, the playground and Enlangg Studio
desktop/        Enlangg Studio for Windows (Electron)
installer/      the Windows installer
vscode-enlang/  VS Code extension v2.0.0 (enlng lsp client + syntax highlighting)
benchmarks/     reproducible VM, native gcc, and CPython benchmarks
tools/          WASM build script and developer utilities
hackerrank/     HackerRank challenge solutions in Enlng
tests/          the test, fuzz, and fault-tolerance suites
```

## Contributing

See [CONTRIBUTING.md](CONTRIBUTING.md) for instructions on building from source, running all test & fuzz suites, and reporting bugs.
