#include "check.h"
#include <signal.h>

// The process: its environment, ids, randomness and standard streams, and
// every way it ends - exit, halt, abort, a failed runtime check, a fatal
// signal - each run in a child, checked by its status and what it printed.

// ==================== ENVIRONMENT ====================

static void check_environment(void) {
  char buf[64];
  size_t len = 99;
  CHECK(sppc_unsetenv("SPPC_TEST_VAR") == 0);
  CHECK(sppc_getenv("SPPC_TEST_VAR", buf, sizeof buf) == SPPC_ENOENT && buf[0] == '\0');
  CHECK(sppc_getenv_len("SPPC_TEST_VAR", &len) == SPPC_ENOENT && len == 99);

  CHECK(sppc_setenv("SPPC_TEST_VAR", "first", false) == 0);
  CHECK(sppc_getenv("SPPC_TEST_VAR", buf, sizeof buf) == 0 && strcmp(buf, "first") == 0);
  // Without overwrite an existing value stays; with it, it is replaced.
  CHECK(sppc_setenv("SPPC_TEST_VAR", "second", false) == 0);
  CHECK(sppc_getenv("SPPC_TEST_VAR", buf, sizeof buf) == 0 && strcmp(buf, "first") == 0);
  CHECK(sppc_setenv("SPPC_TEST_VAR", "second", true) == 0);
  CHECK(sppc_getenv("SPPC_TEST_VAR", buf, sizeof buf) == 0 && strcmp(buf, "second") == 0);

  // The value and its terminator must fit; if not, nothing is written. Its
  // length, without the terminator, says how much room that is.
  CHECK(sppc_getenv_len("SPPC_TEST_VAR", &len) == 0 && len == 6);
  CHECK(sppc_getenv("SPPC_TEST_VAR", buf, 7) == 0);
  CHECK(sppc_getenv("SPPC_TEST_VAR", buf, 6) == SPPC_ERANGE && buf[0] == '\0');
  CHECK(sppc_getenv("SPPC_TEST_VAR", buf, 0) == SPPC_ERANGE);

  // An empty value is still a value.
  CHECK(sppc_setenv("SPPC_TEST_VAR", "", true) == 0);
  CHECK(sppc_getenv("SPPC_TEST_VAR", buf, sizeof buf) == 0 && buf[0] == '\0');
  CHECK(sppc_getenv_len("SPPC_TEST_VAR", &len) == 0 && len == 0);

  // A value longer than any fixed buffer a caller might guess at.
  char long_value[2048];
  memset(long_value, 'v', sizeof long_value - 1);
  long_value[sizeof long_value - 1] = '\0';
  char long_buf[sizeof long_value];
  CHECK(sppc_setenv("SPPC_TEST_VAR", long_value, true) == 0);
  CHECK(sppc_getenv_len("SPPC_TEST_VAR", &len) == 0 && len == sizeof long_value - 1);
  CHECK(sppc_getenv("SPPC_TEST_VAR", long_buf, len + 1) == 0 && strcmp(long_buf, long_value) == 0);

  CHECK(sppc_unsetenv("SPPC_TEST_VAR") == 0);
  CHECK(sppc_getenv("SPPC_TEST_VAR", buf, sizeof buf) == SPPC_ENOENT);
  CHECK(sppc_unsetenv("SPPC_TEST_VAR") == 0); // already gone is fine

  // A name may not be empty or contain '='.
  CHECK(sppc_setenv("", "x", true) == SPPC_EINVAL);
  CHECK(sppc_setenv("A=B", "x", true) == SPPC_EINVAL);
  CHECK(sppc_unsetenv("A=B") == SPPC_EINVAL);

#if SPPC_PLATFORM_WINDOWS
  // A value with a lone surrogate, which Windows allows, reads back as WTF-8
  // (ED B0 80 for U+DC00) and sets back the same UTF-16: as UTF-8 it was
  // U+FFFD, and setting that back changed the value.
  CHECK(SetEnvironmentVariableW(L"SPPC_TEST_VAR", L"a\xDC00z"));
  CHECK(sppc_getenv_len("SPPC_TEST_VAR", &len) == 0 && len == 5);
  CHECK(sppc_getenv("SPPC_TEST_VAR", buf, sizeof buf) == 0 && strcmp(buf, "a\xED\xB0\x80z") == 0);
  CHECK(sppc_setenv("SPPC_TEST_VAR", "b\xED\xB0\x80y", true) == 0);
  wchar_t wide[8];
  CHECK(GetEnvironmentVariableW(L"SPPC_TEST_VAR", wide, 8) == 3 && wcscmp(wide, L"b\xDC00y") == 0);
  CHECK(sppc_unsetenv("SPPC_TEST_VAR") == 0);
#endif
}

