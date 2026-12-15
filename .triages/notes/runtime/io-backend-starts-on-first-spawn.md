---
name: io-backend-starts-on-first-spawn
description: "io_uring / the IOCP port start on a thread's first spawn (_gt_io_start), not in sppc_init; tests call _gt_io_start before _gt_io_ready"
updated: 2026-12-15
---

`_gt_init_slow` starts the runtime without its i/o backend. `_gt_spawn` calls `_gt_io_start()`, which runs
`_gt_io_setup()` once per runtime (`gt_runtime.io_started`; teardown does not clear it, so a backend torn down by
`sppc_cleanup` stays down). Until then `_gt_io_ready()` is false and every call is the plain one, which it would be
anyway: the backend is only used when another task could run ([[ring-only-when-another-task-can-run]]).

**Why:** a program that never spawns paid `io_uring_setup` and two mmaps at init and three calls at cleanup on
Linux, and a port, a timer and a wait packet on Windows, for a backend it never used. Measured 2026-12-15 with
the crash-handler install also cut to one `sigaction` per signal: `sppc_init` went from 38 system calls to 27.

**How to apply:** a test that asks `_gt_io_ready()` before spawning anything must call `_gt_io_start()` first, or
it reports no backend and skips (test_gt_io, test_gt_io_submit, test_iocp_win and test_net do). Don't move the
setup back into `sppc_init`.
