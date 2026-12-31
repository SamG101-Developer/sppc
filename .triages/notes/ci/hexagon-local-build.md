---
name: hexagon-local-build
description: "Building and testing the Hexagon (linux-musl) port: Qualcomm's clang toolchain, LLVM's libunwind, and a qemu with an mremap fix"
updated: 2026-12-31
---

There is no gcc for Hexagon Linux. Qualcomm's `toolchain_for_hexagon` release (23.1.6 used; clang, lld, musl, compiler-rt,
libunwind) builds sppc as a cmake cross build, with `CMAKE_C_COMPILER` and `CMAKE_ASM_COMPILER` its
`hexagon-unknown-linux-musl-clang`, and `-DSPPC_LIBUNWIND=<sysroot>/usr/lib/libunwind.a` with
`-DSPPC_LIBUNWIND_INCLUDE=<sysroot>/usr/include`: left to itself cmake finds `libunwind.so`, which would have to ship too.

- **Unwinder:** GNU libunwind has no Hexagon, so `_sppc_bt_frames` has its own branch for LLVM's, whose context is not a
  `ucontext_t`: a fault's walk sets the registers by hand, the pc last.
- **qemu:** needs our fork's `spp-2026.12.31` or newer, which has `qemu-hexagon` and an `mremap` fix. Without the fix
  musl reads the main stack as 1 GB deep: `test_process` fails and every program takes seconds to start. Debian's 10.0
  also gives a wrong pc in the signal context, so a fault has no backtrace.

`_build.yaml`'s `hexagon-linux-musl` row does all this. With both (2026-12-31), 27 of 31 tests pass and the 4 that need
io_uring skip, as qemu has none.

**Why:** the failures look like bugs in the port and are qemu's.
**How to apply:** check the qemu before debugging a Hexagon backtrace or stack-overflow failure. Related: [[qemu-from-spp-fork]].