// ==================== ARGUMENTS ====================

#if SPPC_PLATFORM_WINDOWS
// A command line split as the C runtime would, its arguments joined by "|".
static bool splits_to(wchar_t const *cmd, wchar_t const *expected) {
  size_t chars = 0;
  const size_t n = _sppc_win_split_args(cmd, NULL, &chars);
  wchar_t out[256], joined[256];
  if (chars > 256) { return false; }
  _sppc_win_split_args(cmd, out, &chars);
  size_t at = 0;
  wchar_t const *w = out;
  for (size_t i = 0; i < n; ++i) {
    if (i > 0) { joined[at++] = L'|'; }
    for (; *w != L'\0'; ++w) { joined[at++] = *w; }
    ++w;
  }
  joined[at] = L'\0';
  return wcscmp(joined, expected) == 0;
}
#endif

static void check_arguments(void) {
  char buf[4096];
  size_t len = 0;
#if !SPPC_PLATFORM_WINDOWS
  // As "main" was given them, kept as they are.
  char a0[] = "prog", a1[] = "one", a2[] = "two words";
  char *args[] = {a0, a1, a2, NULL};
  sppc_set_args(3, args);
  CHECK(sppc_arg_count() == 3);
  CHECK(sppc_arg_len(2, &len) == 0 && len == 9);
  CHECK(sppc_arg(2, buf, sizeof buf) == 0 && strcmp(buf, "two words") == 0);
  CHECK(sppc_arg(0, buf, sizeof buf) == 0 && strcmp(buf, "prog") == 0);

  // The argument and its terminator must fit; if not, nothing is written.
  CHECK(sppc_arg(2, buf, 10) == 0);
  CHECK(sppc_arg(2, buf, 9) == SPPC_ERANGE && buf[0] == '\0');
  CHECK(sppc_arg(2, buf, 0) == SPPC_ERANGE);

  // Past the last: refused, and nothing written.
  CHECK(sppc_arg(3, buf, sizeof buf) == SPPC_EINVAL && buf[0] == '\0');
  CHECK(sppc_arg_len(3, &len) == SPPC_EINVAL);

  // None at all.
  sppc_set_args(0, NULL);
  CHECK(sppc_arg_count() == 0 && sppc_arg(0, buf, sizeof buf) == SPPC_EINVAL);
#else
  // Read again from the process's own command line, whatever "argv" says:
  // the test's own name comes first.
  char a0[] = "ignored";
  char *args[] = {a0, NULL};
  sppc_set_args(1, args);
  CHECK(sppc_arg_count() >= 1);
  CHECK(sppc_arg(0, buf, sizeof buf) == 0 && strstr(buf, "test_process") != NULL);
  CHECK(sppc_arg_len(0, &len) == 0 && len == strlen(buf));
  CHECK(sppc_arg(sppc_arg_count(), buf, sizeof buf) == SPPC_EINVAL);

  // Split as the C runtime splits a command line: Microsoft's examples, then
  // the program's name, read whole, and an empty argument.
  CHECK(splits_to(L"p \"a b c\" d e", L"p|a b c|d|e"));
  CHECK(splits_to(L"p \"ab\\\"c\" \"\\\\\" d", L"p|ab\"c|\\|d"));
  CHECK(splits_to(L"p a\\\\\\b d\"e f\"g h", L"p|a\\\\\\b|de fg|h"));
  CHECK(splits_to(L"p a\\\\\\\"b c d", L"p|a\\\"b|c|d"));
  CHECK(splits_to(L"p a\\\\\\\\\"b c\" d e", L"p|a\\\\b c|d|e"));
  CHECK(splits_to(L"p a\"b\"\" c d", L"p|ab\" c d"));
  CHECK(splits_to(L"\"C:\\a dir\\p.exe\" x", L"C:\\a dir\\p.exe|x"));
  CHECK(splits_to(L"C:\\p\\q.exe\t \"\" y  ", L"C:\\p\\q.exe||y"));
#endif
}

