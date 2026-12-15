#pragma once

/// Task stacks: mapped from the kernel, with a guard page at the end they
/// grow towards, and a small cache of freed ones so a spawn after an await
/// does not have to map again. On Windows a task's own stack is a fiber's
/// (async/context.h), and these hold only the unsafe stacks of split stacks.

#include <sppc/async/runtime.h>
#if !SPPC_PLATFORM_WINDOWS
  #include <sys/mman.h>
  #include <unistd.h>
#endif

/// The page size. Reads no runtime state, so any thread can ask, whether or
/// not it has started the runtime.
_gnu_inline
size_t _sppc_page_size(void) {
#if SPPC_PLATFORM_WINDOWS
  SYSTEM_INFO info;
  GetSystemInfo(&info);
  return (size_t)info.dwPageSize;
#else
  return (size_t)sysconf(_SC_PAGESIZE);
#endif
}

/// The page size, kept in the runtime for the stack allocator's own use.
/// Default against the "sppc page size" if it hasn't been set yet.
_gnu_inline
size_t _gt_page(void) {
  if (_sppc_unlikely(!_gt_R.page)) { _gt_R.page = _sppc_page_size(); }
  return _gt_R.page;
}

// ==================== STACK ====================

/// Allocate a stack for a slot. This will be used by the task in that slot.
_gnu_inline
void* _gt_stack_alloc(const size_t size) {
  // If there are leftover stacks (reducing the need for churning free/alloc of
  // whole stacks), reduce the number of caches available and return that stack.
  if (_gt_R.stack_cached && _gt_R.cached_size == size) {
    return _gt_R.stack_cache[--_gt_R.stack_cached];
  }

  // Ensure the page size is set on the runtime, and retrieve it.
  const size_t pg = _gt_page();
#if SPPC_PLATFORM_WINDOWS
  // The guard below the usable region, as below: reserved, never committed.
  // The rest is committed whole: Windows has no lazily backed memory short of
  // a stack's own guard-page growth, so the commit charge is paid up front.
  char *const p = (char*)VirtualAlloc(NULL, size + pg, MEM_RESERVE, PAGE_NOACCESS);
  if (p == NULL) { return NULL; }
  if (VirtualAlloc(p + pg, size, MEM_COMMIT, PAGE_READWRITE) == NULL) {
    VirtualFree(p, 0, MEM_RELEASE);
    return NULL;
  }
  return p + pg;
#else
  // The guard goes at the low end, the end a stack grows towards, so running
  // off the bottom of one lands on nothing mapped rather than on the task whose
  // stack the allocator happened to put below it. The usable region therefore
  // starts one page in, and that, not the mapping, is what the caller is given.
  const size_t total = size + pg;
  void *const p = mmap(NULL, total, PROT_NONE, GT_MAP_FLAGS, -1, 0);
  if (p == MAP_FAILED) { return NULL; }
  if (mprotect((char*)p + pg, size, PROT_READ | PROT_WRITE) != 0) {
    munmap(p, total);
    return NULL;
  }
  return (char*)p + pg;
#endif
}

/// Hand a stack straight back to the kernel, guard page included.
_gnu_inline
void _gt_stack_unmap(void *usable, const size_t size) {
  const size_t pg = _gt_page();
#if SPPC_PLATFORM_WINDOWS
  (void)size;
  VirtualFree((char*)usable - pg, 0, MEM_RELEASE);
#else
  munmap((char*)usable - pg, size + pg);
#endif
}

_gnu_inline
void _gt_stack_free(void *usable, const size_t size) {
  if (usable == NULL) { return; }
  if (_gt_R.stack_cached < GT_STACK_CACHE &&
    (_gt_R.stack_cached == 0 || _gt_R.cached_size == size)) {
    _gt_R.cached_size = size;
    _gt_R.stack_cache[_gt_R.stack_cached++] = usable;
    return;
  }
  _gt_stack_unmap(usable, size);
}

