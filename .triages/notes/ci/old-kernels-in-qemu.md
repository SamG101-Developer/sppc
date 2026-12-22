---
name: old-kernels-in-qemu
description: "CI boots Ubuntu mainline kernels 4.19, 5.4 and 5.10.130 under qemu with the tests in an initramfs (tools/old_kernel_vm_test.sh); 5.10 must predate its io_uring backport"
updated: 2026-12-22
---

`old-kernel` in `_build.yaml` builds x86_64 Linux on the runner and runs its tests on older kernels, one matrix entry
each: 4.19 (the closest long-term release to the RHEL 8 floor, 4.18: no io_uring), 5.4 (a ring without the opcode
probe) and 5.10.130 (one without EXT_ARG, the timeout clocks or a waiting `MSG_WAITALL`). A container shares the
runner's kernel, so it has to be a VM. `tools/old_kernel_vm_test.sh <build> <kernel> [cache]` downloads the pinned
Ubuntu mainline kernel package (sha256 checked; CI caches it by that), and boots its `vmlinuz` with an initramfs of
busybox, the test binaries and the libraries they load. Its init runs each test as `ctest --show-only=json-v1` lists
it (environment, timeout, skip code), all but `host` tests and the `_linux<kernel>` seccomp runs, and prints one
`old-kernel-result` line over the serial console. No kernel modules and no shared folder are needed. About 30 s a
kernel without KVM; `OLD_KERNEL_TESTS=<regex>` and `OLD_KERNEL_VERBOSE=1` narrow and show a run.

**Why:** found with it on 2026-12-22, none visible to the seccomp runs: the latest 5.10 (5.10.276) has a backported
modern io_uring, so it tests nothing old; on 5.10.130 a `MSG_WAITALL` recv came back short and a wall-clock sleep
blocked the thread ([[io-uring-kernel-capabilities]]). glibc's `backtrace` loads `libgcc_s` itself, so the initramfs
needs it and the host's `/etc/ld.so.cache` too, or a fault's backtrace stops at the first frame.

**How to apply:** pin a kernel by its point release, not the latest of a series: check what its ring reports
(`OLD_KERNEL_VERBOSE=1 OLD_KERNEL_TESTS='^test_gt_io$'` prints the `ring:` line). A test that prints before an assert
should unbuffer stdout, or the abort loses it. Locally, `/dev/kvm` on WSL may need `sudo chgrp kvm /dev/kvm`
([[x32-tested-in-debian-vm]]).