// ==================== IDS AND RANDOMNESS ====================

static void check_ids(void) {
  int32_t pid = 0, ppid = 0;
  sppc_get_pid(&pid);
  sppc_get_ppid(&ppid);
#if SPPC_PLATFORM_WINDOWS
  CHECK(pid > 0 && pid == (int32_t)GetCurrentProcessId());
  CHECK(ppid > 0 && ppid != pid);
#else
  CHECK(pid > 0 && pid == (int32_t)getpid());
  CHECK(ppid > 0 && ppid == (int32_t)getppid() && ppid != pid);
#endif

  // Signal 0 only asks whether the process is there.
  CHECK(sppc_signal(pid, 0) == 0);
  CHECK(sppc_signal(INT32_MAX, 0) == SPPC_ESRCH);
}

static void check_random(void) {
  char a[64], b[64];
  memset(a, 0, sizeof a);
  memset(b, 0, sizeof b);
  CHECK(sppc_getrandom(sizeof a, a) == 0);
  CHECK(sppc_getrandom(sizeof b, b) == 0);
  CHECK(memcmp(a, b, sizeof a) != 0);
  int zeros = 0;
  for (size_t i = 0; i < sizeof a; ++i) { zeros += a[i] == 0; }
  CHECK(zeros < 16); // 64 random bytes are not mostly zero

  // A large request is filled to the end, however many reads it takes.
  const size_t big = 1 << 20;
  unsigned char *p = sppc_calloc(big, 1);
  CHECK(p != NULL && sppc_getrandom(big, (char*)p) == 0);
  int tail_set = 0;
  for (size_t i = big - 64; p != NULL && i < big; ++i) { tail_set |= p[i]; }
  CHECK(tail_set != 0);
  sppc_free(p);
  CHECK(sppc_getrandom(0, a) == 0);
}

// ==================== STANDARD STREAMS ====================

static void check_streams(void) {
  int saved = -1, end = -1;
  ssize_t n = 0;
  char buf[32] = {0};

  fflush(stdout);
  CHECK(check_swap_in_pipe(1, &saved, &end) == 0);
  const int out_rc = sppc_stdout_write("to stdout", 1, 9, &n);
  check_restore_stream(1, saved);
  CHECK(out_rc == 0 && n == 9);
  CHECK(sppc_read(buf, 1, sizeof buf, end, &n) == 0 && n == 9 && memcmp(buf, "to stdout", 9) == 0);
  sppc_close(end);

  CHECK(check_swap_in_pipe(2, &saved, &end) == 0);
  const int err_rc = sppc_stderr_write("to stderr", 3, 3, &n);
  check_restore_stream(2, saved);
  CHECK(err_rc == 0 && n == 9);
  CHECK(sppc_read(buf, 1, sizeof buf, end, &n) == 0 && n == 9 && memcmp(buf, "to stderr", 9) == 0);
  sppc_close(end);

  CHECK(check_swap_in_pipe(0, &saved, &end) == 0);
  CHECK(sppc_write("from stdin", 1, 10, end, &n) == 0);
  sppc_close(end);
  int in_rc = sppc_stdin_read(buf, 1, sizeof buf, &n);
  CHECK(in_rc == 0 && n == 10 && memcmp(buf, "from stdin", 10) == 0);
  in_rc = sppc_stdin_read(buf, 1, sizeof buf, &n); // the writer is gone: end of input
  CHECK(in_rc == 0 && n == 0);
  check_restore_stream(0, saved);
}

// ==================== ENDINGS ====================

static void say_atexit(void) {
  fputs("[atexit ran]", stderr);
}

static void unawaited_task(void *e) {
  (void)e;
  fputs("[task ran]", stderr);
}

