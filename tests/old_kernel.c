// Runs a program as it would run on an older kernel's io_uring, which a
// seccomp filter stands in for by refusing what that kernel lacks. The
// filter is kept across exec and needs no privilege.
//
//   old_kernel <4.18|5.5|5.10> <program> [args...]
//
//   4.18  no io_uring ("io_uring_setup" fails with ENOSYS; RHEL 8, or a
//         sandbox that has taken it away)
//   5.5   a ring with no IORING_REGISTER_PROBE (5.1 to 5.5)
//   5.10  a ring with no IORING_ENTER_EXT_ARG (5.6 to 5.10)
//
// The io_uring calls have one number on every architecture, so the filter
// does not check which one a call is made as.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <sppc/config.h>
#include <errno.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <linux/filter.h>
#include <linux/io_uring.h>
#include <linux/seccomp.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

#define LOAD_NR BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (unsigned)offsetof(struct seccomp_data, nr))
// The low half of a 64-bit argument: 4 bytes in on a big-endian machine.
#define LOAD_ARG(i) \
  BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (unsigned)offsetof(struct seccomp_data, args[i]) + (SPPC_ENDIAN_BIG ? 4u : 0u))
#define FAIL(err) BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (err))
#define ALLOW BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)

static struct sock_filter no_ring[] = {
  LOAD_NR, BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_io_uring_setup, 0, 1), FAIL(ENOSYS), ALLOW,
};
static struct sock_filter no_probe[] = {
  LOAD_NR, BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_io_uring_register, 0, 3),
  LOAD_ARG(1), BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, IORING_REGISTER_PROBE, 0, 1), FAIL(EINVAL), ALLOW,
};
static struct sock_filter no_ext_arg[] = {
  LOAD_NR, BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_io_uring_enter, 0, 3),
  LOAD_ARG(3), BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, IORING_ENTER_EXT_ARG, 0, 1), FAIL(EINVAL), ALLOW,
};

int main(const int argc, char **argv) {
  struct sock_fprog prog;
  long refused;
  int want;
  if (argc >= 3 && strcmp(argv[1], "4.18") == 0) {
    prog = (struct sock_fprog){sizeof no_ring / sizeof *no_ring, no_ring};
    want = ENOSYS;
  }
  else if (argc >= 3 && strcmp(argv[1], "5.5") == 0) {
    prog = (struct sock_fprog){sizeof no_probe / sizeof *no_probe, no_probe};
    want = EINVAL;
  }
  else if (argc >= 3 && strcmp(argv[1], "5.10") == 0) {
    prog = (struct sock_fprog){sizeof no_ext_arg / sizeof *no_ext_arg, no_ext_arg};
    want = EINVAL;
  }
  else {
    fprintf(stderr, "usage: old_kernel <4.18|5.5|5.10> <program> [args...]\n");
    return 2;
  }
  if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) != 0) {
    perror("old_kernel: seccomp");
    return 2;
  }

  // A filter that did not take would leave the call in place, and the run
  // would pass without testing the fallback. Each is made on no ring, which
  // the kernel would refuse otherwise with EBADF or EFAULT.
  if (strcmp(argv[1], "4.18") == 0) { refused = syscall(__NR_io_uring_setup, 1, NULL); }
  else if (strcmp(argv[1], "5.5") == 0) {
    refused = syscall(__NR_io_uring_register, -1, IORING_REGISTER_PROBE, NULL, 0);
  }
  else { refused = syscall(__NR_io_uring_enter, -1, 0, 0, IORING_ENTER_EXT_ARG, NULL, 0); }
  if (refused != -1 || errno != want) {
    fprintf(stderr, "old_kernel: the call %s lacks is still reachable\n", argv[1]);
    return 2;
  }

  execv(argv[2], argv + 2);
  perror("old_kernel: exec");
  return 2;
}
