#pragma once

/// Arithmetic on "struct timespec", and the pause a retried wait backs off
/// by. Read by every platform's file before anything of its own, as
/// platform/darwin.h's timed locks come ahead of platform/posix.h and
/// platform/shared.h. Each value given and returned is normalised: 0 <=
/// "tv_nsec" < 1 s; a difference may have a negative "tv_sec".

#include <sppc/config.h>
#include <sppc/macros.h>
#include <stdint.h>
#include <time.h>

#define _SPPC_NS_PER_SEC 1000000000L

// The pause between two tries of a lock or once built from tries: from
// 50 us, doubling up to 1 ms, and never past a deadline.
#define _SPPC_BACKOFF_MIN_NS 50000L
#define _SPPC_BACKOFF_MAX_NS 1000000L

/// "a" + "b".
_gnu_inline
struct timespec _sppc_ts_add(const struct timespec a, const struct timespec b) {
  struct timespec out = {a.tv_sec + b.tv_sec, a.tv_nsec + b.tv_nsec};
  if (out.tv_nsec >= _SPPC_NS_PER_SEC) {
    out.tv_sec += 1;
    out.tv_nsec -= _SPPC_NS_PER_SEC;
  }
  return out;
}

/// "a" - "b": negative ("tv_sec" < 0) when "b" is the later.
_gnu_inline
struct timespec _sppc_ts_sub(const struct timespec a, const struct timespec b) {
  struct timespec out = {a.tv_sec - b.tv_sec, a.tv_nsec - b.tv_nsec};
  if (out.tv_nsec < 0) {
    out.tv_sec -= 1;
    out.tv_nsec += _SPPC_NS_PER_SEC;
  }
  return out;
}

/// "t" in nanoseconds (no overflow check: about 292 years either way).
_gnu_inline
int64_t _sppc_ts_ns(const struct timespec t) {
  return (int64_t)t.tv_sec * _SPPC_NS_PER_SEC + t.tv_nsec;
}
