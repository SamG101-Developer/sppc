#pragma once

/// Crash reporting's format half where executables are ELF: Linux and
/// FreeBSD. Frames come from glibc's or FreeBSD's "backtrace" (libunwind on
/// musl), and names from each loaded object's own symbol table, read from its
/// file. The signal half is backtrace/posix.h.

#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <sppc/config.h>
#include <sppc/backtrace/common.h>
#include <dlfcn.h>
#include <elf.h>
#if defined(__GLIBC__) || SPPC_KERNEL_FREEBSD
  #include <execinfo.h>
#else
  #define UNW_LOCAL_ONLY
  #include <libunwind.h>
#endif
#include <fcntl.h>
#include <limits.h>
#include <link.h>
#include <signal.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/ucontext.h>

#define _SPPC_BT_MAX_OBJECTS 16

/// One loaded object's symbol table, mapped from its file on
/// first use and kept for the rest of the (short) life of the
/// process.
typedef struct {
  void const *fbase;
  uintptr_t bias;
  ElfW(Sym) const *syms;
  size_t nsyms;
  char const *strtab;
  size_t strtab_size;
  // The addresses of the object's control-flow-integrity traps
  // (".kcfi_traps"): one 32-bit offset per trap, from the entry
  // to the trap instruction. None without the section.
  char const *cfi_traps;
  uintptr_t cfi_traps_vaddr;
  size_t ncfi_traps;
} _sppc_bt_object;

// Defined once, in sppc.c, as for the state in backtrace/common.h.
extern _sppc_bt_object _sppc_bt_objects[_SPPC_BT_MAX_OBJECTS];
extern size_t _sppc_bt_nobjects;
extern void const *_sppc_bt_exe_base;
#if SPPC_KERNEL_FREEBSD
/// The executable's own file. FreeBSD mounts no "/proc" by default, so the
/// path is read from the aux vector before any handler can need it.
extern char _sppc_bt_exe_path[PATH_MAX];
#endif

// ==================== SYMBOLS ====================

/// Map the file at @p path and point @p obj at its symbol
/// table: ".symtab" if the file has one, ".dynsym" if it
/// has been stripped. A file that cannot be read or does
/// not look like ELF leaves @p obj with no symbols, and
/// every lookup in it then falls back to "dladdr".
_gnu_cold
_sppc_inline void _sppc_bt_load(_sppc_bt_object *obj, char const *path) {
  // Open the file, and check that it is a valid file and
  // its size is valid for the format. Simple guards to
  // prevent errors in reporting backtraces.
  const int fd = open(path, O_RDONLY | O_CLOEXEC);
  if (fd < 0) { return; }
  struct stat st;
  if (fstat(fd, &st) != 0 || (size_t)st.st_size < sizeof(ElfW(Ehdr))) {
    close(fd);
    return;
  }

  // Map the file into memory directly, and close the fd.
  // From this point, the file is not needed. Handle a failed
  // mmap too.
  const size_t size = (size_t)st.st_size;
  char const *const map = (char const*)mmap(NULL, size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (map == MAP_FAILED) { return; }

  // Check the magic bytes are correct, the program header
  // offset + byte len + addr size fits within the file size,
  // and the same for the section header too.
  ElfW(Ehdr) const *const eh = (ElfW(Ehdr) const*)map;
  if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0) { return; }
  if (eh->e_phoff + eh->e_phnum * sizeof(ElfW(Phdr)) > size) { return; }
  if (eh->e_shoff == 0 || eh->e_shoff + eh->e_shnum * sizeof(ElfW(Shdr)) > size) { return; }

  // "dladdr" reports where the ELF header is mapped. Its
  // link-time address is that of the segment starting at file
  // offset 0: zero for a PIE or a shared object, the fixed
  // load address for anything else. Set up program header.
  ElfW(Phdr) const *const ph = (ElfW(Phdr) const*)(map + eh->e_phoff);
  uintptr_t header_vaddr = (uintptr_t)0;
  for (size_t i = 0; i < eh->e_phnum; ++i) {
    if (ph[i].p_type == PT_LOAD && ph[i].p_offset == 0) {
      header_vaddr = ph[i].p_vaddr;
      break;
    }
  }
  obj->bias = (uintptr_t)obj->fbase - header_vaddr;

  // Setup the section header, using the symbol table and
  // dynamic symbol table.
  ElfW(Shdr) const *const sh = (ElfW(Shdr) const*)(map + eh->e_shoff);

  // The compiler's record of where its control-flow-integrity
  // checks trap, found by name.
  if (eh->e_shstrndx < eh->e_shnum && sh[eh->e_shstrndx].sh_offset + sh[eh->e_shstrndx].sh_size <= size) {
    ElfW(Shdr) const *const names = &sh[eh->e_shstrndx];
    for (size_t i = 0; i < eh->e_shnum; ++i) {
      if (sh[i].sh_name >= names->sh_size || sh[i].sh_offset + sh[i].sh_size > size) { continue; }
      if (strncmp(map + names->sh_offset + sh[i].sh_name, ".kcfi_traps", names->sh_size - sh[i].sh_name) != 0) {
        continue;
      }
      obj->cfi_traps = map + sh[i].sh_offset;
      obj->cfi_traps_vaddr = sh[i].sh_addr;
      obj->ncfi_traps = sh[i].sh_size / sizeof(int32_t);
      break;
    }
  }

  for (size_t t = 0; t < 2; ++t) {
    static const unsigned table_types[] = {SHT_SYMTAB, SHT_DYNSYM};
    const unsigned wanted = table_types[t];
    for (size_t i = 0; i < eh->e_shnum; ++i) {
      if (sh[i].sh_type != wanted || sh[i].sh_entsize != sizeof(ElfW(Sym))) { continue; }
      if (sh[i].sh_link >= eh->e_shnum) { continue; }
      ElfW(Shdr) const *const str = &sh[sh[i].sh_link];
      if (sh[i].sh_offset + sh[i].sh_size > size || str->sh_offset + str->sh_size > size) { continue; }
      obj->syms = (ElfW(Sym) const*)(map + sh[i].sh_offset);
      obj->nsyms = sh[i].sh_size / sizeof(ElfW(Sym));
      obj->strtab = map + str->sh_offset;
      obj->strtab_size = str->sh_size;
      return;
    }
  }
}