static void ends_by_exit(void) {
  atexit(say_atexit);
  int h = -1;
  sppc_async(&h, (sppc_closure){unawaited_task, NULL});
  sppc_exit(3);
}

static void ends_by_halt(void) {
  atexit(say_atexit);
  sppc_halt(4);
}

// Called the way S++ calls them: through the library's exported symbol, a
// real call, rather than inlined into this file as a direct C call would be.
// The report starts from the return address into the caller, so an inlined
// copy would start one frame too far up.
static void (*volatile abort_fn)(void) = sppc_abort;
static void (*volatile check_failed_fn)(uint32_t, uint64_t, uint64_t) = sppc_check_failed;

// Not static and never inlined, so the backtrace has a name to show for it;
// the store after each call keeps it from becoming a tail jump, which would
// leave no frame of its own.
static volatile int after_call = 0;

_gnu_noinline void sppc_test_aborts_here(void) {
  abort_fn();
  after_call = 1;
}

_gnu_noinline void sppc_test_fails_check_here(void) {
  check_failed_fn(1, 5, 3); // index 5, length 3
  after_call = 1;
}

// A source-line table as the compiler writes one (SOURCE LINES in
// backtrace/common.h): all of "sppc_test_fails_check_here" at one place, a
// line of "lib.spp" inlined into one of "src/caller.spp". Built by hand, so
// a change to the format breaks this before it breaks a program.
static struct {
  uint32_t header[6];
  uint64_t hash;
  uint32_t function[2];
  uint32_t range[2];
  uint32_t frames[2][5];
  char strings[40];
} test_lines;

static void fill_test_lines(const uint32_t version) {
  static char const strings[] = "lib.spp\0src/caller.spp\0inner\0outer";
  memcpy(test_lines.strings, strings, sizeof strings);
  const uint32_t header[6] = {0x4c505053u, version, 1, 1, 2, (uint32_t)sizeof strings};
  memcpy(test_lines.header, header, sizeof header);

  // FNV-1a, 64 bits, over the symbol's name.
  uint64_t h = 0xcbf29ce484222325ull;
  for (char const *c = "sppc_test_fails_check_here"; *c != '\0'; ++c) { h = (h ^ (uint8_t)*c) * 0x100000001b3ull; }
  test_lines.hash = h;
  test_lines.function[0] = 0; // its first range
  test_lines.function[1] = 1; // and how many
  test_lines.range[0] = 0; // from its start
  test_lines.range[1] = 0; // the innermost frame
  const uint32_t frames[2][5] = {{23, 0, 3, 5, 1}, {29, 8, 7, 0, 0xffffffffu}};
  memcpy(test_lines.frames, frames, sizeof frames);
}

static void fails_a_check_with_lines(void) {
  fill_test_lines(1);
  sppc_set_source_lines(&test_lines);
  sppc_test_fails_check_here();
}

static void fails_a_check_with_unknown_lines(void) {
  fill_test_lines(2);
  sppc_set_source_lines(&test_lines);
  sppc_test_fails_check_here();
}

// Which check fails, and with what, cross to the child in its environment:
// a forked child would see globals, but Windows' child is the test run anew.
static void fails_a_check(void) {
  char spec[64];
  unsigned long long check = 0, a = 0, b = 0;
  if (sppc_getenv("SPPC_TEST_CHECK", spec, sizeof spec) == 0) { sscanf(spec, "%llu %llu %llu", &check, &a, &b); }
  sppc_check_failed((uint32_t)check, a, b);
}

static void faults(void) {
  volatile int *volatile nowhere = NULL;
  *nowhere = 1;
}

// The C library's abort, not sppc's; called as the others are, since msvc
// makes a direct abort() a tail jump on arm64, leaving no frame to report.
static void (*volatile c_abort_fn)(void) = abort;

static void raises_abort(void) {
  c_abort_fn();
  after_call = 1;
}

// Deep enough to overflow any stack; the volatile frame and the use after the
// call keep it a real recursion, each call a frame.
static volatile int recursion_limit = INT_MAX;

_gnu_noinline int sppc_test_recurses(const int depth) {
  volatile char frame[4096];
  frame[0] = (char)depth;
  if (depth == recursion_limit) { return 0; }
  return sppc_test_recurses(depth + 1) + frame[0];
}

