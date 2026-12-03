#pragma once

/// Half-precision ("F16") conversions in integer arithmetic, and the
/// compiler-rt helpers LLVM calls for them where the platform's runtime has
/// none. A target with no half instructions converts a half through a libcall
/// (__extendhfsf2, __truncsfhf2, __truncdfhf2): libgcc has them only where gcc
/// has "_Float16" (x86, AArch64, RISC-V), libSystem on macOS, and the MSVC
/// runtime not at all, so a program using F16 failed to link there ("undefined
/// reference to __extendhfsf2" on mips, ppc, s390x, loongarch). AArch64
/// converts with "fcvt" and needs none. Each rounds once, to nearest even, and
/// keeps a NaN's sign and the top of its payload, quiet.

#include <sppc/config.h>
#include <sppc/macros.h>
#include <stdint.h>
#include <string.h>

// ==================== SOFT FLOAT ====================

/// A double's bits as a half's, rounded to nearest even: an infinity past the
/// half's range, a signed zero below its smallest subnormal.
_gnu_inline
uint16_t _sppc_f64_to_f16_bits(const uint64_t bits) {
  const uint16_t sign = (uint16_t)((bits >> 48) & 0x8000u);
  const int exponent = (int)((bits >> 52) & 0x7FFu);
  const uint64_t mantissa = bits & 0xFFFFFFFFFFFFFull;

  // An infinity stays one; a NaN keeps its top payload bits and is made quiet.
  if (exponent == 0x7FF) {
    if (mantissa == 0) { return (uint16_t)(sign | 0x7C00u); }
    return (uint16_t)(sign | 0x7E00u | (uint16_t)(mantissa >> 42));
  }

  // A double subnormal is far below a half's range: a signed zero.
  if (exponent == 0) { return sign; }

  // The half's biased exponent, and how far the 53-bit significand is shifted
  // down to the half's 11 (10 stored); a half subnormal (biased exponent 0 or
  // below) is shifted further, one place per step below 1.
  const int half_exponent = exponent - 1023 + 15;
  if (half_exponent >= 0x1F) { return (uint16_t)(sign | 0x7C00u); }
  const uint64_t significand = mantissa | (1ull << 52);
  const int shift = half_exponent > 0 ? 42 : 43 - half_exponent;
  if (shift > 63) { return sign; }

  uint64_t kept = significand >> shift;
  const uint64_t dropped = significand & ((1ull << shift) - 1);
  const uint64_t halfway = 1ull << (shift - 1);
  if (dropped > halfway || (dropped == halfway && (kept & 1u) != 0)) { ++kept; }

  // A subnormal's bits are the kept value itself: rounding up into the
  // smallest normal (0x400) is that normal's encoding too.
  if (half_exponent <= 0) { return (uint16_t)(sign | kept); }

  // Rounding up past 11 bits carries into the exponent.
  int biased = half_exponent;
  if ((kept >> 11) != 0) {
    kept >>= 1;
    ++biased;
    if (biased >= 0x1F) { return (uint16_t)(sign | 0x7C00u); }
  }
  return (uint16_t)(sign | (uint16_t)(biased << 10) | (uint16_t)(kept & 0x3FFu));
}

/// A float's bits as a half's: through a double, which holds every float
/// exactly, so it is still rounded only once.
_gnu_inline
uint16_t _sppc_f32_to_f16_bits(const uint32_t bits) {
  const uint64_t sign = (uint64_t)(bits & 0x80000000u) << 32;
  const uint32_t exponent = (bits >> 23) & 0xFFu;
  const uint64_t mantissa = bits & 0x7FFFFFu;
  if (exponent == 0xFF) { return _sppc_f64_to_f16_bits(sign | 0x7FF0000000000000ull | (mantissa << 29)); }
  // A float subnormal is far below a half's range too.
  if (exponent == 0) { return (uint16_t)(sign >> 48); }
  return _sppc_f64_to_f16_bits(sign | ((uint64_t)(exponent - 127 + 1023) << 52) | (mantissa << 29));
}

/// A half's bits as a float's, exactly: every half is a float.
_gnu_inline
uint32_t _sppc_f16_to_f32_bits(const uint16_t bits) {
  const uint32_t sign = (uint32_t)(bits & 0x8000u) << 16;
  const uint32_t exponent = (bits >> 10) & 0x1Fu;
  uint32_t mantissa = bits & 0x3FFu;

  // An infinity or a NaN, payload kept.
  if (exponent == 0x1F) { return sign | 0x7F800000u | (mantissa << 13); }

  if (exponent == 0) {
    if (mantissa == 0) { return sign; }
    // A half subnormal is a float normal: shift its leading one into the
    // implicit place, one exponent step per place.
    int unbiased = -14;
    while ((mantissa & 0x400u) == 0) {
      mantissa <<= 1;
      --unbiased;
    }
    return sign | ((uint32_t)(unbiased + 127) << 23) | ((mantissa & 0x3FFu) << 13);
  }
  return sign | ((exponent - 15 + 127) << 23) | (mantissa << 13);
}