_gnu_cold
_sppc_inline _sppc_bt_object* _sppc_bt_object_for(Dl_info const *info) {
  for (size_t i = 0; i < _sppc_bt_nobjects; ++i) {
    if (_sppc_bt_objects[i].fbase == info->dli_fbase) { return &_sppc_bt_objects[i]; }
  }
  if (_sppc_bt_nobjects == _SPPC_BT_MAX_OBJECTS) { return NULL; }

  // The executable is found through "/proc/self/exe" (FreeBSD: the path the
  // kernel gave it), because the name the loader records for it is
  // "argv[0]", which can be relative or anything.
  _sppc_bt_object *const obj = &_sppc_bt_objects[_sppc_bt_nobjects++];
  obj->fbase = info->dli_fbase;
  const bool is_exe = info->dli_fbase == _sppc_bt_exe_base || info->dli_fname == NULL || info->dli_fname[0] != '/';
#if SPPC_KERNEL_FREEBSD
  char const *const exe = _sppc_bt_exe_path;
#else
  char const *const exe = "/proc/self/exe";
#endif
  _sppc_bt_load(obj, is_exe ? exe : info->dli_fname);
  return obj;
}

/// Whether @p pc is where a control-flow-integrity check traps (KCFI), as the
/// compiler records in its object's ".kcfi_traps". Each entry is the offset from
/// itself to the trap instruction, which is where the signal reports the fault.
_gnu_cold
_sppc_inline bool _sppc_bt_is_cfi_trap(void const *pc) {
  Dl_info info;
  if (dladdr(pc, &info) == 0) { return false; }
  _sppc_bt_object const *const obj = _sppc_bt_object_for(&info);
  if (obj == NULL || obj->cfi_traps == NULL) { return false; }

  const uintptr_t at = (uintptr_t)pc - obj->bias;
  for (size_t i = 0; i < obj->ncfi_traps; ++i) {
    int32_t offset;
    memcpy(&offset, obj->cfi_traps + i * sizeof offset, sizeof offset);
    if (obj->cfi_traps_vaddr + i * sizeof offset + (uintptr_t)(intptr_t)offset == at) { return true; }
  }
  return false;
}

