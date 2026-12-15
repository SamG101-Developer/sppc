#include <sppc/sppc.h>
#include <assert.h>
#include <stdio.h>

// A submit the kernel refuses (async/io_uring.h, "_gt_io_wait"): the op
// fails with the refusal's error, and the submission queue is left as it was
// found. An entry left published there would go to the kernel with the next
// submit, and its completion would wake a task that had long moved on; it
// would also fill the queue after as many failures as the ring holds.
//
// io_uring_enter is refused with a seccomp filter whenever it submits, so the
// scheduler's own waits still go through. A filter cannot be taken off again,
// which is why this is a test of its own.

#if SPPC_ASYNC_IO_URING

#include <errno.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <stddef.h>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <unistd.h>

/// Refuse io_uring_enter with EBUSY when it would submit (its "to_submit",
/// the second argument, is not 0); allow everything else. No architecture
/// check: the filter only has to hold for this process's own syscalls.
static int refuse_submits(void) {
  // The low half of the 64-bit argument: at its start on a little-endian
  // machine, 4 bytes in on a big-endian one.
  const unsigned to_submit = (unsigned)offsetof(struct seccomp_data, args[1]) + (SPPC_ENDIAN_BIG ? 4u : 0u);
  struct sock_filter filter[] = {
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(struct seccomp_data, nr)),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_io_uring_enter, 0, 3),
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, to_submit),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, 0, 1, 0),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EBUSY),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
  };
  struct sock_fprog prog = {(unsigned short)(sizeof filter / sizeof *filter), filter};
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) { return -1; }
  return prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog);
}

/// Spawned and never run until the end: while it waits on the run queue,
/// another task could run, so the main task's I/O goes through the ring.
static void idle(void *env) {
  (void)env;
}

/// One ring write that the kernel refuses: it fails with EBUSY, and leaves
/// the submission queue and the count of tasks in flight as they were.
static void check_refused_write(const int fd) {
  const unsigned head = *_gt_R.io.sq_head;
  const unsigned tail = *_gt_R.io.sq_tail;
  ssize_t r = 0;
  errno = 0;
  assert(_gt_try_write(fd, "x", 1, &r) == 1); // taken by the ring, not declined
  assert(r == -1 && errno == EBUSY);
  assert(*_gt_R.io.sq_head == head && *_gt_R.io.sq_tail == tail);
  assert(_gt_R.inflight == 0);
}

int main(void) {
  assert(sppc_init() == 0);
  _gt_io_start(); // as the first spawn would
  if (!_gt_io_ready()) {
    printf("SKIPPED (no ring)\n");
    return 77;
  }
  if (refuse_submits() != 0) {
    printf("SKIPPED (no seccomp)\n");
    return 77;
  }

  int fds[2];
  assert(pipe(fds) == 0);
  int h;
  assert(sppc_async(&h, (sppc_closure){idle, NULL}) == 0);

  check_refused_write(fds[1]);
  // Past the ring's size: a refused entry left behind would have filled it.
  for (unsigned i = 0; i < 2 * _gt_R.io.sq_entries; ++i) { check_refused_write(fds[1]); }

  assert(sppc_await(h) == 0);
  close(fds[0]);
  close(fds[1]);
  printf("ok\n");
  return 0;
}

#else

int main(void) {
  printf("SKIPPED (no io_uring backend)\n");
  return 77;
}

#endif
