#pragma once

/// The parts of crash reporting that do not depend on the platform: the
/// report buffer and the async-signal-safe formatting that fills it, the
/// backtrace printed from it, and the start of a failure's report. Windows'
/// needs only the stderr it is written to and the wait of a second failure
/// told apart. Each platform's format file (elf.h, macho.h, pe.h) supplies
/// what the backtrace stands on:
///
///   _sppc_bt_frames       the return addresses on the stack
///   _sppc_bt_resolve      a pc's function and object
///
/// A frame's source lines come from a table the program carries, the same on
/// every platform (SOURCE LINES).

#include <sppc/config.h>
#include <sppc/macros.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#if !SPPC_PLATFORM_WINDOWS
  #include <unistd.h>
#endif

// Defined once, in sppc.c: a header-level "static" would give every file that
// includes this its own copy of the state, and an inline function may not
// refer to one at all.
extern bool _sppc_bt_enabled;
extern char const *_sppc_bt_off_note;
extern _sppc_atomic_flag _sppc_bt_busy;

// ==================== OUTPUT ====================

// The report is built up here and written in one call, so that other threads
// still printing cannot land between its pieces. Only the first fatal signal
// reports ("_sppc_bt_busy"), so one static buffer is enough; a report longer
// than it is cut off rather than split.
#define _SPPC_BT_BUF_SIZE (64 * 1024)
extern char _sppc_bt_buf[_SPPC_BT_BUF_SIZE];
extern size_t _sppc_bt_len;

_gnu_cold
_sppc_inline void _sppc_bt_put_n(char const *s, const size_t n) {
  const size_t room = sizeof _sppc_bt_buf - _sppc_bt_len;
  const size_t take = n < room ? n : room;
  memcpy(_sppc_bt_buf + _sppc_bt_len, s, take);
  _sppc_bt_len += take;
}

_gnu_cold
_sppc_inline void _sppc_bt_put(char const *s) {
  _sppc_bt_put_n(s, strlen(s));
}

/// An s++ symbol ends in "$h" and a 16 hex digit hash of its signature, which
/// keeps overloads apart but is noise in a backtrace. Anything else is printed
/// whole.
_gnu_cold
_sppc_inline void _sppc_bt_put_symbol(char const *name) {
  const size_t n = strlen(name);
  if (n >= 18 && name[n - 18] == '$' && name[n - 17] == 'h') {
    bool all_hex = true;
    for (size_t i = n - 16; i < n; ++i) {
      const char c = name[i];
      all_hex = all_hex && ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'));
    }
    if (all_hex) {
      _sppc_bt_put_n(name, n - 18);
      return;
    }
  }
  _sppc_bt_put(name);
}

_gnu_cold
_sppc_inline void _sppc_bt_flush(void) {
  size_t done = (size_t)0;
  while (done < _sppc_bt_len) {
#if SPPC_PLATFORM_WINDOWS
    // The standard error handle, which fd 2 sets (platform/windows.h).
    DWORD w = 0;
    if (!WriteFile(GetStdHandle(STD_ERROR_HANDLE), _sppc_bt_buf + done, (DWORD)(_sppc_bt_len - done), &w, NULL) || w == 0) { break; }
#else
    const ssize_t w = write(STDERR_FILENO, _sppc_bt_buf + done, _sppc_bt_len - done);
    if (w < 0 && errno == EINTR) { continue; }
    if (w <= 0) { break; }
#endif
    done += (size_t)w;
  }
  _sppc_bt_len = 0;
}

_gnu_cold
_sppc_inline void _sppc_bt_put_hex(uintptr_t v) {
  char buf[2 + 2 * sizeof v + 1];
  size_t i = sizeof buf - 1;
  buf[i] = '\0';
  do {
    buf[--i] = "0123456789abcdef"[v & 0xf];
    v >>= 4;
  }
  while (v != 0);
  buf[--i] = 'x';
  buf[--i] = '0';
  _sppc_bt_put(buf + i);
}

_gnu_cold
_sppc_inline void _sppc_bt_put_dec(uint64_t v) {
  char buf[21];
  size_t i = sizeof buf - 1;
  buf[i] = '\0';
  do {
    buf[--i] = (char)('0' + v % 10);
    v /= 10;
  }
  while (v != 0);
  _sppc_bt_put(buf + i);
}

