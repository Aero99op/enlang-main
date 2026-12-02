[![License: MIT](https://img.shields.io/badge/License-MIT-yellow.svg)](https://opensource.org/licenses/MIT)

# Enlangg: Programming in Plain English

<p align="center">
  <a href="https://enlangg.vercel.app"><img src="website/logo.svg" alt="Enlangg Logo" width="100" height="100"/></a>
</p>

Enlangg is a programming language whose programs read like sentences, and the set of small native tools around it. The language is called Enlng (files end in `.enlng`). The tools are written in C and need nothing else installed to run a program.

- Website, playground and manual: <https://enlangg.vercel.app>
- Complete syntax, C FFI & LSP reference: [docs/SYNTAX_REFERENCE.md](docs/SYNTAX_REFERENCE.md)
- License: [MIT](LICENSE)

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

## A first program

```enlng
type enlng

remember base_salary as 65000
remember bonus as 12000
freeze TAX_RATE as 0.18

remember gross_pay as base_salary plus bonus
remember net_pay as gross_pay minus gross_pay times TAX_RATE

when net_pay > 50000:
    show "Higher tier"
otherwise:
    show "Standard tier"

show "Net pay:" net_pay
```

```bash
enlng run hello.enlng             # built-in register bytecode VM, no C compiler needed
enlng run --native hello.enlng    # compile with gcc + shadow-root GC, then run
enlng build hello.enlng -o hello  # compile with gcc to a standalone native executable
```

## Performance & Key Capabilities

- **6/6 Benchmarks Faster Than Python 3.13.5:** Powered by a pure-C99 register bytecode VM (`src/enlng_vm.c`), Copy-on-Write (CoW) capacity-header strings, and open-addressed Small-String-Optimized (SSO) flat maps (`src/enlng_runtime.h`). Measured on Windows with `enlng version 5.7.3` (`gcc -O3`) vs `Python 3.13.5` (best of 3; median of 10 for startup):

  | Workload | Enlng (`enlng run`) | Python 3.13.5 | Speedup |
  |---|---:|---:|---:|
  | `fib(30)` recursive | 123.59 ms | 260.70 ms | **2.11x** |
  | 2M integer additions | 42.68 ms | 329.58 ms | **7.72x** |
  | 50k map inserts + lookups | 47.18 ms | 148.70 ms | **3.15x** |
  | 50k-number `sort` | 28.72 ms | 130.74 ms | **4.55x** |
  | 70k string concatenations | 16.74 ms | 240.15 ms | **14.34x** |
  | Hello-world startup | 15.38 ms | 114.03 ms | **7.41x** |

- **Native C FFI (`function ... from "..."`):** Call shared C libraries directly with `check that ... is a <kind>` and `give a <kind>`, cross-platform library aliases (`"libm"`, `"libc"`), optional `as "<c_symbol>"` aliasing, `try`/`on error` handling, and `--native` support. See [examples/c_ffi_demo.enlng](examples/c_ffi_demo.enlng) and [docs/SYNTAX_REFERENCE.md](docs/SYNTAX_REFERENCE.md#16-native-c-library-calls-c-ffi).
- **Native Codegen & Shadow-Root GC (`--native` / `build`):** Generates standalone ANSI C99 compiled with `gcc` (`gcc` kept intact across all native builds and installers) with shadow-root GC tracking (`EnlngRootFrame`) for long-running loops.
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
tools/          WASM build script and developer utilities
hackerrank/     HackerRank challenge solutions in Enlng
tests/          the test suites
```

## Contributing

Fork the repository, make a branch, build with `make`, and open a pull request. The test programs are in `tests/`.