static void overflows_the_stack(void) {
  after_call = sppc_test_recurses(0);
}

#if !SPPC_PLATFORM_WINDOWS
static void overflows_the_stack_body(void *e) {
  (void)e;
  overflows_the_stack();
}

/// The same on a spawned thread, whose stack is its own and has a guard.
static void overflows_a_thread_stack(void) {
  uint64_t t = 0;
  if (sppc_pthread_create((sppc_closure){overflows_the_stack_body, NULL}, &t) == 0) { sppc_pthread_join(&t); }
}
#endif

#if SPPC_PLATFORM_WINDOWS

static void (*volatile faults_fn)(void) = faults;

_gnu_noinline void faults_in_a_task_body(void *e) {
  (void)e;
  faults_fn();
  after_call = 1; // not a tail jump, which would leave no frame of its own
}

/// A fault on a task's own stack (a fiber's).
static void faults_in_a_task(void) {
  int h = -1;
  sppc_async(&h, (sppc_closure){faults_in_a_task_body, NULL});
  sppc_await(h);
}
#endif

static void signals_itself(void) {
  int32_t pid = 0;
  sppc_get_pid(&pid);
  sppc_signal(pid, SPPC_SIGTERM);
#if SPPC_PLATFORM_WINDOWS
  for (;;) { Sleep(INFINITE); }
#else
  for (;;) { pause(); }
#endif
}

static void aborts_quietly(void) {
  // SPP_BACKTRACE=0 is read when the crash reporting is installed.
  sppc_setenv("SPP_BACKTRACE", "0", true);
  sppc_init();
  sppc_abort();
}

static char err[16384];

static void expect_check(const uint32_t check, const uint64_t a, const uint64_t b, char const *message) {
  char spec[64];
  snprintf(spec, sizeof spec, "%u %llu %llu", check, (unsigned long long)a, (unsigned long long)b);
  sppc_setenv("SPPC_TEST_CHECK", spec, true);
  CHECK(check_dies(fails_a_check, err, sizeof err) == 134);
  if (strstr(err, message) == NULL) {
    printf("FAIL: check %u printed:\n%s\n(wanted \"%s\")\n", check, err, message);
    ++check_failures;
  }
}

