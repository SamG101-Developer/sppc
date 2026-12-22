#pragma once

/// The Linux i/o backend. Blocking calls made from a task are submitted to an
/// io_uring and the task parks until the completion arrives, so the rest of
/// the thread keeps running. Every operation also has a plain-syscall
/// fallback, taken when the ring is unavailable, full, or lacks what the
/// operation needs ("_gt_try_*" returning 0).

#include <sppc/async/sched.h>
#include <fcntl.h>
#include <linux/io_uring.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

// ==================== RING ====================

/// Raw syscalls rather than liburing: the runtime needs
/// eight opcodes and one queue, and taking a dependency for
/// that would put a library between the scheduler and the
/// only thing it blocks on.
#define GT_RING_ENTRIES 256u

/// Enter the ring: submit "to_submit" entries and wait for "min_complete"
/// completions. -1 with errno on failure.
_gnu_inline
int _gt_io_enter(
  const unsigned to_submit, const unsigned min_complete, const unsigned flags) {
  return (int)syscall(__NR_io_uring_enter, _gt_R.io.fd, to_submit, min_complete, flags, NULL, 0);
}

/// Wait for "min_complete" completions, for no longer than "ts" (relative, on
/// the monotonic clock). Needs "ext_arg"; without it this fails with EINVAL.
_gnu_inline _gnu_nonnull(2)
int _gt_io_enter_timed(const unsigned min_complete, struct __kernel_timespec *ts) {
  struct io_uring_getevents_arg arg;
  memset(&arg, 0, sizeof arg);
  arg.ts = (uint64_t)(uintptr_t)ts;
  return (int)syscall(__NR_io_uring_enter, _gt_R.io.fd, 0, min_complete,
    IORING_ENTER_GETEVENTS | IORING_ENTER_EXT_ARG, &arg, sizeof arg);
}

/// Whether the kernel has opcode "op" ("_gt_io_probe").
_gnu_inline _gnu_hot
bool _gt_io_has(const uint8_t op) {
  return op < 64 && ((_gt_R.io.ops >> op) & 1u) != 0;
}

/// Unmap and close whatever of the ring has been set up, and mark it gone.
_gnu_inline _gnu_cold
void _gt_io_release(void) {
  if (_gt_R.io.sqes) { munmap(_gt_R.io.sqes, _gt_R.io.sqe_bytes); }
  if (_gt_R.io.cq_mmap) { munmap(_gt_R.io.cq_mmap, _gt_R.io.cq_bytes); }
  if (_gt_R.io.sq_mmap) { munmap(_gt_R.io.sq_mmap, _gt_R.io.sq_bytes); }
  close(_gt_R.io.fd);
  memset(&_gt_R.io, 0, sizeof _gt_R.io);
  _gt_R.inflight = 0;
}

/// Map one of the ring's regions, NULL if it cannot be.
_gnu_inline _gnu_cold
void* _gt_io_map(const size_t bytes, const off_t offset) {
  void *const p = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, _gt_R.io.fd, offset);
  return p == MAP_FAILED ? NULL : p;
}

/// Read the opcodes the kernel has into "ops". False if it cannot say: the
/// probe is 5.6, as are the plain read, write, recv and send opcodes, so a
/// kernel without it (5.1 to 5.5) has a ring that every call would decline.
_gnu_inline _gnu_cold
bool _gt_io_probe(void) {
  // The kernel refuses a probe that is not zeroed.
  enum { ops_max = 64 };
  _Alignas(struct io_uring_probe)
  unsigned char buf[sizeof(struct io_uring_probe) + ops_max * sizeof(struct io_uring_probe_op)];
  memset(buf, 0, sizeof buf);
  struct io_uring_probe *const probe = (struct io_uring_probe*)(void*)buf;
  if (syscall(__NR_io_uring_register, _gt_R.io.fd, IORING_REGISTER_PROBE, probe, ops_max) < 0) { return false; }
  for (unsigned i = 0; i < probe->ops_len && i < ops_max; ++i) {
    if (probe->ops[i].flags & IO_URING_OP_SUPPORTED) { _gt_R.io.ops |= (uint64_t)1 << probe->ops[i].op; }
  }
  return true;
}