// ==================== SOURCE LINES ====================

// The program's source lines: a table the compiler builds from its debug info
// and links into the program ("[binary.debug] info" in spp), handed over by
// "sppc_set_source_lines" before the program starts. A frame is looked up by
// its function's symbol name, as "_sppc_bt_resolve" gives it, and its offset
// into it, so nothing in the table is an address and nothing relocates it.
//
// Version 1. Every field is in the target's byte order, and the table is
// 8-byte aligned. The compiler writes it (spp's "spp.codegen.llvm_lines"), so
// a change here is a new version there too.
//   header     the magic, the version, and the count of each array below
//   functions  one per function: the 64-bit FNV-1a hash of its symbol name,
//              and its ranges; sorted by hash
//   ranges     each function's, sorted by offset: where in it a range starts,
//              and the innermost frame of the code there, or none; a range
//              runs to the next, the last to the function's end
//   frames     a place in the source: its function's name, its file, line and
//              column, and the frame it was inlined into, or none; a chain
//              ends at the function the code is in
//   strings    NUL-terminated; names and files are offsets into them

#define _SPPC_LINES_MAGIC 0x4c505053u // "SPPL", read little-endian
#define _SPPC_LINES_VERSION 1u
#define _SPPC_LINES_NONE 0xffffffffu

// A chain longer than any inlining is a table gone wrong, not a deep one.
#define _SPPC_LINES_MAX_DEPTH 64

typedef struct {
  uint32_t magic;
  uint32_t version;
  uint32_t n_functions;
  uint32_t n_ranges;
  uint32_t n_frames;
  uint32_t strings_size;
} _sppc_lines_header;

typedef struct {
  uint64_t hash;
  uint32_t first_range;
  uint32_t n_ranges;
} _sppc_lines_function;

typedef struct {
  uint32_t offset;
  uint32_t frame;
} _sppc_lines_range;

typedef struct {
  uint32_t name;
  uint32_t file;
  uint32_t line;
  uint32_t column;
  uint32_t inlined_into;
} _sppc_lines_frame;

// Set once, before the program's own code runs ("sppc_set_source_lines").
extern void const *_sppc_bt_lines;

/// The 64-bit FNV-1a hash of a symbol name, as the compiler keys the table.
_gnu_cold
_sppc_inline uint64_t _sppc_bt_lines_hash(char const *name) {
  uint64_t h = 0xcbf29ce484222325ull;
  for (; *name != '\0'; ++name) {
    h ^= (uint8_t)*name;
    h *= 0x100000001b3ull;
  }
  return h;
}

/// Put the table's string at "at", stopping at its NUL or at the end of the
/// strings, whichever comes first.
_gnu_cold
_sppc_inline void _sppc_bt_put_lines_string(
  char const *strings, const uint32_t size, const uint32_t at) {
  uint32_t end = at;
  while (end < size && strings[end] != '\0') { ++end; }
  _sppc_bt_put_n(strings + at, (size_t)(end - at));
}

