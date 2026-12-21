#pragma once

/// Crash reporting where faults arrive as signals: Linux, Darwin and
/// FreeBSD. The handler and the alternate stacks are the same on each; the
/// format file included before this one (elf.h, macho.h) supplies the parts
/// that differ, besides the two every platform's printing needs
/// (backtrace/common.h):
///
///   _sppc_bt_secure       whether the process runs setuid/setgid
///   _sppc_bt_prepare      anything to do once, before a handler can run
///   _sppc_bt_context_pc   the faulting pc in a signal's context
///   _sppc_bt_is_cfi_trap  whether a pc is a control-flow-integrity check's trap
///   _sppc_bt_is_bti_fault whether a signal is a branch to no landing pad (BTI)
///   _sppc_bt_is_pac_fault whether a SIGILL is a return address failing authentication

#include <sppc/backtrace/common.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/resource.h>

#define _SPPC_BT_ALTSTACK_MIN (64 * 1024)

extern _sppc_thread_local void *_sppc_bt_altstack;
extern _sppc_thread_local size_t _sppc_bt_altstack_size;

/// How far below the low end of a thread's stack a fault still counts as
/// running off it: a frame larger than the guard is probed a page at a time,
/// and the first probe past the end faults within a frame's size of it.
#define _SPPC_BT_OVERFLOW_REACH (1024 * 1024)

/// The addresses where a fault means the calling thread ran out of stack:
/// its guard, and the reach below the stack's low end. Both 0 where the
/// stack's bounds cannot be read.
extern _sppc_thread_local uintptr_t _sppc_bt_overflow_lo;
extern _sppc_thread_local uintptr_t _sppc_bt_overflow_hi;

/// Stringify the signal integer with a brief description of
/// the critical failure, which will form the header of the
/// abort's backtrace.
_gnu_cold
_sppc_inline char const* _sppc_bt_signal_name(const int sig) {
  switch (sig) {
    case SIGSEGV: return "SIGSEGV (segmentation fault)";
    case SIGBUS: return "SIGBUS (bus error)";
    case SIGILL: return "SIGILL (illegal instruction)";
    case SIGFPE: return "SIGFPE (arithmetic exception)";
    case SIGTRAP: return "SIGTRAP (trap)";
    case SIGABRT: return "SIGABRT (aborted)";
    default: return "unknown signal";
  }
}

// ==================== STACK OVERFLOW ====================