/// Claim a submission slot: the entry at the tail, cleared for
/// the caller to fill. The tail is not moved here: the entry is
/// published by "_gt_io_submit" once it is filled, so the kernel
/// (an SQPOLL thread included) never sees a half-written one.
/// The runtime is single-threaded and every claim goes straight
/// to a submit, so nothing else claims the slot meanwhile.
_gnu_inline _gnu_hot
struct io_uring_sqe* _gt_sqe(void) {
  // The queue is full when the kernel has not yet consumed as
  // many entries as it holds: then there is no slot to claim.
  const unsigned tail = *_gt_R.io.sq_tail;
  const unsigned head = __atomic_load_n(_gt_R.io.sq_head, __ATOMIC_ACQUIRE);
  if (_sppc_unlikely(tail - head >= _gt_R.io.sq_entries)) { return NULL; }

  // The slot the tail points at: its entry is cleared for the
  // caller to fill, and the SQ's index array names it (always
  // the same index, as entries are used in order).
  const unsigned idx = tail & *_gt_R.io.sq_mask;
  struct io_uring_sqe *const sqe = &_gt_R.io.sqes[idx];
  memset(sqe, 0, sizeof *sqe);
  _gt_R.io.sq_array[idx] = idx;
  return sqe;
}

/// Publish the entry "_gt_sqe" claimed, now whole, and submit it, waiting for
/// "min_complete" completions in the same enter. 0, or -errno if the kernel
/// refused the submit: then the entry is taken back while the kernel has not
/// consumed it, or the next submit would send it, and its completion would
/// wake a task long after it moved on. A failed wait after a good submit
/// still counts as submitted (the kernel returns the count submitted).
_gnu_inline _gnu_hot
int _gt_io_submit(const unsigned min_complete) {
  // The release store orders every write to the entry before
  // the new tail the kernel reads.
  const unsigned tail = *_gt_R.io.sq_tail;
  __atomic_store_n(_gt_R.io.sq_tail, tail + 1, __ATOMIC_RELEASE);
  if (_sppc_likely(_gt_io_enter(1, min_complete, min_complete ? IORING_ENTER_GETEVENTS : 0u) >= 0)) { return 0; }
  const int err = errno;
  if (__atomic_load_n(_gt_R.io.sq_head, __ATOMIC_ACQUIRE) == tail) {
    __atomic_store_n(_gt_R.io.sq_tail, tail, __ATOMIC_RELEASE);
  }
  return -err;
}

/// Submit a claimed entry before any task uses the ring and take its result
/// off the completion queue, which is otherwise empty. 1 if the kernel could
/// not be asked.
_gnu_inline _gnu_cold
int32_t _gt_io_sync(void) {
  if (_gt_io_submit(1) != 0) { return 1; }
  const unsigned head = *_gt_R.io.cq_head;
  if (head == __atomic_load_n(_gt_R.io.cq_tail, __ATOMIC_ACQUIRE)) { return 1; }
  const int32_t res = _gt_R.io.cqes[head & *_gt_R.io.cq_mask].res;
  __atomic_store_n(_gt_R.io.cq_head, head + 1, __ATOMIC_RELEASE);
  return res;
}

/// Whether timeouts take IORING_TIMEOUT_REALTIME and _BOOTTIME (5.15): a
/// deadline already passed on the wall clock times out at once if so, and is
/// refused with EINVAL if not.
_gnu_inline _gnu_cold
bool _gt_io_has_timeout_clocks(void) {
  struct io_uring_sqe *const sqe = _gt_sqe();
  struct __kernel_timespec ts = {0, 0};
  sqe->opcode = IORING_OP_TIMEOUT;
  sqe->addr = (uint64_t)(uintptr_t)&ts;
  sqe->len = 1;
  sqe->timeout_flags = IORING_TIMEOUT_ABS | IORING_TIMEOUT_REALTIME;
  return _gt_io_sync() == -ETIME;
}

