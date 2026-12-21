// The one file that emits the library. Every function the headers define is
// inline, and "_SPPC_EMIT" makes each of them "extern inline" here
// ("_sppc_inline", macros.h): the external definition the library exports, or
// calls where the compiler did not inline it. So no function is declared
// again below; this file holds only the state the headers declare "extern",
// every platform's first and then each platform's own. On Windows
// "_sppc_api" is "dllexport" only here.
#define _SPPC_EMIT 1
#include <sppc/sppc.h>

// ==================== SPLIT STACK (async/runtime.h) ====================

// The split stack's pointer: exported for the code llvm splits, except from a
// Windows dll, which cannot export a thread-local at all (nor does llvm split
// stacks for Windows).
#if !SPPC_PLATFORM_WINDOWS
_sppc_export
#endif
_sppc_tls_initial_exec _sppc_thread_local void *__safestack_unsafe_stack_ptr = NULL;

_sppc_tls_initial_exec _sppc_thread_local void *_unsafe_stack_base = NULL;
_sppc_tls_initial_exec _sppc_thread_local size_t _unsafe_stack_size = 0;
bool _unsafe_stack_wanted = false;

// ==================== ASYNC RUNTIME (async/runtime.h) ====================

// The calling thread's runtime, and the key whose destructor frees it as the
// thread ends.
_sppc_tls_initial_exec _sppc_thread_local gt_runtime *_gt_rt = NULL;
pthread_key_t _gt_rt_key;
pthread_once_t _gt_rt_key_once = PTHREAD_ONCE_INIT;

// ==================== CRASH REPORTING (backtrace/common.h) ====================

// The report: whether it has a backtrace, the buffer it is written into, and
// the flag the first failure claims it with.
bool _sppc_bt_enabled = true;
char const *_sppc_bt_off_note = "note: backtraces are off because SPP_BACKTRACE=0\n";
_sppc_atomic_flag _sppc_bt_busy = _SPPC_ATOMIC_FLAG_INIT;
char _sppc_bt_buf[_SPPC_BT_BUF_SIZE];
size_t _sppc_bt_len = 0;

// The program's source lines, when it carries them ("sppc_set_source_lines").
void const *_sppc_bt_lines = NULL;

// Counted by "sppc_debug_fatal", where a debugger stops on a failure.
volatile uint32_t _sppc_bt_fatal_stops = 0;

// ==================== THREADING (platform/common.h) ====================

// "sppc_pthread_once"'s closure, for the plain function pthreads calls.
_sppc_thread_local sppc_closure _sppc_once_closure;
_sppc_thread_local int _sppc_once_ran;

// The standard streams' locks, made in "sppc_init".
pthread_mutex_t _stdin_mutex;
pthread_mutex_t _stdout_mutex;
pthread_mutex_t _stderr_mutex;

// ==================== PROCESS (platform/shared.h) ====================

// The program's arguments, kept by "sppc_set_args".
size_t _sppc_nargs = 0;
char const *const *_sppc_args = NULL;

#if SPPC_PLATFORM_WINDOWS

// ==================== WINDOWS (platform/windows.h) ====================

// The pthreads: the keys, and the calling thread.
_sppc_win_key _sppc_win_keys[PTHREAD_KEYS_MAX];
SRWLOCK _sppc_win_keys_lock = SRWLOCK_INIT;
_sppc_thread_local _sppc_pthread_t _sppc_win_self = NULL;

// The fd table, started on first use.
SRWLOCK _sppc_fds_lock = SRWLOCK_INIT;
_sppc_fd_slot *_sppc_fds = NULL;
int _sppc_fds_cap = 0;
INIT_ONCE _sppc_fds_once = INIT_ONCE_STATIC_INIT;

// Each thread's sleep timer ("_sppc_win_sleep_ticks").
_sppc_thread_local HANDLE _sppc_win_sleep_timer = NULL;

// Each thread's UTF-16 path buffers ("_sppc_win_path").
_sppc_thread_local wchar_t *_sppc_win_paths[2] = {NULL, NULL};
_sppc_thread_local size_t _sppc_win_paths_cap[2] = {0, 0};

// The shared views of files opened for writing, which msync's MS_SYNC flushes.
SRWLOCK _sppc_views_lock = SRWLOCK_INIT;
_sppc_win_view *_sppc_views = NULL;

// The last completion-port runtime id handed out (async/iocp.h).
#if SPPC_ASYNC_IOCP
volatile LONG64 _gt_iocp_ids = 0;
#endif

// The unhandled-exception filter's (backtrace/pe.h): the filter it found,
// DbgHelp, the faulting thread's stack, and the names a report prints.
LPTOP_LEVEL_EXCEPTION_FILTER _sppc_bt_win_prev = NULL;
HMODULE _sppc_bt_win_dbghelp = NULL;
bool _sppc_bt_win_sym_tried = false;
uintptr_t _sppc_bt_win_stack_lo = 0, _sppc_bt_win_stack_hi = 0;
char _sppc_bt_win_object[MAX_PATH * 3];
char _sppc_bt_win_name[512];
_sppc_bt_coff _sppc_bt_win_coff[_SPPC_BT_COFF_MAX];
size_t _sppc_bt_win_ncoff = 0;
union _sppc_bt_win_symbol _sppc_bt_win_symbol;

// The thread-exit hook, as one of this image's TLS callbacks: the loader
// calls each pointer between the CRT's ".CRT$XLA" and ".CRT$XLZ" markers
// on every thread's start and exit, in the library and in an executable
// alike. 64-bit names: x86 would add a leading underscore to both.
#if defined(_MSC_VER)
  #pragma section(".CRT$XLB", long, read)
  #pragma comment(linker, "/INCLUDE:_tls_used")
  #pragma comment(linker, "/INCLUDE:_sppc_win_tls_callback_entry")
#endif
_sppc_section_used(".CRT$XLB") PIMAGE_TLS_CALLBACK _sppc_win_tls_callback_entry = _sppc_win_tls_callback;

#else

// ==================== POSIX (backtrace/elf.h, backtrace/posix.h) ====================

// The loaded objects whose symbols a report names, and the executable's.
#if SPPC_OBJECT_ELF
_sppc_bt_object _sppc_bt_objects[_SPPC_BT_MAX_OBJECTS];
size_t _sppc_bt_nobjects = 0;
void const *_sppc_bt_exe_base = NULL;
#endif
#if SPPC_KERNEL_FREEBSD
char _sppc_bt_exe_path[PATH_MAX];
#endif

// Each thread's stack for its fatal-signal handler.
_sppc_thread_local void *_sppc_bt_altstack = NULL;
_sppc_thread_local size_t _sppc_bt_altstack_size = 0;
_sppc_thread_local uintptr_t _sppc_bt_overflow_lo = 0;
_sppc_thread_local uintptr_t _sppc_bt_overflow_hi = 0;

#endif