static void check_endings(void) {
  // exit: the status given; atexit handlers and tasks still runnable get to run.
  CHECK(check_dies(ends_by_exit, err, sizeof err) == 3);
  CHECK(strstr(err, "[task ran]") != NULL && strstr(err, "[atexit ran]") != NULL);

  // halt: the status given, and nothing else runs.
  CHECK(check_dies(ends_by_halt, err, sizeof err) == 4);
  CHECK(strstr(err, "[atexit ran]") == NULL);

  // abort: a report with a backtrace naming the function that aborted, and
  // the status a shell gives SIGABRT, without the signal itself.
  CHECK(check_dies(sppc_test_aborts_here, err, sizeof err) == 134);
  CHECK(strstr(err, "[sppc] aborted") != NULL);
  CHECK(strstr(err, "stack backtrace:") != NULL);
  CHECK(strstr(err, "#0  sppc_test_aborts_here+") != NULL);

  CHECK(check_dies(aborts_quietly, err, sizeof err) == 134);
  CHECK(strstr(err, "[sppc] aborted") != NULL && strstr(err, "stack backtrace:") == NULL);

  // A failed check: its message with the values, then the backtrace from
  // the code that failed.
  CHECK(check_dies(sppc_test_fails_check_here, err, sizeof err) == 134);
  CHECK(strstr(err, "check failed: index 5 out of bounds for length 3") != NULL);
  CHECK(strstr(err, "#0  sppc_test_fails_check_here+") != NULL);

  // Where a debugger stops on a failure: exported, and returns, so the
  // failure goes on to end the process (that it is called there is checked
  // under gdb by hand: "break sppc_debug_fatal").
  sppc_debug_fatal();

  // With the program's source lines, each frame names its place, inlined
  // ones first; a table of another version is not read.
  CHECK(check_dies(fails_a_check_with_lines, err, sizeof err) == 134);
  CHECK(strstr(err, "#0  sppc_test_fails_check_here+") != NULL);
  CHECK(strstr(err, "\n          at lib.spp:3:5  (inlined inner)\n          at src/caller.spp:7\n") != NULL);
  CHECK(check_dies(fails_a_check_with_unknown_lines, err, sizeof err) == 134);
  CHECK(strstr(err, "#0  sppc_test_fails_check_here+") != NULL && strstr(err, "  at ") == NULL);

  expect_check(2, 0, 0, "check failed: integer conversion");
  expect_check(3, 0, 0, "check failed: generator 'send'");
  expect_check(4, 7, 2, "check failed: slice 7..2 ends before it starts");
  expect_check(5, 9, 4, "check failed: slice end 9 out of bounds for length 4");
  expect_check(0x10, 0, 0, "check failed: signed add overflowed");
  expect_check(0x11, 0, 0, "check failed: unsigned add overflowed");
  expect_check(0x12, 0, 0, "check failed: signed subtract overflowed");
  expect_check(0x13, 0, 0, "check failed: unsigned subtract underflowed");
  expect_check(0x14, 0, 0, "check failed: signed multiply overflowed");
  expect_check(0x15, 0, 0, "check failed: unsigned multiply overflowed");
  expect_check(0x16, 0, 0, "check failed: division by zero");
  expect_check(0x17, 0, 0, "check failed: remainder by zero");
  expect_check(0x18, 0, 0, "check failed: signed divide overflowed");
  expect_check(0x19, 40, 32, "check failed: shift distance 40 is not less than the width 32");
  expect_check(0x99, 0, 0, "check failed: unknown check 153");
  expect_check(1, UINT64_MAX, 0, "index 18446744073709551615 out of bounds for length 0");

  // Fatal signals: reported, then the signal's own default action.
#if !SPPC_PLATFORM_WINDOWS
  CHECK(check_dies(faults, err, sizeof err) == 128 + SIGSEGV);
  CHECK(strstr(err, "fatal signal: SIGSEGV") != NULL && strstr(err, "at address 0x0") != NULL);
  CHECK(strstr(err, "#0  faults+") != NULL);
  CHECK(check_dies(raises_abort, err, sizeof err) == 128 + SIGABRT);
  CHECK(strstr(err, "fatal signal: SIGABRT") != NULL);
  // A fault in the stack's guard or just below its end says so, and the run
  // of identical recursive frames is printed once, then counted.
  // Darwin raises SIGBUS for a guard page (a protection failure), not SIGSEGV.
  // What the child wrote is printed when one fails, to show why.
  int status = check_dies(overflows_the_stack, err, sizeof err);
  CHECK(status == 128 + SIGSEGV || status == 128 + SIGBUS);
  CHECK(strstr(err, "fatal signal: SIG") != NULL && strstr(err, ": stack overflow\n") != NULL);
  CHECK(strstr(err, "sppc_test_recurses+") != NULL && strstr(err, "      ... repeated ") != NULL);
  if (strstr(err, ": stack overflow\n") == NULL || strstr(err, "      ... repeated ") == NULL) {
    fprintf(stderr, "child ended with %d, wrote:\n%s\n", status, err);
  }
  status = check_dies(overflows_a_thread_stack, err, sizeof err);
  CHECK(status == 128 + SIGSEGV || status == 128 + SIGBUS);
  CHECK(strstr(err, ": stack overflow\n") != NULL);
  if (strstr(err, ": stack overflow\n") == NULL) { fprintf(stderr, "child ended with %d, wrote:\n%s\n", status, err); }
  // A fault anywhere else is not one.
  CHECK(check_dies(faults, err, sizeof err) == 128 + SIGSEGV);
  CHECK(strstr(err, "stack overflow") == NULL);
#else
  // Windows' are exceptions: reported, then left to end the process as they
  // would have, with the exception's own status.
  CHECK(check_dies(faults, err, sizeof err) == (int)EXCEPTION_ACCESS_VIOLATION);
  CHECK(strstr(err, "fatal exception: access violation writing address 0x0 (0xc0000005)") != NULL);
  CHECK(strstr(err, "#0  faults+") != NULL);
  CHECK(check_dies(faults_in_a_task, err, sizeof err) == (int)EXCEPTION_ACCESS_VIOLATION);
  CHECK(strstr(err, "#0  faults+") != NULL && strstr(err, "faults_in_a_task_body+") != NULL);
  CHECK(check_dies(overflows_the_stack, err, sizeof err) == (int)EXCEPTION_STACK_OVERFLOW);
  CHECK(strstr(err, "fatal exception: stack overflow") != NULL && strstr(err, "sppc_test_recurses+") != NULL);
  // abort's SIGABRT is the C library's: reported, then its own ending.
  CHECK(check_dies(raises_abort, err, sizeof err) != 0);
  CHECK(strstr(err, "fatal signal: SIGABRT") != NULL && strstr(err, "raises_abort+") != NULL);
#endif

  // A signal sppc does not report ends the process with no report.
  CHECK(check_dies(signals_itself, err, sizeof err) == 128 + SIGTERM);
  CHECK(strstr(err, "[sppc]") == NULL);
}

