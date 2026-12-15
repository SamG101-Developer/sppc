---
name: page-size-needs-no-runtime
description: "One page-size helper, _sppc_page_size(), reading no runtime state; a cache in _gt_R once faulted Windows mmap on a plain thread"
updated: 2026-12-15
---

`_sppc_page_size()` (async/vmem.h) is the only page-size lookup. It reads the system each time (`sysconf`, or
`GetSystemInfo`, neither a kernel call) and touches no runtime state, so any thread can ask.

**Why:** there used to be a second helper, `_gt_page()`, that cached the size in `_gt_R`, the calling thread's runtime,
which exists only once that thread has started it (`_gt_live()`). Windows' `sppc_mmap` / `sppc_memprotect` /
`sppc_munmap` used it, and on a thread made by `sppc_pthread_create` that never ran a task `sppc_mmap` faulted reading
address 0x48 (found 2026-12-03). The main thread hid it, since `sppc_init` starts the runtime there. The cache was
removed on 2026-12-15: it saved nothing worth a second helper.

**How to apply:** do not add a page-size cache to `gt_runtime`, and do not make platform code read `_gt_R` for
anything a plain thread may need. A test of any API that may run on a plain thread should call it from a
`sppc_pthread_create` thread too, not just from main.
