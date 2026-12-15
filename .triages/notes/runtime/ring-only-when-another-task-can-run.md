---
name: ring-only-when-another-task-can-run
description: "io_uring and IOCP ops are declined when no other task is runnable or in flight; a lone task's I/O is the plain syscall"
updated: 2026-12-15
---

`_gt_io_begin` / `_gt_io_begin_fd` (async/io_uring.h) go through `_gt_io_worth_it()`: the ring only when another task
is on the run queue or already waiting on the ring. Otherwise the call is the plain syscall, which blocks the thread,
exactly as waiting in the ring would when nothing else can run.

IOCP does the same since 2026-12-15: `_gt_iocp_attach` / `_connect` / `_accept` (async/iocp.h) check
`_gt_io_worth_it()`, which there too is `_gt_io_ready() && _gt_others_could_run()` (async/sched.h). A socket a lone
task uses stays untied; one already tied takes the plain call, which posts no packet (a call without an OVERLAPPED
never does). test_iocp_win's `check_lone_task_skips_port` checks both. A lone task's sleep is the plain call there
too: on the thread's cached timer it is two calls (set, wait), the port's three. With nothing runnable, a ring
submit also waits in the same `io_uring_enter` (`_gt_io_wait`), one call where it was two. The backend itself only
starts on the first spawn: [[io-backend-starts-on-first-spawn]].

**Why:** the ring used to start in `sppc_init` on every Linux program, so every `println` of a program with no tasks used to
cost `fcntl` + submit + wait + a switch back to itself, and a tty or pipe write went through an io-wq worker thread.
Measured 2026-12-03: 100 writes went from 200 syscalls (100 `fcntl`, 100 `io_uring_enter`) to 100 `write`. On
Windows a lone task's send was WSASend + GetQueuedCompletionStatusEx (more with a packet posted) + WSAGetOverlappedResult;
a connect or accept added the extension lookup, getsockopt, CreateIoCompletionPort and the protocol info.

**How to apply:** a test meant to exercise a ring or port op must have a second task runnable or in flight when it starts
the op, or it is testing the fallback. Don't "fix" a lone task's I/O back onto the ring.
