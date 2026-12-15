---
name: iocp-skip-completion-on-success
description: "Sockets tied to a completion port skip it on immediate success where the provider is IFS; owner bit 62 marks one that still posts"
updated: 2026-12-03
---

`_gt_iocp_attach` (async/iocp.h) sets `FILE_SKIP_COMPLETION_PORT_ON_SUCCESS` on a socket whose provider has
`XP1_IFS_HANDLES` (its `SO_PROTOCOL_INFOW`). It returns the mode (`_GT_IOCP_SKIPS` / `_GT_IOCP_POSTS` / `_GT_IOCP_NO`),
and `_gt_iocp_finish` waits for a packet only for a pending op, or for one done at once on a socket that still posts.
The socket's `owner` (`_sppc_ofd.iocp`) holds the port's id, with `_GT_IOCP_OWNER_POSTS` (bit 62) set when the skip
could not be turned on.

**Why:** without the skip, a send or receive that finished at once still parked the task and cost two fiber
switches and a `GetQueuedCompletionStatusEx`. A non-IFS layered provider may post a packet anyway, which would later
land on a task's reused OVERLAPPED, so those sockets keep posting (libuv makes the same check).

**How to apply:** a new overlapped call goes through `_gt_iocp_attach` and passes its mode to `_gt_iocp_finish`;
never park on an op that returned success at once without checking the mode. Compare `owner` to the port's id only
through `_gt_iocp_attach`.