/// Print where in the source "offset" into the function named "name" is: a
/// line per frame, innermost first, down to the function's own. Nothing for a
/// function the table does not have, or with no table, or one of a version
/// this runtime does not read. Every index is checked before it is followed:
/// this runs in a crash, and must not make another.
_gnu_cold
_sppc_inline void _sppc_bt_put_lines(char const *name, const uintptr_t offset) {
  _sppc_lines_header const *const h = (_sppc_lines_header const*)_sppc_bt_lines;
  if (h == NULL || h->magic != _SPPC_LINES_MAGIC || h->version != _SPPC_LINES_VERSION) { return; }
  _sppc_lines_function const *const functions = (_sppc_lines_function const*)(h + 1);
  _sppc_lines_range const *const ranges = (_sppc_lines_range const*)(functions + h->n_functions);
  _sppc_lines_frame const *const frames = (_sppc_lines_frame const*)(ranges + h->n_ranges);
  char const *const strings = (char const*)(frames + h->n_frames);

  // The function, by its name's hash.
  const uint64_t hash = _sppc_bt_lines_hash(name);
  uint32_t lo = 0, hi = h->n_functions;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    if (functions[mid].hash < hash) { lo = mid + 1; }
    else { hi = mid; }
  }
  if (lo == h->n_functions || functions[lo].hash != hash) { return; }
  _sppc_lines_function const *const fn = &functions[lo];
  if (fn->first_range > h->n_ranges || fn->n_ranges > h->n_ranges - fn->first_range) { return; }

  // The last range starting at or before the offset.
  _sppc_lines_range const *const own = ranges + fn->first_range;
  uint32_t r_lo = 0, r_hi = fn->n_ranges;
  while (r_lo < r_hi) {
    const uint32_t mid = r_lo + (r_hi - r_lo) / 2;
    if (own[mid].offset <= offset) { r_lo = mid + 1; }
    else { r_hi = mid; }
  }
  if (r_lo == 0) { return; }

  // The frames, innermost first. An inlined one names the function it is in,
  // which has no frame of its own on the stack; the last is the function the
  // frame's line above already named.
  uint32_t at = own[r_lo - 1].frame;
  for (int depth = 0; at < h->n_frames && depth < _SPPC_LINES_MAX_DEPTH; ++depth) {
    _sppc_lines_frame const *const f = &frames[at];
    if (f->file >= h->strings_size) { return; }
    _sppc_bt_put("          at ");
    _sppc_bt_put_lines_string(strings, h->strings_size, f->file);
    _sppc_bt_put(":");
    _sppc_bt_put_dec(f->line);
    if (f->column != 0) {
      _sppc_bt_put(":");
      _sppc_bt_put_dec(f->column);
    }
    if (f->inlined_into != _SPPC_LINES_NONE && f->name < h->strings_size) {
      _sppc_bt_put("  (inlined ");
      _sppc_bt_put_lines_string(strings, h->strings_size, f->name);
      _sppc_bt_put(")");
    }
    _sppc_bt_put("\n");
    at = f->inlined_into;
  }
}

/// Hand the runtime the program's source-line table (above), from which its
/// crash reports name each frame's file and line. The compiler's C entry
/// point calls it first, when the program has one. NULL, or a table of a
/// version this runtime does not read, leaves reports without lines.
_gnu_inline
_sppc_api void sppc_set_source_lines(void const *table) {
  _sppc_bt_lines = table;
}

// ==================== BACKTRACE ====================

#define _SPPC_BT_MAX_FRAMES 128

/// The return addresses on the stack, the first "max" of them: from the
/// fault's context "uctx", or from the caller where it is NULL.
_sppc_inline size_t _sppc_bt_frames(void **frames, size_t max, void const *uctx);

/// The function "lookup_pc" is in, its start in "out_start", and the file of
/// the object it is in ("out_object"); NULL where there is no name for it.
_sppc_inline char const* _sppc_bt_resolve(void const *lookup_pc, uintptr_t *out_start, char const **out_object);

#if SPPC_KERNEL_DARWIN || (SPPC_KERNEL_FREEBSD && SPPC_ARCH_ARM64)
/// An address with any pointer-authentication bits taken off: a return
/// address saved by Darwin's system libraries (built arm64e) is signed even in
/// a plain arm64 process, and so is every one pac-ret code saves (sppc's own
/// AArch64 ELF build). "xpaclri" strips x30 in place, and is in the hint
/// space, so it does nothing on a core without pointer authentication.
_gnu_cold
_sppc_inline uintptr_t _sppc_bt_strip(uintptr_t addr) {
#if SPPC_ARCH_ARM64
  register uintptr_t x30 __asm__("x30") = addr;
  __asm__("hint #7" : "+r"(x30)); // xpaclri
  return x30;
#else
  return addr;
#endif
}

/// Copy the frame record at "fp" (the saved frame pointer, then the return
/// address) without faulting where it is not mapped: the chain being walked
/// may be what the crash broke. Each platform's own.
_sppc_inline bool _sppc_bt_read_frame(uintptr_t fp, uintptr_t out[2]);

