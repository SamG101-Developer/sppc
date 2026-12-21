---
name: stack-overflow-window
description: "a fault is reported as a stack overflow if it lands in the thread's guard or 1 MiB below the stack; bounds read at altstack setup, not in the handler"
updated: 2026-12-21
---
On POSIX, `_sppc_bt_overflow_up` (backtrace/posix.h, run from `_sppc_bt_altstack_up` on every thread sppc sets up)
records each thread's overflow window: from 1 MiB below the stack's low end up to the end of its guard (at least a
page). The handler appends `: stack overflow` to the fatal-signal line when a SIGSEGV/SIGBUS address falls in it.
glibc reports the guard as part of the stack (the low end it gives is the guard's). The main thread
(`_sppc_bt_overflow_up(true)`, from `_sppc_bt_install` in `sppc_init`) has no guard of its own, only the kernel's gap
below the stack limit, and musl and FreeBSD's libthr under-report its size (musl: the pages mapped so far, 128 KiB at
start; libthr: a fixed default), so its low end is `top - RLIMIT_STACK`. The limit also counts the argument and
environment strings above the reported top (glibc reads them from /proc/self/maps, others don't), so the real end
sits a few KiB above `top - limit`: the main thread's window reaches 1 MiB above it as well as below. A frame bigger
than a page is probed page by page, so the first fault can land below the guard. Darwin raises SIGBUS for a guard-page
hit, not SIGSEGV. Darwin also does not carry a thread's sigaltstack into a forked child (POSIX says it should):
an overflow there had no stack for the handler and the kernel ended the child unreported, neither SIGSEGV nor SIGBUS.
`_sppc_bt_install` registers `_sppc_bt_altstack_after_fork` with `pthread_atfork` to re-arm it (confirmed in CI
2026-12-21; the thread case passed before, its thread being made in the child).

**Why:** what reads the bounds is not async-signal-safe (`pthread_getattr_np` parses /proc/self/maps for the main
thread), so the handler must only compare against values stored earlier. A thread sppc never set up (created
outside `sppc_pthread_create`) has no window and gets the plain message.

**How to apply:** a new thread entry point must call `_sppc_bt_altstack_up`, which now also records the window.
Keep the `fatal signal: SIG...` prefix intact: spp's tests/codegen check scripts grep for it.