// The helpers, on each target that needs them, with the half where LLVM 23
// passes it (checked with llc: what is loaded before each call, read after):
// - in a float register, as a float's low 16 bits: x86-64 Windows (XMM0, msvc
//   has no "_Float16" to spell it with) and loongarch64 ($fa0, not NaN-boxed);
// - in a float register, as a float's high 16 bits: s390x (%f0's top half);
// - as an integer, zero-extended: mips, mips64, ppc, ppc64, m68k and sparc64,
//   compiler-rt's own signature where it has no "_Float16".
// i686 is not here: libgcc has them, and spp targets SSE2 there so LLVM passes
// a half in XMM0 as libgcc does. Exported, as programs call them through
// libsppc (sppc.lib on Windows), ahead of any copy in the C runtime.
#if (SPPC_PLATFORM_WINDOWS && SPPC_ARCH_X86_64) || SPPC_ARCH_LOONGARCH64 || SPPC_ARCH_S390X
  #define _SPPC_HALF_HELPERS 1
  #define _SPPC_HALF_IN_FLOAT 1
  #define _SPPC_HALF_SHIFT (SPPC_ARCH_S390X ? 16 : 0)
#elif SPPC_ARCH_MIPS || SPPC_ARCH_MIPS64 || SPPC_ARCH_PPC || SPPC_ARCH_PPC64 || SPPC_ARCH_M68K || SPPC_ARCH_SPARC64
  #define _SPPC_HALF_HELPERS 1
  #define _SPPC_HALF_IN_FLOAT 0
#else
  #define _SPPC_HALF_HELPERS 0
#endif

#if _SPPC_HALF_HELPERS

#if _SPPC_HALF_IN_FLOAT
typedef float _sppc_half_t;

/// The half a float carries (the bits outside it are garbage, so masked).
_gnu_inline
uint16_t _sppc_half_bits(const _sppc_half_t half) {
  uint32_t in;
  memcpy(&in, &half, sizeof in);
  return (uint16_t)((in >> _SPPC_HALF_SHIFT) & 0xFFFFu);
}

/// A float carrying a half.
_gnu_inline
_sppc_half_t _sppc_half_of(const uint16_t bits) {
  const uint32_t out = (uint32_t)bits << _SPPC_HALF_SHIFT;
  _sppc_half_t result;
  memcpy(&result, &out, sizeof result);
  return result;
}
#else
typedef uint16_t _sppc_half_t;

_gnu_inline
uint16_t _sppc_half_bits(const _sppc_half_t half) { return half; }

_gnu_inline
_sppc_half_t _sppc_half_of(const uint16_t bits) { return bits; }
#endif

// The float __extendhfsf2 returns: its bits on m68k, where LLVM reads a float
// result from %d0 but gcc's m68k-linux returns one in %fp0.
#if SPPC_ARCH_M68K
typedef uint32_t _sppc_f32_ret_t;
#else
typedef float _sppc_f32_ret_t;
#endif

/// A half as a float.
_gnu_inline
_sppc_api _sppc_f32_ret_t __extendhfsf2(const _sppc_half_t half) {
  const uint32_t out = _sppc_f16_to_f32_bits(_sppc_half_bits(half));
  _sppc_f32_ret_t result;
  memcpy(&result, &out, sizeof result);
  return result;
}

/// A float as a half.
_gnu_inline
_sppc_api _sppc_half_t __truncsfhf2(const float value) {
  uint32_t in;
  memcpy(&in, &value, sizeof in);
  return _sppc_half_of(_sppc_f32_to_f16_bits(in));
}

/// A double as a half.
_gnu_inline
_sppc_api _sppc_half_t __truncdfhf2(const double value) {
  uint64_t in;
  memcpy(&in, &value, sizeof in);
  return _sppc_half_of(_sppc_f64_to_f16_bits(in));
}

#endif

// 32-bit Arm: libgcc has the float ones under their EABI names (__gnu_h2f_ieee,
// __gnu_f2h_ieee), and double to half as __gnu_d2h_ieee, but not the
// __aeabi_d2h LLVM calls for it. An __aeabi_ helper takes the base (soft-float)
// convention even under hard float: the double in r0:r1, the half back in r0.
#if SPPC_ARCH_ARM && !SPPC_PLATFORM_WINDOWS
_gnu_inline
_sppc_api __attribute__((pcs("aapcs"))) uint16_t __aeabi_d2h(const double value) {
  uint64_t in;
  memcpy(&in, &value, sizeof in);
  return _sppc_f64_to_f16_bits(in);
}
#endif
