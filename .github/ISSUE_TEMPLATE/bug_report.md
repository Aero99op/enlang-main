---
name: Bug report
about: Report a crash, miscompilation, or unexpected behavior in Enlangg
title: "[Bug]: "
labels: bug
---

## Toolchain Version
Run `enlng --version` (or the failing tool with `--version`) and paste the output:
```text
enlng version 2026.3 ...
```

## OS & Architecture
- OS (e.g., Windows 11 x86_64, Ubuntu 22.04 x86_64, macOS arm64):
- C compiler if using `--native` / `enlng build` (e.g., `gcc --version`):

## Minimal Reproduction
Paste the smallest `.enlng` or `.enlngdb` snippet that reproduces the issue:
```enlng
type enlng

```

## Expected Behavior
What should happen?

## Actual Behavior / Output
Paste exact stdout/stderr and exit code (state whether observed under `enlng run`, `enlng run --native`, `enlng build`, or `enlngdb`).
