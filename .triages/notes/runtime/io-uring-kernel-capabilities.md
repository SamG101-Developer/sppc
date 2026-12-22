---
name: io-uring-kernel-capabilities
description: "The ring asks the kernel at setup what it has (opcode probe, timeout clocks, EXT_ARG) and declines what it lacks; wall-clock sleeps block without the clocks; WAITALL recv is finished by hand"
updated: 2026-12-22
---

The floor is RHEL 8 (4.18, no io_uring), but the kernels between it and 5.15 have a ring that lacks things.
`_gt_io_setup` (async/io_uring.h) asks the kernel what it has, rather than reading its version or feature bits, which
a backport or a sandbox can make wrong:

- **Opcodes**, `IORING_REGISTER_PROBE` (5.6), into `_gt_R.io.ops`. `_gt_io_begin` declines an opcode the kernel lacks.
  A failed probe (5.1 to 5.5) gives up the ring: those kernels also lack the plain read, write, recv and send
  opcodes (5.6), so every call would be declined, and before this they all failed with EINVAL.
- **Timeout clocks**, `IORING_TIMEOUT_REALTIME` / `_BOOTTIME` (5.15), by submitting an absolute wall-clock timeout
  already passed (-ETIME if taken, -EINVAL if not). Without them a wall or boot clock sleep takes the plain call, which
  holds the thread's other tasks for its length; a monotonic one stays on the ring. std's `sleep` is monotonic (an
  `Instant` deadline), so only a `sleep_until` on a `TimePoint` blocks. Decided 2026-12-22 to keep that rather than
  time wall-clock sleeps on the monotonic clock: it is correct, only less concurrent, and only on 5.6 to 5.14 without
  the backport below (in practice RHEL 9's 5.14). Before this, those sleeps failed with EINVAL.
- **A timeout on the wait**, `IORING_ENTER_EXT_ARG` (5.11), by a zero-length timed enter. Without it a timed wait
  (`_gt_io_poll_until`) submits a timeout entry counting one completion. Before this, the enter failed at once and a
  timed lock or condition wait busy-spun until its deadline.

Not askable, so handled for every kernel: an older ring hands back a `MSG_WAITALL` recv with what has arrived (6 of
11 bytes on 5.10.130), so `_gt_try_recv` waits for the rest itself; on a kernel that waits, its loop never runs.

The 5.10 stable series later took a backport of io_uring from a newer kernel: 5.10.276 reports EXT_ARG and the
timeout clocks, 5.10.130 neither. Version numbers say little about a ring, which is why it is asked.

`tests/old_kernel.c` runs a program with seccomp refusing what an older kernel lacks: `4.18` fails `io_uring_setup`,
`5.5` fails the probe, `5.10` fails `IORING_ENTER_EXT_ARG`. Every default-backend test runs under all three
(`<test>_linux<kernel>` in ctest), except under an emulator. What the kernel *reports* (a missing opcode, the
timeout clocks) cannot be refused that way, so `test_gt_io.c` clears those fields itself. Real kernels run in CI
too: [[old-kernels-in-qemu]].

**Why:** P1.6 of spp's `docs_wip/ci-production-readiness-plan.md`, 2026-12-22. None of this was checked before, and
CI's kernels are all newer than 5.15, so no failure had shown.

**How to apply:** a new opcode or flag the ring uses: look up the kernel that added it; if that is after 5.6, ask the
kernel at setup and decline without it, and add an `old_kernel` mode if seccomp can refuse it. A new `_gt_try_*`
passes its opcode to `_gt_io_begin`, which checks it.
