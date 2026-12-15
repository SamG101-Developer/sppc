---
name: header-functions-use-sppc-inline
description: "Every header function is _gnu_inline, _gnu_inline_va or _sppc_inline, never bare inline: sppc.c emits them through _SPPC_EMIT, with no extern list"
updated: 2026-12-15
---

A function defined in `headers/sppc/` is declared with `_gnu_inline` (always inlined), `_gnu_inline_va` (variadic or
otherwise not forced), or `_sppc_inline` (with its own attributes such as `_gnu_cold` / `_gnu_noinline`). Never write
a bare `inline` or `static`. `_sppc_inline` (macros.h) is `extern inline` where `_SPPC_EMIT` is defined, which only
`sources/sppc/sppc.c` does, so that file holds every function's external definition without declaring any of them.
The library links with `--gc-sections` (`-dead_strip` on macOS; msvc's Release `/OPT:REF`), which drops the copies
nothing exports or calls.

**Why:** until 2026-12-15 sppc.c redeclared about 260 functions `extern` by hand to force their emission. A missing
line only failed at link time, on whichever target first needed an out-of-line copy (a cold path, a taken
address, an export). Replacing the list left exports and imports identical on Linux (gcc, clang), mingw and msvc,
and made the libraries slightly smaller.

**How to apply:** a bare `inline` function in a header gets no external definition. An export of it, or a call the
compiler does not inline, is then an undefined reference, often only on one target. A prototype written ahead of
its definition may keep plain `inline`, but use `_sppc_inline` there too. Keep variables `extern` in the headers
and define them once in sppc.c.
