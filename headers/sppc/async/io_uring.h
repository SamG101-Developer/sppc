#pragma once

/// The Linux i/o backend. Blocking calls made from a task are submitted to an
/// io_uring and the task parks until the completion arrives, so the rest of
/// the thread keeps running. Every operation also has a plain-syscall
/// fallback, taken when the ring is unavailable or full ("_gt_try_*"
/// returning 0).

#include <sppc/async/sched.h>
#include <fcntl.h>
#include <linux/io_uring.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

// ==================== RING ====================

/// Raw syscalls rather than liburing: the runtime needs
/// six opcodes and one queue, and taking a dependency for
/// that would put a library between the scheduler and the
/// only thing it blocks on.
#define GT_RING_ENTRIES 256u

/// Wrapper to enter the io_uring task and pull the result out through the
/// return int of the syscall.
_gnu_inline
int _gt_io_enter(
  const unsigned to_submit, const unsigned min_complete, const unsigned flags) {
  return (int)syscall(__NR_io_uring_enter, _gt_R.io.fd, to_submit, min_complete, flags, NULL, 0);
}

/// Setup the runtime's "ring" object with all data required
/// for a usable io_uring async implementation in the green
/// thread runtime.
_gnu_inline _gnu_cold
void _gt_io_setup(void) {
  struct io_uring_params params;
  memset(&params, 0, sizeof params);

  // A kernel without io_uring, or a sandbox that has taken it
  // away, is not an error: every i/o path falls back to the
  // blocking syscall it would have made anyway.
  const int fd = (int)syscall(__NR_io_uring_setup, GT_RING_ENTRIES, &params);
  if (fd < 0) {
    _gt_R.io.ok = 0;
    return;
  }

  // The "CQ" bytes are the completion ring, the "SQ" bytes are
  // the submission ring. These are used by the ring for normal
  // operations (after mmap).
  size_t sq_bytes = (size_t)params.sq_off.array + params.sq_entries * sizeof(unsigned);
  size_t cq_bytes = (size_t)params.cq_off.cqes + params.cq_entries * sizeof(struct io_uring_cqe);
  const bool single = (params.features & IORING_FEAT_SINGLE_MMAP) != 0;
  if (single) {
    if (cq_bytes > sq_bytes) { sq_bytes = cq_bytes; }
    cq_bytes = sq_bytes;
  }

  // Map the submission queue (SQ) ring: its head, tail, mask
  // and index array, shared with the kernel.
  void *const sq = mmap(
    NULL, sq_bytes, PROT_READ | PROT_WRITE,
    MAP_SHARED | MAP_POPULATE, fd, IORING_OFF_SQ_RING);
  if (sq == MAP_FAILED) {
    close(fd);
    _gt_R.io.ok = 0;
    return;
  }

  // Where the kernel has IORING_FEAT_SINGLE_MMAP, the completion
  // queue (CQ) ring lives in the same mapping as the SQ ring;
  // otherwise it is mapped on its own.
  void *cq = sq;
  if (!single) {
    cq = mmap(
      NULL, cq_bytes, PROT_READ | PROT_WRITE,
      MAP_SHARED | MAP_POPULATE, fd, IORING_OFF_CQ_RING);
    if (cq == MAP_FAILED) {
      munmap(sq, sq_bytes);
      close(fd);
      _gt_R.io.ok = 0;
      return;
    }
  }

  // Finally, the submission queue entries (SQEs) themselves, one
  // "io_uring_sqe" per slot of the SQ, in a mapping of their own.
  const size_t sqe_bytes = params.sq_entries * sizeof(struct io_uring_sqe);
  void *const sqes = mmap(
    NULL, sqe_bytes, PROT_READ | PROT_WRITE,
    MAP_SHARED | MAP_POPULATE, fd, IORING_OFF_SQES);
  if (sqes == MAP_FAILED) {
    if (!single) { munmap(cq, cq_bytes); }
    munmap(sq, sq_bytes);
    close(fd);
    _gt_R.io.ok = 0;
    return;
  }

  // Set up the entire ring, with all the SQ/CQ/SQE data, and
  // offsets for the pointers, ie pointing to sections within
  // the SQ/CQ data.
  _gt_R.io.fd = fd;
  _gt_R.io.sq_mmap = sq;
  _gt_R.io.cq_mmap = single ? NULL : cq;
  _gt_R.io.sq_bytes = sq_bytes;
  _gt_R.io.cq_bytes = cq_bytes;
  _gt_R.io.sqe_bytes = sqe_bytes;
  _gt_R.io.sq_entries = params.sq_entries;
  _gt_R.io.sqes = (struct io_uring_sqe*)sqes;
  _gt_R.io.sq_head = (unsigned*)((char*)sq + params.sq_off.head);
  _gt_R.io.sq_tail = (unsigned*)((char*)sq + params.sq_off.tail);
  _gt_R.io.sq_mask = (unsigned*)((char*)sq + params.sq_off.ring_mask);
  _gt_R.io.sq_array = (unsigned*)((char*)sq + params.sq_off.array);
  _gt_R.io.cq_head = (unsigned*)((char*)cq + params.cq_off.head);
  _gt_R.io.cq_tail = (unsigned*)((char*)cq + params.cq_off.tail);
  _gt_R.io.cq_mask = (unsigned*)((char*)cq + params.cq_off.ring_mask);
  _gt_R.io.cqes = (struct io_uring_cqe*)((char*)cq + params.cq_off.cqes);
  _gt_R.inflight = 0;
  _gt_R.io.ok = 1;
}

