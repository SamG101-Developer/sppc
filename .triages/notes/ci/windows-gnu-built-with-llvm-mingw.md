---
name: windows-gnu-built-with-llvm-mingw
description: "x86_64-windows-gnu is built with llvm-mingw's clang, not MinGW gcc: gcc passes _Float16 to __extendhfsf2 in ECX, LLVM (and sppc) in XMM0"
updated: 2026-12-02
---

The `x86_64-windows-gnu` target in `_build.yaml` builds with `x86_64-w64-mingw32-clang` from a pinned
`mstorsjo/llvm-mingw` release (UCRT, zip + sha256), with Ninja, on `windows-latest`. MinGW gcc (14, checked
2026-12-02) passes a `_Float16` to the `__extendhfsf2` libcall as an integer in ECX; LLVM's Win64 convention, which spp
emits and `softfloat.h`'s `_sppc_half_t` follows, passes it in XMM0. A gcc build links its own casts to sppc's
exported helper, so `test_softfloat` fails every check (129026) at `-O0`/`-O1` and in Release, where only constant
folding at `-O3` in a small repro hid it. Built with clang, the whole suite passes. The shipped library is correct for spp
either way; the gcc build is simply not the one spp links with.

CMake names the MinGW DLL `sppc.dll` (`PREFIX ""`), as spp's `SharedLibraryName` expects; spp links a
`windows-gnu` DLL directly, so no import library ships. A CI step fails if `sppc.dll` imports any `lib*.dll`
(llvm-mingw's libunwind, libc++ or winpthread would have to ship beside it).

**Why:** the binaries must match the ABI LLVM generates calls with, and the tests must exercise that ABI.
**How to apply:** test MinGW locally with clang (`windows-native-from-wsl`), not gcc. Bump `LLVM_MINGW`/`LLVM_MINGW_SHA256`
and the unpacked folder name together. An `aarch64-windows-gnullvm` target would use the same release's aarch64 compiler,
but needs an arm64 Windows runner to test.
