# Project notes

Paths are relative to this folder. Read a note before relying on its one-line summary.

- [Thread lock across a green yield](runtime/sppc-thread-lock-across-green-yield.md) — mutex over io_uring deadlocks
- [qemu ppc32 vdso CFA bug](ci/qemu-ppc32-vdso-sigframe-cfa.md) — rt sigtramp CFA 16 bytes low; fault backtraces stop at the vdso
- [qemu from our fork](ci/qemu-from-spp-fork.md) — CI pins a static release of SamG101-Developer/qemu (U17-U19, 32-bit mprotect/msync ENOMEM), same as spp
- [Arm toolchain for aarch64_be](ci/arm-gnu-toolchain-aarch64-be.md) — Ubuntu has none; pinned gitlab.arm.com tarball, qemu -L its sysroot
- [windows-gnu built with llvm-mingw](ci/windows-gnu-built-with-llvm-mingw.md) — MinGW gcc passes _Float16 in ECX, LLVM/sppc in XMM0; gcc fails test_softfloat; DLL named sppc.dll
- [x32 tested in a Debian VM](ci/x32-tested-in-debian-vm.md) — cross-built, ctest in a KVM Debian VM booted syscall.x32=y (generic image: -cloud kernel has no x32); tools/x32_vm_test.sh
- [GHA null == false](ci/gha-null-equals-false.md) — unset matrix key is null, equal to false; `!= false` skipped ctest on every target from #15 to 2026-11-09
- [Static libunwind for musl](ci/libunwind-static-for-musl.md) — tools/musl_build.sh builds pinned PIC libunwind into libsppc.so (x86_64 + aarch64); needs only musl
- [FreeBSD VM for local testing](ci/freebsd-vm-local-testing.md) — cloud-init VM image under KVM, ssh in, build natively; ktrace for hangs
- [Windows tests from WSL](ci/windows-native-from-wsl.md) — mingw .exe runs natively via interop; msvc through a vcvars64 .bat under cmd.exe; arm64 cross-builds only
- [Windows arm64 runner](ci/windows-arm64-runner-actions.md) — msvc-dev-cmd needs arch: arm64 or builds x64; harden-runner has no agent there and skips
- [Windows: one heap per C runtime](runtime/windows-crt-heap-per-module.md) — memory sppc frees must come from sppc's allocator; another CRT's malloc corrupts the heap
- [Header functions use _sppc_inline](layout/header-functions-use-sppc-inline.md) — never bare inline/static; sppc.c emits all via _SPPC_EMIT (extern inline), no extern list; lib links --gc-sections
- [Windows pthreads: only what sppc calls](layout/windows-pthreads-only-what-sppc-calls.md) — no attrs, key delete, getspecific, timed*, initializers or nanosleep; add one when shared code first calls it
- [Windows boilerplate helpers](layout/windows-boilerplate-helpers.md) — path/fd/socket/error scaffolding goes through `_sppc_win_path`/`_open_path`, `_sppc_win_on_fd`/`_on_socket`, `_sppc_win_errno`; bodies must not return
- [platform/ is seven files](layout/platform-seven-files.md) — shared, common, posix, linux, darwin, freebsd, windows; anything the same everywhere goes in shared.h/common.h, checked whenever a port adds a function
- [io_uring ignores O_NONBLOCK](runtime/io-uring-ignores-o-nonblock.md) — ring ops wait on non-blocking fds; `_gt_try_*` decline them so EAGAIN comes from the syscall
- [msvc /O2 hang on equal args](ci/msvc-o2-hang-equal-args.md) — cl 14.52 never finishes inlining checks on one value passed twice; sppc_mmap forwards out of line
- [Bindgen libclang/clang mismatch](tools/bindgen-libclang-resource-dir-mismatch.md) — builtin headers from another clang version hide stdint types; tools/main.py now picks a matching clang
- [Byte pointer params](tools/bindgen-byte-pointer-params.md) — void*/char*/unsigned char* params → CRefBytePtr/CMutBytePtr by constness; returns, fields, handles stay CVoidPtr
- [Opaque structs](tools/bindgen-opaque-structs.md) — --opaque NAME binds pointers to a complete struct as CVoidPtr (OSSL_PARAM); const T x[] params now &T, not &mut T
- [FreeBSD loopback is deferred](tests/freebsd-loopback-delivery-deferred.md) — written TCP data reaches the peer later; poll the receiver alone before multi-fd or zero-timeout checks
- [musl IN6_IS_ADDR_* break aliasing](tests/musl-in6-macros-break-aliasing.md) — uint32_t-cast reads went stale under gcc -O2 on aarch64 musl; tests memcmp s6_addr
- [msvc arm64 noreturn tail jump](tests/msvc-arm64-noreturn-tail-jump.md) — direct abort() becomes `b abort`, no frame; crash tests call through a volatile pointer then store after_call
- [Branch protection](runtime/branch-protection.md) — AArch64 ELF built -mbranch-protection=bti+pac-ret; switch_aapcs64.S needs its own bti c + property note; BTI/PAC faults reported as CFI failures, no stack walk
- [Source lines from a table](runtime/source-lines-table.md) — spp links a line table in, main hands it over (sppc_set_source_lines); format in backtrace/common.h; no DWARF parsing here
- [Debugger stop on failure](runtime/debugger-stop-on-failure.md) — sppc_debug_fatal, called before _exit on check failures/abort; tools break on it (like rust_panic); never rename
- [Program arguments](runtime/program-arguments.md) — sppc_set_args from spp's C main; Windows splits GetCommandLineW itself into WTF-8 (CRT argv is ANSI); no shell32
- [Names cross as WTF-8](runtime/names-cross-as-wtf8.md) — Windows paths/env/args are WTF-8 (_sppc_win_wtf8/_sppc_win_wide), so lone surrogates round-trip; console stays UTF-8
- [Closure env free checks owns](runtime/closure-env-free-checks-owns.md) — after running a closure, _sppc_closure_release_env, never a bare free: a borrow-only closure's env is on a stack
- [Half conversion helpers](runtime/half-conversion-helpers.md) — __extendhfsf2 & co. exported where libgcc/CRT lack them, Arm __aeabi_d2h; half carried per target as LLVM passes it
- [No locale or tz at init](runtime/no-locale-or-tz-at-init.md) — sppc_init leaves locale "C", no tzset; a local-time wrapper tzsets itself; format dates in spp, not strftime
- [Page size needs no runtime](runtime/page-size-needs-no-runtime.md) — one helper, _sppc_page_size(), no runtime state; a _gt_R cache once faulted Windows mmap on a plain thread
- [Ring/port only when another task can run](runtime/ring-only-when-another-task-can-run.md) — a lone task's I/O is the plain syscall, io_uring and IOCP alike; ring/port tests need a second task
- [IOCP skip on success](runtime/iocp-skip-completion-on-success.md) — FILE_SKIP_COMPLETION_PORT_ON_SUCCESS for IFS providers; attach returns the mode, finish waits only when a packet will come
- [Thread-local buffers and parking](runtime/thread-local-buffers-and-parking.md) — no per-thread scratch buffer across a call that can park the task (Windows socket I/O, locks, sleeps)