/// Tear down the green thread environment, unmapping the
/// SQ/CQ memory for the runtime, and cleaning up the io_uring
/// metadata too.
_gnu_inline _gnu_cold
void _gt_io_teardown(void) {
  if (!_gt_R.io.ok) { return; }
  munmap(_gt_R.io.sqes, _gt_R.io.sqe_bytes);
  if (_gt_R.io.cq_mmap) { munmap(_gt_R.io.cq_mmap, _gt_R.io.cq_bytes); }
  munmap(_gt_R.io.sq_mmap, _gt_R.io.sq_bytes);
  close(_gt_R.io.fd);
  memset(&_gt_R.io, 0, sizeof _gt_R.io);
  _gt_R.inflight = 0;
}

/// Claim a submission slot: the entry at the tail, cleared for
/// the caller to fill. The tail is not moved here: the entry is
/// published by "_gt_io_wait" once it is filled, so the kernel
/// (an SQPOLL thread included) never sees a half-written one.
/// The runtime is single-threaded and every claim goes straight
/// to "_gt_io_wait", so nothing else claims the slot meanwhile.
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

/// Collect finished operations and make their tasks runnable again. With
/// "block" set this waits for at least one, which is what the scheduler does
/// when there is nothing else to run.
_gnu_inline _gnu_hot
void _gt_io_poll(const int block) {
  // If the io is running in the runtime, and the inflight task count is 0, then
  // there's no work to do, so return. If blocking, use a syscall to pull the
  // result out.
  if (!_gt_R.io.ok || _gt_R.inflight == 0) { return; }
  if (block) { _gt_io_enter(0, 1, IORING_ENTER_GETEVENTS); }

  // Get the head and tail of the completion queue. Atomically load the tail,
  // because it might get written to during a read.
  unsigned head = *_gt_R.io.cq_head;
  const unsigned tail = __atomic_load_n(_gt_R.io.cq_tail, __ATOMIC_ACQUIRE);

  // Iterate until the head index has shifted to match the tail (the tail from
  // when we started polling).
  while (head != tail) {

    // Get the completion queue entry using the head and mask technique to
    // create an index. Get the "user data" and cast back into a task.
    struct io_uring_cqe *const cqe = &_gt_R.io.cqes[head & *_gt_R.io.cq_mask];
    gt_task *const t = (gt_task*)(uintptr_t)cqe->user_data;
    if (t != NULL) {
      // Move the result into the task's result field, and push the task into
      // runtime queue.
      t->io_res = cqe->res;
      _gt_rq_push(t);
    }

    // There is now one less inflight task, so reduce that on the runtime, and
    // increment the head towards teh tail.
    _gt_R.inflight--;
    ++head;
  }

  // Atomically store the new head value into the completion queue head value in
  // the runtime.
  __atomic_store_n(_gt_R.io.cq_head, head, __ATOMIC_RELEASE);
}