/// Walk the frame records from a fault's registers, where the unwinder cannot
/// step through the signal frame to the code it interrupted: "pc" where the
/// fault happened (none if 0), "lr" the link register (AArch64; 0 where there
/// is none), then each record up the chain from "fp".
_gnu_cold
_sppc_inline size_t _sppc_bt_walk_records(void **frames, const size_t max, const uintptr_t pc, const uintptr_t lr,
                                          uintptr_t fp) {
  size_t n = (size_t)0;
  if (pc != 0 && n < max) { frames[n++] = (void*)pc; }

  // A leaf function, or one stopped before it has saved its frame record,
  // holds its caller's return address only in lr: the chain from fp skips
  // straight to the caller's caller. lr is a frame of its own when it is
  // not that next return address, and not back into the faulting function
  // (where it points once anything called from it has returned).
  if (lr != 0) {
    uintptr_t rec[2];
    const uintptr_t next = _sppc_bt_read_frame(fp, rec) ? _sppc_bt_strip(rec[1]) : (uintptr_t)0;
    uintptr_t pc_start = (uintptr_t)0, lr_start = (uintptr_t)0;
    char const *object;
    char const *const pc_name = _sppc_bt_resolve((void const*)pc, &pc_start, &object);
    char const *const lr_name = _sppc_bt_resolve((void const*)(lr - 1), &lr_start, &object);
    const bool same = pc_name != NULL && lr_name != NULL && pc_start == lr_start;
    if (lr != next && !same && n < max) { frames[n++] = (void*)lr; }
  }

  // Stacks grow down, so each record is above the last; a chain that does
  // not climb is broken, and ends the walk, as does the zero frame pointer
  // the outermost frame of every stack has.
  while (n < max && fp != 0 && fp % sizeof(uintptr_t) == 0) {
    uintptr_t rec[2];
    if (!_sppc_bt_read_frame(fp, rec)) { break; }
    const uintptr_t ret = _sppc_bt_strip(rec[1]);
    if (ret == 0) { break; }
    frames[n++] = (void*)ret;
    if (rec[0] <= fp) { break; }
    fp = rec[0];
  }
  return n;
}
#endif

/// Print the stack from @p first_pc down. @p uctx is the fault's context (a
/// signal's ucontext, a Windows exception's CONTEXT), and NULL for a failure
/// reported by call.
_gnu_cold
_sppc_inline void _sppc_bt_print(void const *uctx, void const *first_pc, const bool walk) {
  // What the report says so far goes out first: the walk below is the one
  // part of it that can itself fault (an unwinder misreading a signal frame,
  // say), and a report cut off there still says what happened. A stack whose
  // control flow is known to have gone wrong (a BTI fault, a failed return
  // address authentication) is not walked at all ("walk" false): an unwinder
  // that authenticates what it reads (libgcc on AArch64) would fault on it
  // again; only the frame that failed is reported.
  _sppc_bt_flush();
  void *frames[_SPPC_BT_MAX_FRAMES];
  const size_t n = walk ? _sppc_bt_frames(frames, _SPPC_BT_MAX_FRAMES, uctx) : (size_t)0;
  const bool first_is_fault = uctx != NULL;

  // Start at "first_pc", dropping the reporter's own frames above it: for a
  // signal, the frame it interrupted, whose address is where the fault
  // happened; for a failure reported by call ("_sppc_bt_fail_end"), the
  // return address into the code that failed. Every return address can sit
  // just past the end of its function when the call was the last thing in it
  // (a call to something that does not return always is), so those are
  // looked up one byte back.
  // A thumb return address has its low bit set, where the unwinder's are
  // the instruction's own; a SPARC one is the call itself, where the
  // unwinder's is where it returns to, 8 bytes on. A fault's is exact.
#if SPPC_ARCH_ARM
  void const *const want = (void const*)((uintptr_t)first_pc & ~(uintptr_t)1);
#elif SPPC_ARCH_SPARC64
  void const *const want = first_is_fault ? first_pc : (void const*)((uintptr_t)first_pc + 8);
#else
  void const *const want = first_pc;
#endif
  size_t start = (size_t)0;
  bool found = false;
  for (size_t i = 0; i < n; ++i) {
    if (frames[i] == want) {
      start = i;
      found = true;
      break;
    }
  }

  // An unwinder that cannot step through the signal frame (qemu's ppc32
  // vdso describes it 16 bytes off) never reaches "want", and what it did
  // find is the reporter's own frames: "want" alone is the honest report.
  size_t count = n;
  if (!found && first_pc != NULL) {
    frames[0] = (void*)(uintptr_t)want;
    count = (size_t)1;
  }

  _sppc_bt_put("stack backtrace:\n");
  for (size_t i = start; i < count; ++i) {
    const uintptr_t pc = (uintptr_t)frames[i];

    // A run of the same return address (a recursion, most of a stack overflow)
    // is printed once, then counted.
    if (i > start && frames[i] == frames[i - 1]) {
      size_t repeats = (size_t)1;
      while (i + 1 < count && frames[i + 1] == frames[i]) {
        ++i;
        ++repeats;
      }
      _sppc_bt_put("      ... repeated ");
      _sppc_bt_put_dec(repeats);
      _sppc_bt_put(repeats == (size_t)1 ? " more time\n" : " more times\n");
      continue;
    }
    const uintptr_t lookup = i == start && first_is_fault && first_pc != NULL ? pc : pc - 1;
    uintptr_t sym_start = (uintptr_t)0;
    char const *object = (char const*)NULL;
    char const *const name = _sppc_bt_resolve((void const*)lookup, &sym_start, &object);

    _sppc_bt_put("  #");
    _sppc_bt_put_dec(i - start);
    _sppc_bt_put(i - start < 10 ? "  " : " ");
    if (name != NULL) {
      _sppc_bt_put_symbol(name);
      _sppc_bt_put("+");
      _sppc_bt_put_hex(pc - sym_start);
    }
    else {
      _sppc_bt_put("?? ");
      _sppc_bt_put_hex(pc);
    }
    if (object != NULL && object[0] != '\0') {
      char const *slash = strrchr(object, '/');
#if SPPC_PLATFORM_WINDOWS
      char const *const back = strrchr(object, '\\');
      if (back != NULL && (slash == NULL || back > slash)) { slash = back; }
#endif
      _sppc_bt_put("  (");
      _sppc_bt_put(slash != NULL ? slash + 1 : object);
      _sppc_bt_put(")");
    }
    _sppc_bt_put("\n");
    if (name != NULL) { _sppc_bt_put_lines(name, lookup - sym_start); }
  }
}

