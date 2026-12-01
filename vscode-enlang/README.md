# Enlangg — Official VS Code Extension (v2.0.0)

Official Visual Studio Code extension for **Enlangg**, powered by the real **`enlng lsp`** language server.

## Features

- **Live Language Server (`enlng lsp`):**
  - Real-time diagnostics (exact parser & kind-check errors as you type / save)
  - Hover documentation for keywords, functions, and built-ins
  - Context-aware autocomplete
  - Go to Definition (`F12`) and Document Outline (`Ctrl+Shift+O`)
- **All 6 Enlangg File Types:** `.enlng`, `.enlngdb`, `.enlngf`, `.enlngd`, `.enlngs`, `.enlngm`
- **Built-In Commands (`Ctrl+Shift+P` → `Enlangg:`):**
  - `Enlangg: Run Current File` (`Ctrl+F5` / `Cmd+F5`) → runs `enlng run` / `enlangg run`
  - `Enlangg: Build Standalone Executable` → runs `enlng build`
  - `Enlangg: Debug Current File` → runs `enlng debug`
  - `Enlangg: Run Tests` → runs `enlng test`
  - `Enlangg: Add / Install / List Packages` → `enlng add`, `enlng install`, `enlng packages`
  - `Enlangg: Launch Interactive Mode` → `enlng`

## Setup

1. Install the **Enlangg** toolchain from <https://enlangg.site/install.html> (requires `enlng` 5.6.0+ for `enlng lsp`).
2. Install this extension from `enlang-official-2.0.0.vsix`:
   - Open VS Code → Extensions (`Ctrl+Shift+X`) → `...` → **Install from VSIX...** → pick `enlang-official-2.0.0.vsix`.
3. By default, the extension finds `enlng` automatically on `PATH` or in `%LOCALAPPDATA%\Programs\Enlangg\bin` / `~/.enlangg/bin`. You can override this in VS Code settings via **`enlang.executablePath`**.

## License

MIT — see [LICENSE](../LICENSE).