// ==================== HARDENING ====================

/// In a child: deny writable-and-executable memory, then ask for some.
/// Exits 0 when refused, 1 when given it, 2 when the system has no switch
/// for it (macOS, FreeBSD, a Linux before 6.3).
static void denies_wx(void) {
  if (sppc_deny_wx() != 0) { _exit(2); }
#if SPPC_PLATFORM_WINDOWS
  void *const p = VirtualAlloc(NULL, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
#else
  void *p = mmap(NULL, 4096, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (p == MAP_FAILED) { p = NULL; }
#endif
  _exit(p == NULL ? 0 : 1);
}

static void check_hardening(void) {
  const int status = check_dies(denies_wx, err, sizeof err);
  if (status == 2) { printf("deny_wx has no switch here, not checked:\n%s", err); }
  else { CHECK(status == 0); }
}

// ==================== TASK STACKS ====================

static int big_frame_done = 0;

static void uses_a_big_frame(void *e) {
  (void)e;
  volatile char frame[512 * 1024];
  frame[0] = 1;
  frame[sizeof frame - 1] = 1;
  big_frame_done = frame[0] + frame[sizeof frame - 1];
}

static void check_task_stack_size(void) {
  // Tasks spawned after the size is set get stacks that big.
  sppc_async_stack_size(2 * 1024 * 1024);
  int h = -1;
  CHECK(sppc_async(&h, (sppc_closure){uses_a_big_frame, NULL}) == 0);
  CHECK(sppc_await(h) == 0);
  CHECK(big_frame_done == 2);
}

#if !SPPC_PLATFORM_WINDOWS
// A handler someone put in place before sppc started (a sanitizer, a
// debugging harness) stays; the fatal signals left at their default get
// the crash reporter's.
static void someone_elses(const int sig) { (void)sig; }

static void install_someone_elses(void) {
  struct sigaction sa = {0};
  sa.sa_handler = someone_elses;
  sigemptyset(&sa.sa_mask);
  CHECK(sigaction(SIGTRAP, &sa, NULL) == 0);
}

static void check_kept_handler(void) {
  struct sigaction trap, segv;
  CHECK(sigaction(SIGTRAP, NULL, &trap) == 0 && sigaction(SIGSEGV, NULL, &segv) == 0);
  CHECK(!(trap.sa_flags & SA_SIGINFO) && trap.sa_handler == someone_elses);
  CHECK((segv.sa_flags & SA_SIGINFO) && segv.sa_sigaction != NULL);
  CHECK(sigaction(SIGTRAP, &segv, NULL) == 0); // the reporter's, for the tests after
}
#endif

int main(void) {
#if !SPPC_PLATFORM_WINDOWS
  install_someone_elses();
#endif
  if (sppc_init() != 0) { return 1; }
  check_child();
#if !SPPC_PLATFORM_WINDOWS
  check_kept_handler();
#endif
  check_environment();
  check_arguments();
  check_ids();
  check_random();
  check_streams();
  check_endings();
  check_hardening();
  check_task_stack_size();
  sppc_cleanup();
  return check_done();
}
