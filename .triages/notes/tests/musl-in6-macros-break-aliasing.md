---
name: musl-in6-macros-break-aliasing
description: "musl's IN6_IS_ADDR_* read an address through uint32_t casts; gcc -O2 on aarch64 musl read stale bytes, so tests compare s6_addr bytes"
updated: 2026-12-02
---

musl defines `IN6_IS_ADDR_LOOPBACK` and its siblings with `((uint32_t *)(a))[i]` reads. glibc reads the `s6_addr32`
union member instead, which is defined behaviour. On `aarch64-linux-musl` (Alpine gcc 15, `-O2`/`-O3`), `test_net`'s check
of an address `sppc_set_sockaddr_v6` had just written bytewise failed. It passed with `-fno-strict-aliasing`, at `-O0`
and in a standalone repro, and on x86_64 musl.

**Why:** the type-punned read is undefined behaviour, so whether it works depends on the compiler and the target.
**How to apply:** in tests, check an IPv6 address by `memcmp` of `s6_addr` against the expected bytes, never with the
libc `IN6_IS_ADDR_*` macros. Before suspecting sppc when a check fails only on musl, retry with `-fno-strict-aliasing`.