/// Set up the thread's ring, and find out what it has. A kernel without
/// io_uring, or a sandbox that has taken it away, leaves "ok" 0: every
/// i/o path falls back to the blocking syscall it would have made anyway.
_gnu_inline _gnu_cold
void _gt_io_setup(void) {
  struct io_uring_params params;
  memset(&params, 0, sizeof params);
  memset(&_gt_R.io, 0, sizeof _gt_R.io);
  const int fd = (int)syscall(__NR_io_uring_setup, GT_RING_ENTRIES, &params);
  if (fd < 0) { return; }
  _gt_R.io.fd = fd;

  // The submission ring (head, tail, mask and index array) and the
  // completion ring, which share one mapping where the kernel has
  // IORING_FEAT_SINGLE_MMAP, then the submission entries themselves.
  size_t sq_bytes = (size_t)params.sq_off.array + params.sq_entries * sizeof(unsigned);
  size_t cq_bytes = (size_t)params.cq_off.cqes + params.cq_entries * sizeof(struct io_uring_cqe);
  const bool single = (params.features & IORING_FEAT_SINGLE_MMAP) != 0;
  if (single) {
    if (cq_bytes > sq_bytes) { sq_bytes = cq_bytes; }
    cq_bytes = sq_bytes;
  }
  _gt_R.io.sq_bytes = sq_bytes;
  _gt_R.io.cq_bytes = cq_bytes;
  _gt_R.io.sqe_bytes = params.sq_entries * sizeof(struct io_uring_sqe);
  _gt_R.io.sq_mmap = _gt_io_map(sq_bytes, IORING_OFF_SQ_RING);
  _gt_R.io.cq_mmap = single ? NULL : _gt_io_map(cq_bytes, IORING_OFF_CQ_RING);
  _gt_R.io.sqes = (struct io_uring_sqe*)_gt_io_map(_gt_R.io.sqe_bytes, IORING_OFF_SQES);
  char *const sq = (char*)_gt_R.io.sq_mmap;
  char *const cq = single ? sq : (char*)_gt_R.io.cq_mmap;
  if (sq == NULL || cq == NULL || _gt_R.io.sqes == NULL || !_gt_io_probe()) {
    _gt_io_release();
    return;
  }

  _gt_R.io.sq_entries = params.sq_entries;
  _gt_R.io.sq_head = (unsigned*)(sq + params.sq_off.head);
  _gt_R.io.sq_tail = (unsigned*)(sq + params.sq_off.tail);
  _gt_R.io.sq_mask = (unsigned*)(sq + params.sq_off.ring_mask);
  _gt_R.io.sq_array = (unsigned*)(sq + params.sq_off.array);
  _gt_R.io.cq_head = (unsigned*)(cq + params.cq_off.head);
  _gt_R.io.cq_tail = (unsigned*)(cq + params.cq_off.tail);
  _gt_R.io.cq_mask = (unsigned*)(cq + params.cq_off.ring_mask);
  _gt_R.io.cqes = (struct io_uring_cqe*)(cq + params.cq_off.cqes);
  _gt_R.inflight = 0;

  // Asked of the kernel rather than read off its version or feature bits,
  // which a backport or a sandbox can make wrong.
  struct __kernel_timespec now = {0, 0};
  _gt_R.io.ext_arg = _gt_io_enter_timed(0, &now) >= 0;
  _gt_R.io.timeout_clocks = _gt_io_has(IORING_OP_TIMEOUT) && _gt_io_has_timeout_clocks();
  _gt_R.io.ok = 1;
}

/// Tear down the thread's ring, if it has one.
_gnu_inline _gnu_cold
void _gt_io_teardown(void) {
  if (_gt_R.io.ok) { _gt_io_release(); }
}

