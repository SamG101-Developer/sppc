---
name: windows-pthreads-only-what-sppc-calls
description: "windows.h's pthread emulation holds only what sppc's code calls; no attrs, key delete, getspecific, timed* or static initializers"
updated: 2026-12-15
---

`platform/windows.h` (PTHREADS) emulates POSIX threads only as far as sppc's own code calls them (`common.h`,
`async/`, `windows.h`). It is not a general pthreads library. There are no thread, cond, rwlock or barrier
attributes (those parameters are `void const *`, always NULL), no `pthread_key_delete` or `pthread_getspecific`, no
real-time `pthread_*_timed*` forms (use the `_sppc_pthread_*_clock*` ones), no `PTHREAD_*_INITIALIZER`, and no
`nanosleep`. The mutex attributes and kinds stay: `sppc_pthread_mutex_init` uses errorcheck and recursive.

**Why:** decided 2026-12-15. About 20 of these functions and names existed only for tests/test_pthread_win.c,
which was then testing code nothing shipped used. The key table's per-key sequence numbers went with
`key_delete`, since they only stopped a re-made key showing a thread the deleted key's value.

**How to apply:** when shared code starts calling a pthread function Windows lacks, add it to windows.h (function,
`#define` name, a case in test_pthread_win.c) in that change. A test that needs a blocking thread sleep calls
`Sleep` on Windows (see `block_ms` in tests/test_gt_locks.c). Code reading posix.h or darwin.h callers to decide
what Windows needs should ignore them: Windows includes neither.