/// Whether a SIGILL's context is a branch-target fault (BTI): an indirect
/// branch reached an instruction that is not a landing pad in guarded code.
/// The processor keeps the branch's type for it ("BTYPE", bits 10 and 11 of
/// the saved processor state); no other illegal instruction is taken with one
/// set, as any instruction completing clears it. AArch64 only.
_gnu_cold
_sppc_inline bool _sppc_bt_is_bti_fault(void const *uctx) {
#if SPPC_ARCH_ARM64 && SPPC_KERNEL_FREEBSD
  return ((((ucontext_t const*)uctx)->uc_mcontext.mc_gpregs.gp_spsr >> 10) & 3U) != 0;
#elif SPPC_ARCH_ARM64
  return ((((ucontext_t const*)uctx)->uc_mcontext.pstate >> 10) & 3U) != 0;
#else
  (void)uctx;
  return false;
#endif
}

/// Whether a SIGILL at "pc" is a return address failing authentication
/// (pac-ret): with FEAT_FPAC the authenticating instruction itself faults
/// ("autiasp", "autibsp", "retaa" or "retab"). Without it the address only
/// comes back poisoned, and the return to it faults as any wild jump does, so
/// that is reported as the SIGSEGV it is. AArch64 only. Instructions are
/// always little-endian, whatever the data's order.
_gnu_cold
_sppc_inline bool _sppc_bt_is_pac_fault(void const *pc) {
#if SPPC_ARCH_ARM64
  unsigned char b[4];
  memcpy(b, pc, sizeof b);
  const uint32_t insn = (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
  return insn == 0xd50323bfU || insn == 0xd50323ffU || insn == 0xd65f0bffU || insn == 0xd65f0fffU;
#else
  (void)pc;
  return false;
#endif
}

/// Where a function symbol's code starts, as a link-time address. On ELFv1
/// (big-endian ppc64) the symbol is a descriptor in ".opd" instead, whose
/// first word is the code's run-time address; every function has one, so the
/// read stays in the object's mapped ".opd".
_gnu_cold
_sppc_inline uintptr_t _sppc_bt_sym_code(_sppc_bt_object const *obj, ElfW(Sym) const *s) {
#if SPPC_ABI_PPC64_ELFV1
  return (uintptr_t)*(uint64_t const*)(obj->bias + s->st_value) - obj->bias;
#else
  (void)obj;
  return s->st_value;
#endif
}

/// Name the function containing @p lookup_pc, and give its start as a run-time
/// address. Falls back to the nearest exported symbol, and then to nothing.
_gnu_cold
_sppc_inline char const* _sppc_bt_resolve(void const *lookup_pc, uintptr_t *out_start, char const **out_object) {
  Dl_info info;
  if (dladdr(lookup_pc, &info) == 0) { return NULL; }
  *out_object = info.dli_fname;

  _sppc_bt_object *const obj = _sppc_bt_object_for(&info);
  if (obj != NULL && obj->syms != NULL) {
    const uintptr_t addr = (uintptr_t)lookup_pc - obj->bias;
    ElfW(Sym) const *best = (ElfW(Sym) const*)NULL;
    uintptr_t best_code = 0;
    for (size_t i = 0; i < obj->nsyms; ++i) {
      ElfW(Sym) const *const s = &obj->syms[i];
      const int type = ELF64_ST_TYPE(s->st_info);
      if ((type != STT_FUNC && type != STT_GNU_IFUNC) || s->st_shndx == SHN_UNDEF) { continue; }
      if (s->st_name >= obj->strtab_size) { continue; }
      const uintptr_t code = _sppc_bt_sym_code(obj, s);
      if (code > addr) { continue; }
      if (addr < code + s->st_size) {
        best = s;
        best_code = code;
        break;
      }
      if (s->st_size == 0 && (best == NULL || code > best_code)) {
        best = s;
        best_code = code;
      }
    }
    if (best != NULL) {
      *out_start = best_code + obj->bias;
      return obj->strtab + best->st_name;
    }
  }

  if (info.dli_sname == NULL) { return NULL; }
  *out_start = (uintptr_t)info.dli_saddr;
  return info.dli_sname;
}

// ==================== STACK ====================

_gnu_cold
_sppc_inline bool _sppc_bt_secure(void) {
#if SPPC_KERNEL_FREEBSD
  return issetugid() != 0;
#else
  return getauxval(AT_SECURE) != 0;
#endif
}

#if SPPC_KERNEL_FREEBSD
/// The executable's program headers: those of the first object loaded, as
/// FreeBSD's aux vector does not give them out ("AT_PHDR").
_gnu_cold
_sppc_inline int _sppc_bt_first_phdr(struct dl_phdr_info *info, const size_t size, void *out) {
  (void)size;
  *(void const**)out = info->dlpi_phdr;
  return 1;
}
#endif

/// The first walk loads what it needs (glibc's "backtrace" loads libgcc_s),
/// which allocates. Done here, the handler never has to. The executable's
/// base is noted too, so its symbols are read from "/proc/self/exe" rather
/// than from whatever argv[0] was.
_gnu_cold
_sppc_inline void _sppc_bt_prepare(void) {
  void *warm[1];
  _sppc_bt_frames(warm, 1, NULL);

#if SPPC_KERNEL_FREEBSD
  if (elf_aux_info(AT_EXECPATH, _sppc_bt_exe_path, sizeof _sppc_bt_exe_path) != 0) { _sppc_bt_exe_path[0] = '\0'; }
  void const *phdr = NULL;
  dl_iterate_phdr(_sppc_bt_first_phdr, &phdr);
#else
  void const *const phdr = (void const*)getauxval(AT_PHDR);
#endif
  Dl_info exe;
  if (dladdr(phdr, &exe) != 0) { _sppc_bt_exe_base = exe.dli_fbase; }
}

#if SPPC_KERNEL_FREEBSD && SPPC_ARCH_ARM64
/// Copy a frame record if the pages it is on are mapped ("mincore" fails on
/// those that are not, without faulting). A chain only climbs from the
/// faulting frame's, through the stack that ran it, so a guard page (mapped,
/// but not readable) is never reached unless the chain itself is broken.
_gnu_cold
_sppc_inline bool _sppc_bt_read_frame(const uintptr_t fp, uintptr_t out[2]) {
  const uintptr_t page = (uintptr_t)getpagesize();
  const uintptr_t first = fp & ~(page - 1), last = (fp + 2 * sizeof(uintptr_t) - 1) & ~(page - 1);
  char vec[2];
  if (mincore((void const*)first, (size_t)(last - first + page), vec) != 0) { return false; }
  memcpy(out, (void const*)fp, 2 * sizeof(uintptr_t));
  return true;
}
#endif

/// glibc's and FreeBSD's unwinders read each frame's unwind tables, and step
/// through a signal frame into the code it interrupted, so the context is not
/// needed. FreeBSD's arm64 signal trampoline has no unwind tables, so there a
/// fault's walk starts from its registers instead: the frame records, as on
/// Darwin.
_gnu_cold
_sppc_inline size_t _sppc_bt_frames(void **frames, const size_t max, void const *uctx) {
#if SPPC_KERNEL_FREEBSD && SPPC_ARCH_ARM64
  if (uctx != NULL) {
    struct gpregs const *const r = &((ucontext_t const*)uctx)->uc_mcontext.mc_gpregs;
    return _sppc_bt_walk_records(frames, max, _sppc_bt_strip((uintptr_t)r->gp_elr), _sppc_bt_strip((uintptr_t)r->gp_lr),
                                 (uintptr_t)r->gp_x[29]);
  }
#endif
#if defined(__GLIBC__) || SPPC_KERNEL_FREEBSD
  (void)uctx;
  const int n = backtrace(frames, (int)max);
  return n > 0 ? (size_t)n : (size_t)0;
#elif SPPC_ARCH_HEXAGON
  // LLVM's libunwind, as GNU's has no Hexagon. Its context is its own, not a
  // ucontext_t, so a fault's walk starts as one from here, and is then given
  // the registers the signal interrupted. The pc goes last, as setting it is
  // what looks up the unwind tables to step with.
  unw_context_t context;
  unw_cursor_t cursor;
  unw_getcontext(&context);
  if (unw_init_local(&cursor, &context) != UNW_ESUCCESS) { return (size_t)0; }
  if (uctx != NULL) {
    mcontext_t const *const regs = &((ucontext_t const*)uctx)->uc_mcontext;
    _Static_assert(offsetof(mcontext_t, r31) == 31 * sizeof regs->r0, "sppc: r0-r31 are not in order");
    for (int i = 0; i < 32; ++i) {
      unw_word_t value;
      memcpy(&value, (char const*)regs + (size_t)i * sizeof value, sizeof value);
      unw_set_reg(&cursor, UNW_HEXAGON_R0 + i, value);
    }
    unw_set_reg(&cursor, UNW_REG_IP, regs->pc);
  }
  size_t n = (size_t)0;
  do {
    unw_word_t ip;
    if (unw_get_reg(&cursor, UNW_REG_IP, &ip) != UNW_ESUCCESS || ip == 0) { break; }
    frames[n++] = (void*)(uintptr_t)ip;
  }
  while (n < max && unw_step(&cursor) > 0);
  return n;
#else
  // musl has no "backtrace", and the libgcc built for it cannot step through
  // a signal frame. libunwind starts a fault's walk from the signal's own
  // context instead, at the instruction that faulted, and any other walk
  // from here. Its context is a ucontext_t, or on AArch64 Linux the front of
  // one (__reserved cut to the FP/SIMD record, which the kernel puts first),
  // so a signal's is handed in by copying as much as it holds.
  _Static_assert(sizeof(unw_context_t) <= sizeof(ucontext_t), "sppc: libunwind's context is not a ucontext_t");
  _Static_assert(offsetof(unw_context_t, uc_mcontext) == offsetof(ucontext_t, uc_mcontext),
                 "sppc: libunwind's context is not a ucontext_t");
  unw_context_t context;
  unw_cursor_t cursor;
  if (uctx != NULL) {
    memcpy(&context, uctx, sizeof context);
    if (unw_init_local2(&cursor, &context, UNW_INIT_SIGNAL_FRAME) < 0) { return (size_t)0; }
  }
  else {
    unw_getcontext(&context);
    if (unw_init_local(&cursor, &context) < 0) { return (size_t)0; }
  }
  size_t n = (size_t)0;
  do {
    unw_word_t ip;
    // A zero return address is the outermost frame's: past it, a frame
    // without unwind tables (musl's own start) is only guessed at.
    if (unw_get_reg(&cursor, UNW_REG_IP, &ip) < 0 || ip == 0) { break; }
    frames[n++] = (void*)(uintptr_t)ip;
  }
  while (n < max && unw_step(&cursor) > 0);
  return n;
#endif
}

_gnu_cold
_sppc_inline void const* _sppc_bt_context_pc(void const *uctx) {
  ucontext_t const *const uc = (ucontext_t const*)uctx;
#if SPPC_KERNEL_FREEBSD && SPPC_ARCH_X86_64
  return (void const*)(uintptr_t)uc->uc_mcontext.mc_rip;
#elif SPPC_KERNEL_FREEBSD && SPPC_ARCH_ARM64
  return (void const*)(uintptr_t)uc->uc_mcontext.mc_gpregs.gp_elr;
#elif SPPC_ARCH_X86_64
  return (void const*)(uintptr_t)uc->uc_mcontext.gregs[REG_RIP];
#elif SPPC_ARCH_ARM64
  return (void const*)uc->uc_mcontext.pc;
#elif SPPC_ARCH_S390X
  return (void const*)uc->uc_mcontext.psw.addr;
#elif SPPC_ARCH_X86
  return (void const*)uc->uc_mcontext.gregs[REG_EIP];
#elif SPPC_ARCH_PPC64
  return (void const*)uc->uc_mcontext.gp_regs[32]; // PT_NIP
#elif SPPC_ARCH_PPC
  return (void const*)uc->uc_mcontext.uc_regs->gregs[32]; // PT_NIP
#elif SPPC_ARCH_RISCV64
  return (void const*)uc->uc_mcontext.__gregs[REG_PC];
#elif SPPC_ARCH_ARM
  return (void const*)uc->uc_mcontext.arm_pc;
#elif SPPC_ARCH_MIPS || SPPC_ARCH_MIPS64
  return (void const*)(uintptr_t)uc->uc_mcontext.pc;
#elif SPPC_ARCH_LOONGARCH64
  return (void const*)uc->uc_mcontext.__pc;
#elif SPPC_ARCH_M68K
  return (void const*)(uintptr_t)uc->uc_mcontext.gregs[R_PC];
#elif SPPC_ARCH_HEXAGON
  return (void const*)(uintptr_t)uc->uc_mcontext.pc;
#elif SPPC_ARCH_SPARC64
  // Linux hands a sparc64 handler the kernel's sigcontext, not a
  // ucontext_t, whatever the declaration says.
  (void)uc;
  return (void const*)(uintptr_t)((struct sigcontext const*)uctx)->sigc_regs.tpc;
#else
  (void)uc;
  return NULL;
#endif
}
