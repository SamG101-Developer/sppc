#pragma once

/// The Windows i/o backend: an i/o completion port per thread, the same
/// completion model as Linux's io_uring. A task starts an operation with an
/// OVERLAPPED of its own, the task parks, and the scheduler's poll takes
/// finished operations off the port ("GetQueuedCompletionStatusEx") and
/// makes their tasks runnable again; the task then reads its result with
/// "WSAGetOverlappedResult" as the call it stands in for would have given it.
///
/// What goes through the port is platform/windows.h's sockets: their
/// overlapped calls are here (SOCKETS), as Linux's are in io_uring.h, over
/// the port, a handle tied to it ("_gt_iocp_attach"), the running task's
/// OVERLAPPED ("_gt_iocp_overlapped") and the wait ("_gt_iocp_wait"). A handle
/// is tied to one port for good, so a socket
/// goes through the port of the thread that first waits on it, and any
/// other thread's calls on it block that thread, as without a backend.
///
/// Sleeps wait on the port too: the earliest deadline sets a high-resolution
/// waitable timer, whose expiry ntdll's wait completion packets post to the
/// port, so a 2 ms sleep is not rounded up to the 15.6 ms scheduler tick a
/// port's own timeout counts in. Without those (Windows before 8) the
/// timeout is the port's.

#include <sppc/async/sched.h>

/// The completion key of the sleep timer's packet; an operation's is 0.
#define _GT_IOCP_TIMER_KEY ((ULONG_PTR)1)

/// Completions taken off the port per call.
#define _GT_IOCP_BATCH 64

/// "Do not wait" and "no deadline", for "_gt_iocp_poll".
#define _GT_IOCP_NOW INT64_MIN
#define _GT_IOCP_NEVER INT64_MAX

// Defined once, in sppc.c: the last runtime id handed out.
extern volatile LONG64 _gt_iocp_ids;

// ==================== SETUP ====================

_gnu_inline _gnu_cold
void _gt_io_setup(void) {
  memset(&_gt_R.io, 0, sizeof _gt_R.io);
  _gt_R.inflight = 0;

  // One thread's port: it is only ever waited on by its own thread.
  _gt_R.io.port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 1);
  if (_gt_R.io.port == NULL) { return; }
  _gt_R.io.id = InterlockedIncrement64(&_gt_iocp_ids);

  // The sleep timer, and the packet that posts its expiry to the port.
  _gt_R.io.timer = CreateWaitableTimerExW(NULL, NULL, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
  if (_gt_R.io.timer == NULL) { _gt_R.io.timer = CreateWaitableTimerExW(NULL, NULL, 0, TIMER_ALL_ACCESS); }
  const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
  typedef LONG (NTAPI *create_fn)(HANDLE *packet, ACCESS_MASK access, void *attributes);
  create_fn create = NULL;
  if (ntdll != NULL && _gt_R.io.timer != NULL) {
    FARPROC const c = GetProcAddress(ntdll, "NtCreateWaitCompletionPacket");
    FARPROC const a = GetProcAddress(ntdll, "NtAssociateWaitCompletionPacket");
    FARPROC const x = GetProcAddress(ntdll, "NtCancelWaitCompletionPacket");
    memcpy(&create, &c, sizeof create);
    memcpy(&_gt_R.io.associate, &a, sizeof _gt_R.io.associate);
    memcpy(&_gt_R.io.cancel, &x, sizeof _gt_R.io.cancel);
  }
  if (create == NULL || _gt_R.io.associate == NULL || _gt_R.io.cancel == NULL
    || create(&_gt_R.io.packet, GENERIC_ALL, NULL) < 0) {
    _gt_R.io.packet = NULL;
  }
  _gt_R.io.ok = 1;
}

