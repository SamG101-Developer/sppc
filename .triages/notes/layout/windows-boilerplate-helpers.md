---
name: windows-boilerplate-helpers
description: "Windows api functions take their path, fd or socket through shared helpers, so the body is only the Windows call; new ones must too"
updated: 2026-12-15
---

`platform/windows.h` was about twice the length per function of `posix.h`, mostly from scaffolding each call
repeated: converting the path and freeing it on every exit, taking and releasing the fd's description, unwrapping
the socket. Pulling those points out into helpers is how the file is being simplified (the owner's chosen approach,
2026-12-01), and a new function uses them rather than the long form:

- `_sppc_win_path(path, slot, &w)`: WTF-8 to UTF-16 in one of two per-thread buffers (slot 1 for a call's second
  path); nothing to free, so the body returns early. `_sppc_win_path_fail(w)` maps the failed call's
  `GetLastError()`. The buffers are freed in the TLS callback at thread exit. `_sppc_win_open_path(path, access,
  follow, &h)` converts and opens in one step, for a function that needs only the handle; `_sppc_win_final_path(h,
  …)` gives a handle's final path (getcwd, realpath).
- `_sppc_win_on_fd(fd, ofd, ...)` / `_sppc_win_on_socket(fd, ofd, socket, ...)` / `_sppc_win_on_sockopt(...)`: the
  tail of a function; the statements leave the error in `err` and must not `return` (the reference would leak). A
  body with early exits goes in a worker taking the `ofd` (`_sppc_win_fcntl_lock`).
- `_sppc_win_errno()` / `_sppc_win_err(ok)` for a Win32 call's last error or BOOL result, never
  `_sppc_errno_win32(GetLastError())` spelled out (except to save the error across cleanup);
  `_sppc_win_wsa_errno()` / `_sppc_win_wsa_err(call)` for Winsock's; `_sppc_win_transfer_n` for send/recv and for read/write on
  a socket, given sppc's MSG_* flags (it maps them, keeps MSG_DONTWAIT off the port, and truncates a datagram longer
  than the buffer, as recv and POSIX do, rather than EMSGSIZE).
- `_sppc_ofd_fail(err, e)` for a failing read/write path; `_sppc_win_at(offset)` for a positioned OVERLAPPED;
  `_sppc_fds_put(fd, ofd)` places or removes a table entry (close, dup2); `_sppc_win_view_find` for the mmap list.

- Completion-port socket calls live in `async/iocp.h` (`_gt_iocp_transfer`/`_connect`/`_accept`, sharing
  `_gt_iocp_finish`), as Linux's are in `io_uring.h`; each takes the socket's `nonblock` (or MSG_DONTWAIT) and
  returns `_GT_IOCP_DECLINED` for the plain call, and
  `async/blocking.h` defines them as declined on Windows, so `windows.h` has no `#if SPPC_ASYNC_IOCP`.

**Why:** the scaffolding, not the Windows logic, made most functions long; with it gone the bodies read like the POSIX
ones.

**How to apply:** look for the next repeated point (a lookup with a release, a conversion with a free) and extract it
the same way. Leave out functions that hand their reference on (dup, dup2, accept) or hold two descriptors (copy).
Environment names and values still use the allocating `_sppc_win_wpath`, since an empty value is allowed there.
