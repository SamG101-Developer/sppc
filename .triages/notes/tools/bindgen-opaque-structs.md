---
name: bindgen-opaque-structs
description: "--opaque NAME binds pointers to a complete struct as CVoidPtr (OSSL_PARAM); array params keep their sugared element, so const T x[] is &T"
updated: 2026-11-20
---

`tools/main.py` binds `T*` params to a complete struct as `&mut T` / `&T`, and only falls back to `CVoidPtr` for
incomplete structs. `--opaque NAME` (repeatable) forces `CVoidPtr` for pointer params to that struct anyway, matched
by any typedef name it is spelt through or by its struct tag (`--opaque OSSL_PARAM` or `--opaque ossl_param_st`). The
check is `_is_opaque` in `_pointer_to`. Array params (`const OSSL_PARAM params[]`) now take their element type from the
sugared array in `_array`, not the canonical one. Before 2026-11-20 the canonical element lost both the typedef name,
which `--opaque` needs, and the `const`, so `const T x[]` params bound as `&mut T` instead of `&T`. Regenerating
sppc's own stub gives the same output before and after this change.

**Why:** C passes some complete structs as arrays or nullable pointers, which a single S++ borrow cannot express.
OpenSSL's `OSSL_PARAM` is the motivating case: `OSSL_PARAM_BLD_to_param` returns a `CVoidPtr`, but every function that
takes one bound as `&mut COsslParamSt`, and outside std there is no way to convert one into the other (`NonNull::cast`
and `Ptr::null` are `!package`).

**How to apply:** when a library has a complete struct that it allocates and hands back, or takes as a
null-terminated array, bind it with `--opaque`. The struct's `cls` is still emitted, and by-value returns of it
(`OSSL_PARAM_construct_*`) still use it.