/// Outstanding operations are cancelled and waited out before the port
/// goes: the kernel writes each one's result into its task's OVERLAPPED,
/// which is about to be freed with the task.
_gnu_inline _gnu_cold
void _gt_io_teardown(void) {
  if (!_gt_R.io.ok) { return; }
  unsigned outstanding = 0;
  for (uint32_t i = 0; i < _gt_R.nslots; ++i) {
    gt_task *const t = _gt_R.slots[i];
    if (t != NULL && t->io.handle != NULL) {
      CancelIoEx(t->io.handle, &t->io.ov);
      ++outstanding;
    }
  }
  while (outstanding > 0) {
    OVERLAPPED_ENTRY done[_GT_IOCP_BATCH];
    ULONG n = 0;
    if (!GetQueuedCompletionStatusEx(_gt_R.io.port, done, _GT_IOCP_BATCH, &n, INFINITE, FALSE)) { break; }
    for (ULONG i = 0; i < n; ++i) {
      if (done[i].lpCompletionKey != _GT_IOCP_TIMER_KEY) { --outstanding; }
    }
  }
  if (_gt_R.io.packet != NULL) {
    _gt_R.io.cancel(_gt_R.io.packet, TRUE);
    CloseHandle(_gt_R.io.packet);
  }
  if (_gt_R.io.timer != NULL) { CloseHandle(_gt_R.io.timer); }
  CloseHandle(_gt_R.io.port);
  memset(&_gt_R.io, 0, sizeof _gt_R.io);
  _gt_R.inflight = 0;
}

// ==================== WAITING ====================

/// The monotonic clock, in ns.
_gnu_inline
int64_t _gt_iocp_now(void) {
  struct timespec now;
  clock_gettime(CLOCK_MONOTONIC, &now);
  return (int64_t)now.tv_sec * 1000000000LL + now.tv_nsec;
}

/// Set the sleep timer to go off "left" ns from now, its expiry posted to
/// the port; false if it cannot be (no packets), or has gone off already.
_gnu_inline
bool _gt_iocp_arm(const int64_t left) {
  if (_gt_R.io.packet == NULL) { return false; }
  LARGE_INTEGER due;
  due.QuadPart = -((left + 99) / 100); // negative: relative, in 100 ns
  if (!SetWaitableTimer(_gt_R.io.timer, &due, 0, NULL, NULL, FALSE)) { return false; }
  if (_gt_R.io.armed) { return true; } // still tied to the port, now at the new time
  BOOLEAN already = FALSE;
  if (_gt_R.io.associate(_gt_R.io.packet, _gt_R.io.port, _gt_R.io.timer, (PVOID)_GT_IOCP_TIMER_KEY, NULL, 0, 0,
    &already) < 0 || already) {
    return false;
  }
  _gt_R.io.armed = true;
  return true;
}

/// Take what has finished off the port, waiting for something no later than
/// "until" (a monotonic deadline in ns, or "_GT_IOCP_NOW" / "_GT_IOCP_NEVER")
/// or the earliest sleeper's; then wake every sleeper whose time has come.
_gnu_inline
void _gt_iocp_poll(int64_t until) {
  if (_gt_R.io.sleepers != NULL && _gt_R.io.sleepers->io.deadline < until) { until = _gt_R.io.sleepers->io.deadline; }
  DWORD ms = 0;
  if (until == _GT_IOCP_NEVER) { ms = INFINITE; }
  else if (until != _GT_IOCP_NOW) {
    const int64_t left = until - _gt_iocp_now();
    if (left <= 0) { ms = 0; }
    else if (_gt_iocp_arm(left)) { ms = INFINITE; }
    else { ms = left >= 0xFFFFFFFELL * 1000000LL ? 0xFFFFFFFE : (DWORD)((left + 999999) / 1000000); }
  }

  OVERLAPPED_ENTRY done[_GT_IOCP_BATCH];
  ULONG n = 0;
  if (GetQueuedCompletionStatusEx(_gt_R.io.port, done, _GT_IOCP_BATCH, &n, ms, FALSE)) {
    for (ULONG i = 0; i < n; ++i) {
      if (done[i].lpCompletionKey == _GT_IOCP_TIMER_KEY) {
        _gt_R.io.armed = false;
        continue;
      }
      // The OVERLAPPED is the first member of the task's i/o state.
      gt_task *const t = (gt_task*)((char*)done[i].lpOverlapped - offsetof(gt_task, io));
      t->io.handle = NULL;
      _gt_R.inflight--;
      _gt_rq_push(t);
    }
  }

  if (_gt_R.io.sleepers != NULL) {
    const int64_t now = _gt_iocp_now();
    while (_gt_R.io.sleepers != NULL && _gt_R.io.sleepers->io.deadline <= now) {
      gt_task *const t = _gt_R.io.sleepers;
      _gt_R.io.sleepers = t->io.next_sleeper;
      _gt_R.inflight--;
      _gt_rq_push(t);
    }
  }
}