/// Collect finished operations and make their tasks runnable again. With
/// "block" set this waits for at least one, which is what the scheduler does
/// when there is nothing else to run. A completion with no task is the
/// runtime's own timeout ("_gt_io_poll_until").
_gnu_inline _gnu_hot
void _gt_io_poll(const int block) {
  if (!_gt_R.io.ok || _gt_R.inflight == 0) { return; }
  if (block) { _gt_io_enter(0, 1, IORING_ENTER_GETEVENTS); }

  // The kernel moves the tail as completions arrive; those up to
  // the tail read here are taken, the rest wait for the next poll.
  unsigned head = *_gt_R.io.cq_head;
  const unsigned tail = __atomic_load_n(_gt_R.io.cq_tail, __ATOMIC_ACQUIRE);
  for (; head != tail; ++head) {
    struct io_uring_cqe *const cqe = &_gt_R.io.cqes[head & *_gt_R.io.cq_mask];
    gt_task *const t = (gt_task*)(uintptr_t)cqe->user_data;
    if (t != NULL) {
      t->io_res = cqe->res;
      _gt_rq_push(t);
    }
    _gt_R.inflight--;
  }
  __atomic_store_n(_gt_R.io.cq_head, head, __ATOMIC_RELEASE);
}

/// Wait on the ring for at least one completion, no later than an absolute
/// deadline on "clock". The wait is timed relative, on the monotonic clock -
/// close enough for a deadline read on another, since the caller checks the
/// deadline again.
_gnu_inline _gnu_nonnull(2)
void _gt_io_poll_until(const clockid_t clock, struct timespec const *deadline) {
  const struct timespec left = _gt_remaining(clock, deadline);
  struct __kernel_timespec ts = {left.tv_sec, left.tv_nsec};
  if (_gt_R.io.ext_arg) {
    _gt_io_enter_timed(1, &ts);
    _gt_io_poll(0);
    return;
  }

  // Before 5.11 the wait takes no timeout, so it waits on a timeout entry
  // that counts one completion: it ends at the deadline or with the first
  // other completion, so it never outlives the wait. The kernel copies "ts"
  // at the submit. With the queue full, a completion is the next thing to
  // come anyway.
  struct io_uring_sqe *const sqe = _gt_sqe();
  if (sqe == NULL) {
    _gt_io_poll(1);
    return;
  }
  sqe->opcode = IORING_OP_TIMEOUT;
  sqe->addr = (uint64_t)(uintptr_t)&ts;
  sqe->len = 1;
  sqe->off = 1;
  if (_gt_io_submit(1) == 0) { _gt_R.inflight++; }
  _gt_io_poll(0);
}

// ==================== I/O OPERATIONS ====================

_gnu_inline _gnu_hot
int _gt_io_ready(void) {
  return _gt_live() && _gt_R.io.ok;
}

/// Submit the entry the current task is waiting on (the one
/// "_gt_sqe" claimed, at the tail), and suspend until it
/// completes. The task pointer is the completion's user data,
/// which is safe because a parked task cannot be retired: its
/// slot is only handed back by an await, and an await cannot
/// run while the task is blocked here.
_gnu_inline _gnu_hot _gnu_nonnull(1)
int32_t _gt_io_wait(struct io_uring_sqe *sqe) {
  gt_task *const self = _gt_R.current;
  sqe->user_data = (uint64_t)(uintptr_t)self;

  // With nothing runnable, the scheduler's next step is to wait on the ring
  // ("_gt_pick"), so the submit waits for a completion itself: one enter, not
  // a submit then a wait. The completion is in the queue when "_gt_pick"
  // looks, so it enters nothing more.
  const int err = _gt_io_submit(_gt_R.rq_head == NULL ? 1u : 0u);
  if (_sppc_unlikely(err != 0)) { return err; }
  _gt_R.inflight++;
  _gt_block(GT_STATE_WAITING);
  return self->io_res;
}