/// Wait on the ring for at least one completion, no later than an
/// absolute deadline on "clock". The timeout rides in the extended
/// argument, which is relative and measured on the monotonic clock -
/// close enough for a deadline read on another, since the caller
/// checks the deadline again.
_gnu_inline _gnu_nonnull(2)
void _gt_io_poll_until(const clockid_t clock, struct timespec const *deadline) {
  const struct timespec left = _gt_remaining(clock, deadline);
  struct __kernel_timespec ts = {left.tv_sec, left.tv_nsec};
  struct io_uring_getevents_arg arg;
  memset(&arg, 0, sizeof arg);
  arg.ts = (uint64_t)(uintptr_t)&ts;
  syscall(__NR_io_uring_enter, _gt_R.io.fd, 0, 1, IORING_ENTER_GETEVENTS | IORING_ENTER_EXT_ARG, &arg, sizeof arg);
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
  _gt_R.inflight++;

  // Publish the entry, now whole: the release store orders
  // every write to it before the new tail the kernel reads.
  const unsigned tail = *_gt_R.io.sq_tail;
  __atomic_store_n(_gt_R.io.sq_tail, tail + 1, __ATOMIC_RELEASE);

  // With nothing runnable, the scheduler's next step is to wait on the ring
  // ("_gt_pick"), so the submit waits for a completion itself: one enter, not
  // a submit then a wait. The completion is in the queue when "_gt_pick"
  // looks, so it enters nothing more. A failed wait after a good submit
  // still reports the submit (the kernel gives the count submitted).
  const bool idle = _gt_R.rq_head == NULL;
  if (_sppc_unlikely(_gt_io_enter(1, idle ? 1u : 0u, idle ? IORING_ENTER_GETEVENTS : 0u) < 0)) {
    // Not submitted: take the entry back while the kernel has
    // not consumed it, or the next submit would send it, and
    // its completion would wake this task long after it has
    // moved on with the error.
    const int err = errno;
    if (__atomic_load_n(_gt_R.io.sq_head, __ATOMIC_ACQUIRE) == tail) {
      __atomic_store_n(_gt_R.io.sq_tail, tail, __ATOMIC_RELEASE);
    }
    _gt_R.inflight--;
    return -err;
  }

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

#define _gt_io_begin(sqe_var)                  \
  if (!_gt_io_worth_it()) { return 0; }        \
  struct io_uring_sqe *const sqe_var = _gt_sqe();              \
  if (sqe_var == NULL) { return 0; }

/// Whether a call on "fd" must not wait. A ring op waits for readiness even
/// on an O_NONBLOCK fd (only the plain syscall reports EAGAIN), so such an fd
/// takes the fallback: it returns at once, so the thread never blocks on it.
_gnu_inline
bool _gt_fd_nonblocking(const int fd) {
  const int fl = fcntl(fd, F_GETFL);
  return fl >= 0 && (fl & O_NONBLOCK) != 0;
}

/// "_gt_io_begin" for an op on an fd, which declines non-blocking fds.
#define _gt_io_begin_fd(sqe_var, fd)           \
  if (!_gt_io_worth_it() || _gt_fd_nonblocking(fd)) { return 0; } \
  struct io_uring_sqe *const sqe_var = _gt_sqe();              \
  if (sqe_var == NULL) { return 0; }

/// One read, write, recv or send ("op") of "n" bytes at "buf" on "fd". A
/// read or write keeps using the file's own offset; a recv or send takes
/// "flags", and with MSG_DONTWAIT is declined, as only the plain call gives
/// its EAGAIN.
_gnu_inline _gnu_hot _gnu_nonnull(6)
int _gt_try_rw(const uint8_t op, const int fd, void const *buf, const size_t n, const int flags, ssize_t *res) {
  const bool socket = op == IORING_OP_RECV || op == IORING_OP_SEND;
  if (socket && (flags & MSG_DONTWAIT) != 0) { return 0; }
  _gt_io_begin_fd(sqe, fd)
  sqe->opcode = op;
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

_gnu_inline _gnu_hot _gnu_nonnull(5)
int _gt_try_recv(const int fd, void *buf, const size_t n, const int flags, ssize_t *res) {
  return _gt_try_rw(IORING_OP_RECV, fd, buf, n, flags, res);
}

_gnu_inline _gnu_hot _gnu_nonnull(5)
int _gt_try_send(const int fd, void const *buf, const size_t n, const int flags, ssize_t *res) {
  return _gt_try_rw(IORING_OP_SEND, fd, buf, n, flags, res);
}

_gnu_inline _gnu_hot _gnu_nonnull(4)
int _gt_try_accept(const int fd, struct sockaddr *addr, socklen_t *addrlen, int *res) {
  _gt_io_begin_fd(sqe, fd)
  sqe->opcode = IORING_OP_ACCEPT;
  sqe->fd = fd;
  sqe->addr = (uint64_t)(uintptr_t)addr;
  sqe->off = (uint64_t)(uintptr_t)addrlen;
  sqe->accept_flags = SOCK_CLOEXEC;
  _gt_io_finish(res, _gt_io_wait(sqe));
}

_gnu_inline _gnu_hot _gnu_nonnull(2, 4)
int _gt_try_connect(const int fd, struct sockaddr const *addr, const socklen_t addrlen, int *res) {
  _gt_io_begin_fd(sqe, fd)
  sqe->opcode = IORING_OP_CONNECT;
  sqe->fd = fd;
  sqe->addr = (uint64_t)(uintptr_t)addr;
  sqe->off = (uint64_t)addrlen;
  _gt_io_finish(res, _gt_io_wait(sqe));
}

_gnu_inline _gnu_nonnull(2)
int _gt_try_fsync(const int fd, int *res) {
  _gt_io_begin(sqe)
  sqe->opcode = IORING_OP_FSYNC;
  sqe->fd = fd;
  _gt_io_finish(res, _gt_io_wait(sqe));
}

/// Sleeping is the one case where the plain call is NOT
/// the right fallback on a task: it would stop every other
/// task for the duration. An absolute deadline and the clock
/// it is read from carry over as timeout flags. A clock the
/// ring cannot time against falls back to the plain call -
/// checked before taking a submission entry, which could not
/// be handed back. A timeout expiring normally reports -ETIME,
/// which is success here.
_gnu_inline _gnu_nonnull(3, 4)
int _gt_try_sleep(const clockid_t clock, const int flags, struct timespec const *duration, int *res) {
  if (clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME && clock != CLOCK_BOOTTIME) { return 0; }
  _gt_io_begin(sqe)
  gt_task *const self = _gt_R.current;
  self->io.ts.tv_sec = duration->tv_sec;
  self->io.ts.tv_nsec = duration->tv_nsec;

  sqe->opcode = IORING_OP_TIMEOUT;
  sqe->addr = (uint64_t)(uintptr_t)&self->io.ts;
  sqe->len = 1;
  sqe->off = 0;
  sqe->timeout_flags =
    ((flags & TIMER_ABSTIME) ? IORING_TIMEOUT_ABS : 0u) |
    (clock == CLOCK_REALTIME ? IORING_TIMEOUT_REALTIME : clock == CLOCK_BOOTTIME ? IORING_TIMEOUT_BOOTTIME : 0u);

  const int32_t r = _gt_io_wait(sqe);
  if (r == -ETIME || r == 0) {
    *res = 0;
    return 1;
  }
  _gt_io_finish(res, r);
}
