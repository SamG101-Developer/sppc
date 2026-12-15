---
name: thread-local-buffers-and-parking
description: "A per-thread scratch buffer must not be held across anything that can park the task: another task on the thread reuses it"
updated: 2026-12-03
---

Green tasks share their OS thread, so a thread-local buffer (`_sppc_win_paths`, say) is safe only while no call
between filling it and the last use can park the running task. Anything that reaches the async runtime can park it:
a socket read or write on Windows (`_sppc_win_transfer_n`, through the completion port), a lock, a sleep, or a ring
op on Linux.

**Why:** the efficiency review (2026-12-03) proposed a thread-local 64 KiB buffer for `_sppc_win_copy`, but its
write to a socket parks the task, and a second task's `sendfile` on the same thread would overwrite the buffer
mid-copy. It keeps its per-call `malloc`.

**How to apply:** use the task's own stack, or a heap buffer per call, for anything that lives across I/O. A
thread-local buffer is for conversions used and done with before the next runtime call (path names).
