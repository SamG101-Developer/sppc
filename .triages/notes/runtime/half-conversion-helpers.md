---
name: half-conversion-helpers
description: "sppc exports __extendhfsf2/__truncsfhf2/__truncdfhf2 (and Arm's __aeabi_d2h) where the C runtime lacks them; each target carries the half where LLVM passes it"
updated: 2026-12-01
---

A target with no half instructions converts an `F16` through compiler-rt libcalls: `__extendhfsf2` (half to float),
`__truncsfhf2` (float to half) and `__truncdfhf2` (double to half). The C runtime has them only on some targets: libgcc
only where gcc has `_Float16` (x86, AArch64, RISC-V; checked against the gcc 14 cross toolchains), macOS in libSystem,
the MSVC runtime never. Elsewhere a program using `F16` failed to link (Windows, 2026-11-18; mips, ppc, s390x,
loongarch64 and Arm in spp's cross unit tests, 2026-12-01). 32-bit Arm's libgcc has the float ones under EABI names
(`__gnu_h2f_ieee`, `__gnu_f2h_ieee`) but lacks the `__aeabi_d2h` LLVM calls for double to half.

`headers/sppc/softfloat.h` defines them where missing, exported, over the portable integer conversions
(`_sppc_f64_to_f16_bits` and friends: one rounding, to nearest even; a NaN keeps its sign and top payload, quiet). The
half travels where LLVM 23 passes it, read off `llc` per triple (`_sppc_half_t`, packed by `_sppc_half_of`, read by
`_sppc_half_bits`):

- x86-64 Windows, loongarch64: a float's low 16 bits (XMM0; `$fa0`, not NaN-boxed);
- s390x: a float's high 16 bits (`%f0`'s top half, `_SPPC_HALF_SHIFT` 16);
- mips, mips64, ppc, ppc64, m68k, sparc64: a zero-extended integer (compiler-rt's non-`_Float16` signature);
- Arm: only `__aeabi_d2h`, `pcs("aapcs")` (double in r0:r1, half in r0, even under hard float);
- m68k also returns `__extendhfsf2`'s float as its bits (`_sppc_f32_ret_t`): LLVM reads a float result from `%d0`,
  gcc's m68k-linux returns one in `%fp0`.

i686 is left to libgcc: its helpers pass a half in XMM0, which matches LLVM only with SSE2, so spp targets `pentium4`
on 32-bit x86 (as Rust's i686 does); with LLVM's `generic` (no SSE2) the result was read from `%ax` and was garbage.

**Why:** the spp maintainer wants `spp.exe` to be the whole install, so compiler-rt's builtins library is not shipped
beside it; sppc already reaches every program through SPP-STL. A full set (F128's `__addtf3` and the rest, float plan L2)
is meant to come from compiler-rt built into spp, not more hand-written helpers here.

**How to apply:** a new target: compile `fpext half`/`fptrunc` with `llc -mtriple=<t>`, see where the half goes, and
check the C runtime (`nm $(<t>-gcc -print-libgcc-file-name)`). Verify end to end: a clang `__fp16` caller linked
against the gcc-built helpers, run under qemu. `tests/test_softfloat.c` checks the exported helpers on every target
that defines them, and `__aeabi_d2h` on Arm.
