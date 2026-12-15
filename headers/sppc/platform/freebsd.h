#pragma once

/// The parts of the public api that FreeBSD implements with
/// calls of its own, rather than the POSIX ones in
/// platform/posix.h: process hardening, which has no switch
/// for the running image. Everything else, its "sendfile"
/// included, is platform/posix.h's. Linux and Darwin define
/// the same functions in platform/linux.h and
/// platform/darwin.h.

#include <sppc/platform/posix.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <sys/uio.h>

_Static_assert(sizeof(off_t) == sizeof(int64_t), "sppc: off_t is not 64-bit");

// ==================== PROCESS HARDENING ====================

// FreeBSD's W^X switch for a process, "PROC_WXMAP_CTL", takes
// effect from its next exec, not for the image already
// running, and it has no mseal. Each fails the start-up, as on
// a Linux too old for it, naming the key that turns it off,
// rather than reporting a protection the process does not have.

_gnu_inline _gnu_cold
_sppc_api int sppc_deny_wx(void) {
  fprintf(stderr,
    "[sppc] could not deny writable-and-executable memory: FreeBSD has no switch a process can set for its own image\n"
    "  ('sysctl kern.elf64.allow_wx=0' enforces it for every program).\n"
    _SPPC_HARDENING_HINT("deny_wx"));
  return SPPC_ENOSYS;
}

_gnu_inline _gnu_cold
_sppc_api int sppc_seal_segments(void) {
  fprintf(stderr,
    "[sppc] could not seal the program's memory mappings: FreeBSD has no mseal\n"
    _SPPC_HARDENING_HINT("seal"));
  return SPPC_ENOSYS;
}