/// How often a pick looks at the port while other tasks are runnable: every
/// look is a system call (io_uring's is a read of shared memory), and the
/// runnable tasks will pick again soon. With nothing runnable it always looks.
#define _GT_IOCP_POLL_EVERY 16

/// Collect finished operations and make their tasks runnable again; with
/// "block" set, wait for at least one first.
_gnu_inline _gnu_hot
void _gt_io_poll(const int block) {
  if (!_gt_R.io.ok || _gt_R.inflight == 0) { return; }
  if (!block && _gt_R.rq_head != NULL && ++_gt_R.io.unpolled < _GT_IOCP_POLL_EVERY) { return; }
  _gt_R.io.unpolled = 0;
  _gt_iocp_poll(block ? _GT_IOCP_NEVER : _GT_IOCP_NOW);
}

/// Wait for a completion no later than an absolute deadline on "clock",
/// timed on the monotonic clock (the caller checks the deadline again).
_gnu_inline _gnu_nonnull(2)
void _gt_io_poll_until(const clockid_t clock, struct timespec const *deadline) {
  if (!_gt_R.io.ok) { return; }
  const struct timespec left = _gt_remaining(clock, deadline);
  _gt_iocp_poll(_gt_iocp_now() + (int64_t)left.tv_sec * 1000000000LL + left.tv_nsec);
}

// ==================== OPERATIONS ====================

_gnu_inline _gnu_hot
int _gt_io_ready(void) {
  return _gt_live() && _gt_R.io.ok;
}

/// Whether a socket call should go through the port: only when another task
/// could run while it waits, as io_uring.h's. Otherwise the port costs the
/// overlapped call, a wait on the port and a switch back (and for a connect
/// or an accept, the extension's lookup and the socket's options besides)
/// for what the plain call does in one. A socket already tied to the port
/// takes the plain call too: one without an OVERLAPPED posts no packet.
_gnu_inline _gnu_hot
bool _gt_io_worth_it(void) {
  return _gt_io_ready() && _gt_others_could_run();
}

/// How a socket's operations go through this thread's port
/// ("_gt_iocp_attach"): not at all (the plain call instead); every one
/// posting a packet, even one done at once; or one done at once posting
/// none (FILE_SKIP_COMPLETION_PORT_ON_SUCCESS), so it needs no wait.
#define _GT_IOCP_NO 0
#define _GT_IOCP_POSTS 1
#define _GT_IOCP_SKIPS 2

/// In a socket's "owner", beside its port's id: tied without the skip.
#define _GT_IOCP_OWNER_POSTS ((LONG64)1 << 62)

/// Tie "socket" to this thread's port, as "owner" records (a socket's
/// description keeps it), if no thread has yet: how its operations go
/// through the port (_GT_IOCP_POSTS / _GT_IOCP_SKIPS), or _GT_IOCP_NO for
/// one tied to another thread's port, or that could not be tied, or while
/// no other task could run ("_gt_io_worth_it"), leaving it untied. An
/// operation done at once skips the port only where the socket's provider
/// hands out real file system handles (XP1_IFS_HANDLES): a layered one that
/// does not may post a packet all the same (libuv checks the same).
_gnu_inline _gnu_nonnull(2)
int _gt_iocp_attach(const SOCKET socket, volatile LONG64 *owner) {
  if (!_gt_io_worth_it()) { return _GT_IOCP_NO; }
  const LONG64 me = _gt_R.io.id;
  const LONG64 was = InterlockedCompareExchange64(owner, -1, 0); // -1: being tied, or never to be
  if (was != 0) {
    if ((was & ~_GT_IOCP_OWNER_POSTS) != me) { return _GT_IOCP_NO; }
    return (was & _GT_IOCP_OWNER_POSTS) != 0 ? _GT_IOCP_POSTS : _GT_IOCP_SKIPS;
  }
  const HANDLE handle = (HANDLE)(uintptr_t)socket;
  if (CreateIoCompletionPort(handle, _gt_R.io.port, 0, 0) == NULL) { return _GT_IOCP_NO; }
  WSAPROTOCOL_INFOW info;
  int info_len = (int)sizeof info;
  const bool skips = getsockopt(socket, SOL_SOCKET, SO_PROTOCOL_INFOW, (char*)&info, &info_len) == 0
    && (info.dwServiceFlags1 & XP1_IFS_HANDLES) != 0
    && SetFileCompletionNotificationModes(handle, FILE_SKIP_COMPLETION_PORT_ON_SUCCESS);
  InterlockedExchange64(owner, skips ? me : me | _GT_IOCP_OWNER_POSTS);
  return skips ? _GT_IOCP_SKIPS : _GT_IOCP_POSTS;
}

