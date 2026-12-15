#pragma once

/// The parts of the public api that Linux implements with
/// calls of its own, rather than the POSIX ones in
/// platform/posix.h: process hardening (MDWE, mseal).
/// Everything else, its "sendfile" included, is
/// platform/posix.h's. Darwin and FreeBSD define the same
/// functions in platform/darwin.h and platform/freebsd.h.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <sppc/platform/posix.h>
#include <link.h>
#include <sys/auxv.h>
#include <sys/prctl.h>
#include <sys/syscall.h>

_Static_assert(
  sizeof(off_t) == sizeof(int64_t), "sppc: off_t is not 64-bit (build with _FILE_OFFSET_BITS=64)");

// ==================== PROCESS HARDENING ====================

// Older headers predate MDWE; the numbers are the kernel's ABI.
#ifndef PR_SET_MDWE
#define PR_SET_MDWE 65
#endif
#ifndef PR_MDWE_REFUSE_EXEC_GAIN
#define PR_MDWE_REFUSE_EXEC_GAIN (1UL << 0)
#endif
#ifndef PR_MDWE_NO_INHERIT
#define PR_MDWE_NO_INHERIT (1UL << 1)
#endif

_gnu_inline _gnu_cold
_sppc_api int sppc_deny_wx(void) {
  if (prctl(PR_SET_MDWE, PR_MDWE_REFUSE_EXEC_GAIN | PR_MDWE_NO_INHERIT, 0L, 0L, 0L) == 0) { return 0; }
  const int err = errno;
  fprintf(stderr,
    "[sppc] could not deny writable-and-executable memory (PR_SET_MDWE needs Linux 6.6+): %s\n"
    _SPPC_HARDENING_HINT("deny_wx"),
    strerror(err));
  return _sppc_errno(err);
}

// The generic syscall number, the same on every Linux
// architecture; older headers predate it.
#ifndef SYS_mseal
#define SYS_mseal 462
#endif

// Seal [start, end) rounded out to whole pages; an empty range
// is nothing to seal. Sealing a range twice is not an error.
_gnu_inline _gnu_cold
int _sppc_seal_range(const uintptr_t start, const uintptr_t end, const uintptr_t page) {
  const uintptr_t from = start & ~(page - 1);
  const uintptr_t upto = (end + page - 1) & ~(page - 1);
  if (upto <= from) { return 0; }
  return syscall(SYS_mseal, from, upto - from, 0UL) == 0 ? 0 : errno;
}

// One loaded object: its segments that are not writable
// (code, read-only data) and its RELRO range, which the
// loader has made read-only by now. Writable segments
// stay unsealed: sealing cannot stop a write, MDWE already
// stops them gaining exec, and the brk heap can grow
// beside ".bss". The vdso is the kernel's own and is left
// to it.
_gnu_inline _gnu_cold
int _sppc_seal_object(struct dl_phdr_info *info, const size_t size, void *data) {
  (void)size;
  if (info->dlpi_addr != 0 && info->dlpi_addr == (ElfW(Addr))getauxval(AT_SYSINFO_EHDR)) { return 0; }
  const uintptr_t page = (uintptr_t)_sppc_page_size();
  for (ElfW(Half) i = 0; i < info->dlpi_phnum; ++i) {
    ElfW(Phdr) const *const ph = &info->dlpi_phdr[i];
    const uintptr_t start = (uintptr_t)(info->dlpi_addr + ph->p_vaddr);
    int err = 0;
    if (ph->p_type == PT_LOAD && (ph->p_flags & PF_W) == 0) {
      err = _sppc_seal_range(start, start + ph->p_memsz, page);
    }
    else if (ph->p_type == PT_GNU_RELRO) {
      // The loader protects RELRO up to its end rounded down,
      // so the page the end falls in is the writable data
      // after it.
      err = _sppc_seal_range(start, (start + ph->p_memsz) & ~(page - 1), page);
    }
    if (err != 0) {
      *(int*)data = err;
      return 1;
    }
  }
  return 0;
}

// Seal every object loaded at start-up, so its code, constants
// and relocated pointers can never again be unmapped, remapped
// or made writable, not even by a syscall the program is tricked
// into making. Needs Linux 6.10 (mseal); an older kernel is a
// start-up failure that names the key turning it off, never a
// silent no-op.
_gnu_inline _gnu_cold
_sppc_api int sppc_seal_segments(void) {
  int err = 0;
  dl_iterate_phdr(_sppc_seal_object, &err);
  if (err == 0) { return 0; }
  fprintf(stderr,
    "[sppc] could not seal the program's memory mappings (mseal needs Linux 6.10+): %s\n"
    _SPPC_HARDENING_HINT("seal"),
    strerror(err));
  return _sppc_errno(err);
}