/// Turn a completion result into what the syscall it stands
/// in for would have returned: io_uring reports failure as
/// a negative errno rather than through errno itself.
#define _gt_io_finish(res_out, r)              \
  do {                                         \
    const int32_t r_ = (r);                    \
    if (r_ < 0) { errno = -r_; *(res_out) = -1; }  \
    else { *(res_out) = r_; }                  \
    return 1;                                  \
  } while (0)

/// Whether a call should go through the ring: only when another task could
/// run while it waits (one runnable, or one waiting on the ring that may
/// become so). Otherwise the ring would cost a submit, a wait and a switch
/// back for what the plain syscall does in one, and a write to a tty or a
/// pipe would go through an io-wq worker thread besides.
_gnu_inline _gnu_hot
bool _gt_io_worth_it(void) {
  return _gt_io_ready() && _gt_others_could_run();
}

/// Whether a call on "fd" must not wait. A ring op waits for readiness even
/// on an O_NONBLOCK fd (only the plain syscall reports EAGAIN), so such an fd
/// takes the fallback: it returns at once, so the thread never blocks on it.
_gnu_inline
bool _gt_fd_nonblocking(const int fd) {
  const int fl = fcntl(fd, F_GETFL);
  return fl >= 0 && (fl & O_NONBLOCK) != 0;
}

/// Claim an entry for opcode "op" in "sqe_var", or decline the call (return
/// 0, so the caller makes the plain syscall): when it is not worth the ring,
/// the kernel lacks the opcode, "declined" holds (checked last: it may make a
/// syscall of its own), or the queue is full.
#define _gt_io_begin(sqe_var, op, declined)                                \
  if (!_gt_io_worth_it() || !_gt_io_has(op) || (declined)) { return 0; }  \
  struct io_uring_sqe *const sqe_var = _gt_sqe();                         \
  if (sqe_var == NULL) { return 0; }                                      \
  sqe_var->opcode = (op);

/// One read, write, recv or send ("op") of "n" bytes at "buf" on "fd". A
/// read or write keeps using the file's own offset; a recv or send takes
/// "flags", and with MSG_DONTWAIT is declined, as only the plain call gives
/// its EAGAIN.
_gnu_inline _gnu_hot _gnu_nonnull(6)
int _gt_try_rw(const uint8_t op, const int fd, void const *buf, const size_t n, const int flags, ssize_t *res) {
  const bool socket = op == IORING_OP_RECV || op == IORING_OP_SEND;
  _gt_io_begin(sqe, op, (socket && (flags & MSG_DONTWAIT) != 0) || _gt_fd_nonblocking(fd))
  sqe->fd = fd;
  sqe->addr = (uint64_t)(uintptr_t)buf;
  sqe->len = (unsigned)n;
  if (socket) { sqe->msg_flags = (unsigned)flags; }
  else { sqe->off = (uint64_t)-1; }
  _gt_io_finish(res, _gt_io_wait(sqe));
}

_gnu_inline _gnu_hot _gnu_nonnull(4)
int _gt_try_read(const int fd, void *buf, const size_t n, ssize_t *res) {
  return _gt_try_rw(IORING_OP_READ, fd, buf, n, 0, res);
}

_gnu_inline _gnu_hot _gnu_nonnull(4)
int _gt_try_write(const int fd, void const *buf, const size_t n, ssize_t *res) {
  return _gt_try_rw(IORING_OP_WRITE, fd, buf, n, 0, res);
}