/// The running task's OVERLAPPED, cleared for an operation to start with.
_gnu_inline
OVERLAPPED* _gt_iocp_overlapped(void) {
  gt_task *const self = _gt_R.current;
  memset(&self->io.ov, 0, sizeof self->io.ov);
  return &self->io.ov;
}

/// Park the running task until the operation it started on "handle" with
/// its OVERLAPPED has finished (its packet taken off the port). A pending
/// operation posts one, and so does one done at once on a socket tied
/// without the skip ("_gt_iocp_attach").
_gnu_inline
void _gt_iocp_wait(HANDLE handle) {
  gt_task *const self = _gt_R.current;
  self->io.handle = handle;
  _gt_R.inflight++;
  _gt_block(GT_STATE_WAITING);
}

/// Park the running task until the monotonic clock reaches "deadline" (ns).
_gnu_inline
void _gt_iocp_sleep_until(const int64_t deadline) {
  gt_task *const self = _gt_R.current;
  self->io.deadline = deadline;
  gt_task **at = &_gt_R.io.sleepers;
  while (*at != NULL && (*at)->io.deadline <= deadline) { at = &(*at)->io.next_sleeper; }
  self->io.next_sleeper = *at;
  *at = self;
  _gt_R.inflight++;
  _gt_block(GT_STATE_WAITING);
}

/// A sleep, the rest of the thread's tasks running meanwhile. Never ends
/// early: a relative sleep is timed on the monotonic clock (as POSIX's,
/// which setting the real-time clock leaves alone); an absolute one on the
/// real-time clock is waited for on the monotonic one and looked at again
/// on waking, until the real-time clock has reached it. Anything this
/// cannot time (another clock, a time that is none) is the plain call's,
/// and so is a sleep no other task could run during ("_gt_io_worth_it"):
/// that sets and waits on the thread's own timer, two calls to the port's
/// three (set, tie to the port, wait).
_gnu_inline _gnu_nonnull(3, 4)
int _gt_try_sleep(const clockid_t clock, const int flags, struct timespec const *duration, int *res) {
  if (!_gt_io_worth_it() || (clock != CLOCK_MONOTONIC && clock != CLOCK_REALTIME)
    || duration->tv_sec < 0 || duration->tv_nsec < 0 || duration->tv_nsec >= 1000000000L) {
    return 0;
  }
  // At most a century ahead, so the ns count cannot overflow.
  const int64_t sec = duration->tv_sec < 3153600000LL ? (int64_t)duration->tv_sec : 3153600000LL;
  const int64_t ns = sec * 1000000000LL + duration->tv_nsec;
  if ((flags & TIMER_ABSTIME) == 0) { _gt_iocp_sleep_until(_gt_iocp_now() + ns); }
  else if (clock == CLOCK_MONOTONIC) { _gt_iocp_sleep_until(ns); }
  else {
    for (;;) {
      struct timespec now;
      clock_gettime(CLOCK_REALTIME, &now);
      const int64_t left = ns - ((int64_t)now.tv_sec * 1000000000LL + now.tv_nsec);
      if (left <= 0) { break; }
      _gt_iocp_sleep_until(_gt_iocp_now() + left);
    }
  }
  *res = 0;
  return 1;
}