/// Read the calling thread's stack bounds into "_sppc_bt_overflow_lo/_hi",
/// outside any signal handler: what reads them is not async-signal-safe (the
/// main thread's, on Linux, parses "/proc/self/maps"). "main_thread" is the
/// process's first thread, whose stack grows on demand up to its rlimit.
_gnu_cold
_sppc_inline void _sppc_bt_overflow_up(const bool main_thread) {
  uintptr_t low = 0, top = 0;
  size_t guard = 0;
#if SPPC_KERNEL_LINUX || SPPC_KERNEL_FREEBSD
  pthread_attr_t attr;
  #if SPPC_KERNEL_LINUX
  if (pthread_getattr_np(pthread_self(), &attr) == 0) {
  #else
  if (pthread_attr_init(&attr) == 0) {
    if (pthread_attr_get_np(pthread_self(), &attr) != 0) { pthread_attr_destroy(&attr); return; }
  #endif
    void *base = NULL;
    size_t size = 0;
    if (pthread_attr_getstack(&attr, &base, &size) == 0) {
      low = (uintptr_t)base;
      top = low + size;
    }
    pthread_attr_getguardsize(&attr, &guard);
    pthread_attr_destroy(&attr);
  }
#elif SPPC_KERNEL_DARWIN
  // The address Darwin gives is the stack's top; it grows down from there.
  top = (uintptr_t)pthread_get_stackaddr_np(pthread_self());
  low = top - pthread_get_stacksize_np(pthread_self());
#endif
  if (low == 0) { return; }

  // glibc counts the guard into the stack it reports (its low end is the
  // guard's), the main thread has none of its own (the kernel's gap below the
  // stack's limit is), and a page covers the rest.
  const long page = sysconf(_SC_PAGESIZE);
  if (page > 0 && guard < (size_t)page) { guard = (size_t)page; }

  // The main thread's stack is only as big as it has grown so far to musl (it
  // reports the pages mapped yet) and FreeBSD's libthr (a fixed default); it
  // runs out at its rlimit. That limit counts the arguments and environment
  // above the top reported too (glibc reads them from "/proc/self/maps"), so
  // the end is a little above "top - limit": the window reaches as far above
  // it as below, all of it address space kept for the stack.
  struct rlimit limit;
  if (main_thread && getrlimit(RLIMIT_STACK, &limit) == 0 && limit.rlim_cur != RLIM_INFINITY
      && (uintptr_t)limit.rlim_cur < top) {
    if (top - (uintptr_t)limit.rlim_cur < low) { low = top - (uintptr_t)limit.rlim_cur; }
    if (guard < (size_t)_SPPC_BT_OVERFLOW_REACH) { guard = (size_t)_SPPC_BT_OVERFLOW_REACH; }
  }
  _sppc_bt_overflow_lo = low > (uintptr_t)_SPPC_BT_OVERFLOW_REACH ? low - (uintptr_t)_SPPC_BT_OVERFLOW_REACH : 0;
  _sppc_bt_overflow_hi = low + guard;
}

/// Whether a fault at "addr" is the calling thread running off its stack.
_gnu_cold
_sppc_inline bool _sppc_bt_is_stack_overflow(const int sig, void const *addr) {
  const uintptr_t at = (uintptr_t)addr;
  return (sig == SIGSEGV || sig == SIGBUS) && _sppc_bt_overflow_hi != 0
    && at >= _sppc_bt_overflow_lo && at < _sppc_bt_overflow_hi;
}

// ==================== HANDLER ====================

_gnu_cold _gnu_noreturn
_sppc_inline void _sppc_bt_cfi_failed(void const *uctx, void const *pc, char const *what, bool walk);

_gnu_cold
_sppc_inline void _sppc_bt_handler(const int sig, siginfo_t *info, void *uctx) {
  // Only the first fatal signal reports. Any other thread arriving here while
  // it does waits rather than dying: dying ends the process, cutting the
  // report off before it is written. The reporter ends the process for both.
  _sppc_bt_claim();

  // A failed control-flow-integrity check (KCFI) traps on an instruction the
  // compiler recorded (SIGILL on x86, SIGTRAP on AArch64), an indirect branch
  // to anywhere but a landing pad in guarded code faults (BTI, SIGILL), and a
  // corrupted return address fails authentication (pac-ret, SIGILL with FPAC;
  // without it, the return to the poisoned address is reported as its SIGSEGV).
  // Each is reported as the check it is, not as the signal it arrives as.
  void const *const pc = _sppc_bt_context_pc(uctx);
  if ((sig == SIGILL || sig == SIGTRAP) && _sppc_bt_is_cfi_trap(pc)) {
    _sppc_bt_cfi_failed(uctx, pc, "an indirect call reached a function of another type", true);
  }
  // A BTI fault or a failed authentication means control flow has already
  // gone wrong where it was caught: a branch past a function's prologue leaves
  // its return address unsigned where the unwind tables say it is signed, and
  // an unwinder that authenticates what it reads (libgcc on AArch64) would
  // fault again inside this handler. Only the frame that failed is reported.
  if (sig == SIGILL && _sppc_bt_is_bti_fault(uctx)) {
    _sppc_bt_cfi_failed(uctx, pc, "an indirect branch reached an instruction that is not a landing pad", false);
  }
  if (sig == SIGILL && _sppc_bt_is_pac_fault(pc)) {
    _sppc_bt_cfi_failed(uctx, pc, "a return address failed authentication", false);
  }

  _sppc_bt_put("\n[sppc] fatal signal: ");
  _sppc_bt_put(_sppc_bt_signal_name(sig));
  if (sig == SIGSEGV || sig == SIGBUS) {
    _sppc_bt_put(" at address ");
    _sppc_bt_put_hex((uintptr_t)info->si_addr);
    if (_sppc_bt_is_stack_overflow(sig, info->si_addr)) { _sppc_bt_put(": stack overflow"); }
  }
  _sppc_bt_put("\n");
  _sppc_bt_report(uctx, pc, true);

  // Blocked until the handler returns, then delivered with the default
  // action. Returning alone would do for a fault, which re-executes and
  // faults again, but not for a signal sent from outside.
  signal(sig, SIG_DFL);
  raise(sig);
}

// ==================== FAILURE ====================

/// Report a failed control-flow-integrity check, from the handler of the
/// signal its trap or fault raised: the same report and end as a failed
/// runtime check ("sppc_check_failed"), with the backtrace from where it
/// failed, and "what" failed. Which types or addresses were expected and found
/// is left out, as nothing in it helps the program's author and all of it
/// helps whoever corrupted the pointer. "walk" is false when the stack holds
/// the corrupted return address itself, which is then not unwound through.
_gnu_cold _gnu_noreturn
_sppc_inline void _sppc_bt_cfi_failed(void const *uctx, void const *pc, char const *what, const bool walk) {
  _sppc_bt_put("\n[sppc] check failed: control-flow integrity: ");
  _sppc_bt_put(what);
  _sppc_bt_put("\n");
  _sppc_bt_report(uctx, pc, walk);
  _exit(_SPPC_FAIL_STATUS);
}

// ==================== SETUP ====================

/// Give the calling thread a stack to run the handler on, so a stack overflow
/// can still be reported: the handler cannot run on the stack that just ran
/// out. Every thread needs its own.
_gnu_cold
_sppc_inline void _sppc_bt_altstack_up(void) {
  if (_sppc_bt_altstack != NULL) { return; }
  if (_sppc_bt_overflow_hi == 0) { _sppc_bt_overflow_up(false); }
  size_t size = (size_t)_SPPC_BT_ALTSTACK_MIN;
#if defined(_SC_SIGSTKSZ)
  const long sys_min = sysconf(_SC_SIGSTKSZ);
#else
  const long sys_min = (long)SIGSTKSZ;
#endif
  if (sys_min > 0 && (size_t)sys_min > size) { size = (size_t)sys_min; }

  // "MAP_STACK" is a hint only Linux and the BSDs take.
#if defined(MAP_STACK)
  const int flags = MAP_PRIVATE | MAP_ANONYMOUS | MAP_STACK;
#else
  const int flags = MAP_PRIVATE | MAP_ANONYMOUS;
#endif
  void *const p = mmap(NULL, size, PROT_READ | PROT_WRITE, flags, -1, 0);
  if (p == MAP_FAILED) { return; }
  const stack_t ss = {.ss_sp = p, .ss_flags = 0, .ss_size = size};
  if (sigaltstack(&ss, NULL) != 0) {
    munmap(p, size);
    return;
  }
  _sppc_bt_altstack = p;
  _sppc_bt_altstack_size = size;
}

/// In a forked child, give the thread that forked its altstack back. POSIX has
/// the child inherit it, but Darwin keeps it per thread and does not copy it:
/// a stack overflow there then has nowhere to run the handler, and the kernel
/// ends the child with SIGILL, unreported. The mapping itself is inherited.
_gnu_cold
_sppc_inline void _sppc_bt_altstack_after_fork(void) {
  if (_sppc_bt_altstack == NULL) { return; }
  const stack_t ss = {.ss_sp = _sppc_bt_altstack, .ss_flags = 0, .ss_size = _sppc_bt_altstack_size};
  sigaltstack(&ss, NULL);
}

_gnu_cold
_sppc_inline void _sppc_bt_altstack_down(void) {
  if (_sppc_bt_altstack == NULL) { return; }
  const stack_t ss = {.ss_sp = NULL, .ss_flags = SS_DISABLE, .ss_size = 0};
  sigaltstack(&ss, NULL);
  munmap(_sppc_bt_altstack, _sppc_bt_altstack_size);
  _sppc_bt_altstack = NULL;
  _sppc_bt_altstack_size = 0;
}

_gnu_cold
_sppc_inline void _sppc_bt_install(void) {
  static const int signals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGTRAP, SIGABRT};
  const size_t nsignals = sizeof signals / sizeof *signals;

  // A setuid/setgid process trusts nothing in its environment, and does not
  // print its addresses to whoever started it: no backtrace there, whatever
  // SPP_BACKTRACE says, and the variable is not even read.
  const bool secure = _sppc_bt_secure();
  char const *const env = secure ? NULL : getenv("SPP_BACKTRACE");
  _sppc_bt_enabled = !secure && (env == NULL || strcmp(env, "0") != 0);
  if (secure) { _sppc_bt_off_note = "note: backtraces are off in a setuid/setgid process\n"; }

  _sppc_bt_prepare();
  _sppc_bt_overflow_up(true); // sppc_init runs on the main thread
  _sppc_bt_altstack_up();
  pthread_atfork(NULL, NULL, _sppc_bt_altstack_after_fork);

  struct sigaction sa = {0};
  sa.sa_sigaction = _sppc_bt_handler;
  // Not "SA_RESETHAND": a second thread faulting would then take the default
  // action and end the process mid-report. The fatal signals are blocked while
  // the handler runs instead, so one raised inside it still ends the process.
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  sigemptyset(&sa.sa_mask);
  for (size_t i = 0; i < nsignals; ++i) {
    sigaddset(&sa.sa_mask, signals[i]);
  }

  // Only over the default action: a sanitizer or a debugging harness that
  // has put its own handler in place keeps it. Set, then put back where
  // there was one, so the usual case (none) is one call a signal, not a
  // read then a set (three calls each for SIGABRT, which glibc brackets
  // with signal masks).
  for (size_t i = 0; i < nsignals; ++i) {
    struct sigaction old;
    if (sigaction(signals[i], &sa, &old) != 0) { continue; }
    if ((old.sa_flags & SA_SIGINFO) || old.sa_handler != SIG_DFL) { sigaction(signals[i], &old, NULL); }
  }
}