/// A recv. An older ring gives a MSG_WAITALL receive back with what has
/// arrived rather than waiting for all of it (5.10.130 does), and the kernel
/// cannot be asked whether it waits, so the rest is waited for here, as the
/// plain call would: until all "n" bytes, the end of the stream, or an error,
/// which then ends it with what has arrived. A piece the ring declines is the
/// plain call's.
_gnu_inline _gnu_hot _gnu_nonnull(5)
int _gt_try_recv(const int fd, void *buf, const size_t n, const int flags, ssize_t *res) {
  if (!_gt_try_rw(IORING_OP_RECV, fd, buf, n, flags, res)) { return 0; }
  if ((flags & MSG_WAITALL) == 0 || *res <= 0) { return 1; }
  size_t got = (size_t)*res;
  while (got < n) {
    char *const rest = (char*)buf + got;
    ssize_t more;
    if (!_gt_try_rw(IORING_OP_RECV, fd, rest, n - got, flags, &more)) { more = recv(fd, rest, n - got, flags); }
    if (more <= 0) { break; }
    got += (size_t)more;
  }
  *res = (ssize_t)got;
  return 1;
}

_gnu_inline _gnu_hot _gnu_nonnull(5)
int _gt_try_send(const int fd, void const *buf, const size_t n, const int flags, ssize_t *res) {
  return _gt_try_rw(IORING_OP_SEND, fd, buf, n, flags, res);
}

_gnu_inline _gnu_hot _gnu_nonnull(4)
int _gt_try_accept(const int fd, struct sockaddr *addr, socklen_t *addrlen, int *res) {
  _gt_io_begin(sqe, IORING_OP_ACCEPT, _gt_fd_nonblocking(fd))
  sqe->fd = fd;
  sqe->addr = (uint64_t)(uintptr_t)addr;
  sqe->off = (uint64_t)(uintptr_t)addrlen;
  sqe->accept_flags = SOCK_CLOEXEC;
  _gt_io_finish(res, _gt_io_wait(sqe));
}

_gnu_inline _gnu_hot _gnu_nonnull(2, 4)
int _gt_try_connect(const int fd, struct sockaddr const *addr, const socklen_t addrlen, int *res) {
  _gt_io_begin(sqe, IORING_OP_CONNECT, _gt_fd_nonblocking(fd))
  sqe->fd = fd;
  sqe->addr = (uint64_t)(uintptr_t)addr;
  sqe->off = (uint64_t)addrlen;
  _gt_io_finish(res, _gt_io_wait(sqe));
}

_gnu_inline _gnu_nonnull(2)
int _gt_try_fsync(const int fd, int *res) {
  _gt_io_begin(sqe, IORING_OP_FSYNC, false)
  sqe->fd = fd;
  _gt_io_finish(res, _gt_io_wait(sqe));
}

/// Sleeping is the one case where the plain call is NOT the right fallback
/// on a task: it would stop every other task for the duration. An absolute
/// deadline and the clock it is read from carry over as timeout flags. A
/// clock the ring cannot time against falls back to the plain call: one it
/// has no flag for, or the wall and boot clocks before 5.15 ("timeout_clocks").
/// A timeout expiring normally reports -ETIME, which is success here.
_gnu_inline _gnu_nonnull(3, 4)
int _gt_try_sleep(const clockid_t clock, const int flags, struct timespec const *duration, int *res) {
  const bool clock_flag = clock == CLOCK_REALTIME || clock == CLOCK_BOOTTIME;
  _gt_io_begin(sqe, IORING_OP_TIMEOUT, clock != CLOCK_MONOTONIC && !(clock_flag && _gt_R.io.timeout_clocks))
  gt_task *const self = _gt_R.current;
  self->io.ts.tv_sec = duration->tv_sec;
  self->io.ts.tv_nsec = duration->tv_nsec;
  sqe->addr = (uint64_t)(uintptr_t)&self->io.ts;
  sqe->len = 1;
  sqe->timeout_flags =
    ((flags & TIMER_ABSTIME) ? IORING_TIMEOUT_ABS : 0u) |
    (clock == CLOCK_REALTIME ? IORING_TIMEOUT_REALTIME : clock == CLOCK_BOOTTIME ? IORING_TIMEOUT_BOOTTIME : 0u);
  const int32_t r = _gt_io_wait(sqe);
  _gt_io_finish(res, r == -ETIME ? 0 : r);
}