// ==================== SOCKETS ====================

// The overlapped Winsock calls platform/windows.h's sockets go through the
// port with, as io_uring.h's "_gt_try_*" are Linux's. Each gives
// "_GT_IOCP_DECLINED" where the socket may not go through this thread's port
// (none, the socket tied to another thread's, or no overlapped form of the
// call for it) or must not wait in it ("nonblock": a non-blocking socket, or
// MSG_DONTWAIT, whose EAGAIN only the plain call gives), for the plain call
// instead; otherwise 0 or Winsock's error. "owner" is the socket's record of
// the port it is tied to.

#define _GT_IOCP_DECLINED (-1)

/// A Winsock extension's function (AcceptEx, ConnectEx) for "socket"'s
/// provider, into "fn" (a function pointer's size); false if it has none.
_gnu_inline _gnu_nonnull(2, 3)
bool _gt_iocp_extension(const SOCKET socket, GUID const *id, void *fn, const DWORD size) {
  DWORD got = 0;
  return WSAIoctl(socket, SIO_GET_EXTENSION_FUNCTION_POINTER, (void*)(uintptr_t)id, sizeof *id, fn, size, &got, NULL, NULL)
    == 0;
}

/// The rest of an overlapped call on "socket" (tied as "mode" says) made
/// with the running task's OVERLAPPED "ov", "done_now" if the call finished
/// at once: unless it failed outright, the task parks until its packet is
/// in (none comes for one done at once that skips the port), then reads the
/// result, the bytes moved into "done". 0, or Winsock's error.
_gnu_inline _gnu_nonnull(4, 5)
int _gt_iocp_finish(const SOCKET socket, const int mode, const bool done_now, OVERLAPPED *ov, DWORD *done) {
  if (!done_now && WSAGetLastError() != WSA_IO_PENDING) { return WSAGetLastError(); }
  if (!done_now || mode != _GT_IOCP_SKIPS) { _gt_iocp_wait((HANDLE)(uintptr_t)socket); }
  DWORD flags = 0;
  return WSAGetOverlappedResult(socket, ov, done, FALSE, &flags) ? 0 : WSAGetLastError();
}

/// One send or receive, as WSASend / WSARecv (WSASendTo / WSARecvFrom, given
/// an address and its length), the count into "done".
_gnu_inline _gnu_nonnull(2, 4, 10)
int _gt_iocp_transfer(const SOCKET socket, volatile LONG64 *owner, const bool nonblock, char *buffer, const int n,
  const int flags, const bool sending, struct sockaddr *addr, int *addr_len, DWORD *done) {
  const int mode = nonblock ? _GT_IOCP_NO : _gt_iocp_attach(socket, owner);
  if (mode == _GT_IOCP_NO) { return _GT_IOCP_DECLINED; }
  WSABUF buf;
  buf.len = (ULONG)n;
  buf.buf = buffer;
  DWORD how = (DWORD)flags;
  OVERLAPPED *const ov = _gt_iocp_overlapped();
  const int r = sending
    ? (addr != NULL ? WSASendTo(socket, &buf, 1, NULL, how, addr, *addr_len, ov, NULL)
      : WSASend(socket, &buf, 1, NULL, how, ov, NULL))
    : (addr != NULL ? WSARecvFrom(socket, &buf, 1, NULL, &how, addr, addr_len, ov, NULL)
      : WSARecv(socket, &buf, 1, NULL, &how, ov, NULL));
  return _gt_iocp_finish(socket, mode, r == 0, ov, done);
}