// ==================== FAILURE ====================

/// The status a failure reported by call ends the process with: the one a
/// shell gives a process killed by "SIGABRT", so a script testing for an
/// abort by status still sees one.
#define _SPPC_FAIL_STATUS 134

/// End a report: the backtrace from "first_pc" (as "_sppc_bt_print"), or the
/// note saying backtraces are off, then write it all out.
_gnu_cold
_sppc_inline void _sppc_bt_report(void const *uctx, void const *first_pc, const bool walk) {
  if (_sppc_bt_enabled) { _sppc_bt_print(uctx, first_pc, walk); }
  else { _sppc_bt_put(_sppc_bt_off_note); }
  _sppc_bt_flush();
}

/// Claim the reporter before writing a report: a signal's or an exception's,
/// a failed runtime check, or "sppc_abort". Only the first failure reports.
/// Any other thread arriving waits forever rather than dying, as dying would
/// end the process with the report cut off; the reporter ends it for both.
_gnu_cold
_sppc_inline void _sppc_bt_claim(void) {
  if (_sppc_atomic_flag_test_and_set(&_sppc_bt_busy)) {
#if SPPC_PLATFORM_WINDOWS
    for (;;) { Sleep(INFINITE); }
#else
    for (;;) { pause(); }
#endif
  }
}

// Counted by "sppc_debug_fatal", whose body it is: a function with no body of
// its own could be folded into another empty one (msvc's /OPT:ICF), and a
// breakpoint on it would then stop in both.
extern volatile uint32_t _sppc_bt_fatal_stops;

/// Where a debugger breaks to stop on a failure that ends the process by call
/// (a failed check, "sppc_abort"). Called once the report is written, just
/// before "_exit", with the failing code's frames still on the stack. A signal
/// needs none: a debugger stops on it before the handler runs.
_gnu_noinline _gnu_cold
_sppc_inline _sppc_api void sppc_debug_fatal(void) {
  _sppc_bt_fatal_stops = _sppc_bt_fatal_stops + 1;
}

/// Add a backtrace from "caller_pc", the return address into the code that
/// failed, write the report, stop in "sppc_debug_fatal" for a debugger, and
/// end the process with "_exit": no handler, "atexit" function or stream flush
/// runs, so none can be reached as a gadget from a failure, and nothing is
/// allocated or unwound.
_gnu_cold _gnu_noreturn
_sppc_inline void _sppc_bt_fail_end(void const *caller_pc) {
  _sppc_bt_report(NULL, caller_pc, true);
  sppc_debug_fatal();
  _exit(_SPPC_FAIL_STATUS);
}