/// "connect" with ConnectEx: a TCP socket of IPv4 or IPv6 only. ConnectEx
/// needs a bound socket, so one not bound yet is bound as connect would bind
/// it, to any address and a port of the system's choosing.
_gnu_inline _gnu_nonnull(2, 4)
int _gt_iocp_connect(const SOCKET socket, volatile LONG64 *owner, const bool nonblock, struct sockaddr const *addr,
  const int len) {
  int type = 0, type_len = (int)sizeof type;
  LPFN_CONNECTEX connect_ex = NULL;
  const GUID id = WSAID_CONNECTEX;
  if (nonblock || !_gt_io_worth_it() || (addr->sa_family != AF_INET && addr->sa_family != AF_INET6)
    || getsockopt(socket, SOL_SOCKET, SO_TYPE, (char*)&type, &type_len) != 0 || type != SOCK_STREAM
    || !_gt_iocp_extension(socket, &id, &connect_ex, sizeof connect_ex)) {
    return _GT_IOCP_DECLINED;
  }
  struct sockaddr_storage here;
  int here_len = (int)sizeof here;
  if (getsockname(socket, (struct sockaddr*)&here, &here_len) != 0) {
    if (WSAGetLastError() != WSAEINVAL) { return _GT_IOCP_DECLINED; }
    memset(&here, 0, sizeof here);
    here.ss_family = addr->sa_family;
    here_len = addr->sa_family == AF_INET6 ? (int)sizeof(struct sockaddr_in6) : (int)sizeof(struct sockaddr_in);
    if (bind(socket, (struct sockaddr*)&here, here_len) != 0) { return _GT_IOCP_DECLINED; }
  }
  const int mode = _gt_iocp_attach(socket, owner);
  if (mode == _GT_IOCP_NO) { return _GT_IOCP_DECLINED; }
  OVERLAPPED *const ov = _gt_iocp_overlapped();
  DWORD done = 0;
  const int err = _gt_iocp_finish(socket, mode, connect_ex(socket, addr, len, NULL, 0, NULL, ov) != FALSE, ov, &done);
  // What a plain connect leaves set: getpeername, shutdown and the rest.
  if (err == 0) { setsockopt(socket, SOL_SOCKET, SO_UPDATE_CONNECT_CONTEXT, NULL, 0); }
  return err;
}

/// "accept" with AcceptEx: the connection into "conn", its peer's address
/// in "addr" (and "len"). AcceptEx takes the socket the connection becomes,
/// made as the listener was, and room for both ends' addresses (16 bytes
/// over each).
_gnu_inline _gnu_nonnull(2, 4, 5, 6)
int _gt_iocp_accept(const SOCKET listener, volatile LONG64 *owner, const bool nonblock, struct sockaddr *addr, int *len,
  SOCKET *conn) {
  LPFN_ACCEPTEX accept_ex = NULL;
  const GUID id = WSAID_ACCEPTEX;
  WSAPROTOCOL_INFOW info;
  int info_len = (int)sizeof info;
  if (nonblock || !_gt_io_worth_it() || !_gt_iocp_extension(listener, &id, &accept_ex, sizeof accept_ex)
    || getsockopt(listener, SOL_SOCKET, SO_PROTOCOL_INFOW, (char*)&info, &info_len) != 0) {
    return _GT_IOCP_DECLINED;
  }
  const int mode = _gt_iocp_attach(listener, owner);
  if (mode == _GT_IOCP_NO) { return _GT_IOCP_DECLINED; }
  *conn = WSASocketW(info.iAddressFamily, info.iSocketType, info.iProtocol, NULL, 0,
    WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
  if (*conn == INVALID_SOCKET) { return WSAGetLastError(); }
  char addrs[2 * (sizeof(struct sockaddr_storage) + 16)];
  const DWORD each = (DWORD)sizeof(struct sockaddr_storage) + 16;
  DWORD done = 0;
  OVERLAPPED *const ov = _gt_iocp_overlapped();
  const int err = _gt_iocp_finish(listener, mode, accept_ex(listener, *conn, addrs, 0, each, each, &done, ov) != FALSE, ov,
    &done);
  if (err != 0) {
    closesocket(*conn);
    *conn = INVALID_SOCKET;
    return err;
  }
  // What a plain accept leaves set: the listener's options, getpeername.
  setsockopt(*conn, SOL_SOCKET, SO_UPDATE_ACCEPT_CONTEXT, (char const*)&listener, (int)sizeof listener);
  if (getpeername(*conn, addr, len) != 0) { memset(addr, 0, (size_t)*len); }
  return 0;
}
