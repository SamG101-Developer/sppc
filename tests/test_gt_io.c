#include <sppc/sppc.h>
#include <assert.h>

static char log_[128]; static int log_n = 0;
static void note(char c) { log_[log_n++] = c; }

typedef struct { int fd; char *buf; ssize_t *out; } rd_t;
static void reader(void *e) {
  rd_t v = *(rd_t*)e;
  note('R');                       // reader starts
  ssize_t r;
  int took = _gt_try_read(v.fd, v.buf, 16, &r);
  assert(took);                    // the ring must have taken it
  *v.out = r;
  note('r');                       // reader finishes
}

typedef struct { int fd; } wr_t;
static void writer(void *e) {
  wr_t v = *(wr_t*)e;
  note('W');                       // writer runs *while* the reader is parked
  ssize_t r;
  if (!_gt_try_write(v.fd, "hello", 5, &r)) { r = write(v.fd, "hello", 5); }
  assert(r == 5);
  note('w');
}

static void sleeper(void *e) {
  (void)e;
  int r;
  const struct timespec d = {0, 40 * 1000 * 1000};   // 40ms
  int took = _gt_try_sleep(CLOCK_MONOTONIC, 0, &d, &r);
  assert(took && r == 0);
  note('s');
}
// The same through the public call, relative, on the wall clock (std's
// "sleep_until" on a "TimePoint"; its "sleep" is on the monotonic clock).
static void public_sleeper(void *e) {
  (void)e;
  const sppc_timespec d = {0, 40 * 1000 * 1000};
  assert(sppc_clock_nanosleep(SPPC_CLOCK_REALTIME, 0, &d) == 0);
  note('s');
}
// And as an absolute deadline, the way "sleep_until" asks.
static void deadline_sleeper(void *e) {
  (void)e;
  sppc_timespec t;
  assert(sppc_clock_gettime(SPPC_CLOCK_MONOTONIC, &t) == 0);
  t.nsec += 40 * 1000 * 1000;
  if (t.nsec >= 1000 * 1000 * 1000) { t.sec += 1; t.nsec -= 1000 * 1000 * 1000; }
  assert(sppc_clock_nanosleep(SPPC_CLOCK_MONOTONIC, SPPC_TIMER_ABSTIME, &t) == 0);
  note('s');
}
static void spinner(void *e) {
  (void)e;
  for (int i = 0; i < 3; ++i) { note('.'); sppc_async_yield(); }
}

// A timed wait parks on the ring until its deadline: the holder sleeps on the
// ring past it, so the waiter has nothing to run and waits there. Before 5.11
// the wait takes no timeout of its own ("_gt_io_poll_until"); a wait that
// returned at once would spin, its CPU time the whole of the wait.
static uint64_t mtx;
static void hold_and_sleep(void *e) {
  (void)e;
  const sppc_timespec d = {0, 150 * 1000 * 1000};
  assert(sppc_pthread_mutex_lock(&mtx) == 0);
  assert(sppc_clock_nanosleep(SPPC_CLOCK_MONOTONIC, 0, &d) == 0);
  assert(sppc_pthread_mutex_unlock(&mtx) == 0);
}
static void timed_waiter(void *e) {
  (void)e;
  const sppc_timespec d = {0, 60 * 1000 * 1000};
  struct timespec a, b;
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &a);
  assert(sppc_pthread_mutex_clocklock(&mtx, SPPC_CLOCK_MONOTONIC, &d) == SPPC_ETIMEDOUT);
  clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &b);
  const long cpu_ms = (long)(b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
  printf("timed wait of 60ms used %ldms of cpu (want < 30)\n", cpu_ms);
  assert(cpu_ms < 30);
}
static void check_timed_wait_parks(void) {
  assert(sppc_pthread_mutex_init(&mtx) == 0);
  int hh, hw;
  assert(sppc_async(&hh, (sppc_closure){hold_and_sleep, NULL}) == 0);
  assert(sppc_async(&hw, (sppc_closure){timed_waiter, NULL}) == 0);
  assert(sppc_await(hh) == 0);
  assert(sppc_await(hw) == 0);
}

#if SPPC_ASYNC_IO_URING
// What a kernel between the floor and today lacks, which seccomp cannot take
// away (tests/old_kernel.c refuses calls, not what the kernel reports): an
// opcode the probe did not list, and the wall and boot clocks for timeouts
// (5.15). Each is declined, so the call takes the plain syscall; what the
// kernel has still goes through the ring. Run with another task waiting, so
// the ring would be worth it ("companion", until the check is done: a task
// with a fixed few yields could finish while the check is parked on the ring).
static volatile bool checked = false;
static void companion(void *e) {
  (void)e;
  while (!checked) { sppc_async_yield(); }
}
static void check_missing_features_declined(void *e) {
  (void)e;
  int fds[2];
  assert(pipe(fds) == 0);
  char c;
  ssize_t n;
  const uint64_t ops = _gt_R.io.ops;
  _gt_R.io.ops &= ~((uint64_t)1 << IORING_OP_READ);
  assert(_gt_try_read(fds[0], &c, 1, &n) == 0);
  _gt_R.io.ops = ops;
  assert(_gt_try_write(fds[1], "x", 1, &n) == 1 && n == 1);

  const bool clocks = _gt_R.io.timeout_clocks;
  const struct timespec d = {0, 1000};
  int r;
  _gt_R.io.timeout_clocks = false;
  assert(_gt_try_sleep(CLOCK_REALTIME, 0, &d, &r) == 0);
  assert(_gt_try_sleep(CLOCK_BOOTTIME, 0, &d, &r) == 0);
  assert(_gt_try_sleep(CLOCK_MONOTONIC, 0, &d, &r) == 1 && r == 0);
  _gt_R.io.timeout_clocks = clocks;
  checked = true;
  close(fds[0]);
  close(fds[1]);
  printf("a missing opcode or timeout clock is declined\n");
}
#endif

// A sleeping task must not stop the others: the spinner runs to completion
// first. "on_ring" false is a sleep the ring cannot time, which takes the
// plain call and holds the thread: the sleeper finishes first.
static void check_sleep(void (*sleep_fn)(void*), char const *what, const bool on_ring) {
  char const *const want = on_ring ? "...s" : "s...";
  log_n = 0;
  int hs, hp;
  assert(sppc_async(&hs, (sppc_closure){sleep_fn, NULL}) == 0);
  assert(sppc_async(&hp, (sppc_closure){spinner, NULL}) == 0);
  assert(sppc_await(hs) == 0);
  assert(sppc_await(hp) == 0);
  log_[log_n] = 0;
  printf("%s order=%s (want %s)\n", what, log_, want);
  assert(strcmp(log_, want) == 0);
}

int main(void) {
  // Unbuffered, so what was printed survives a failed assert's abort.
  setvbuf(stdout, NULL, _IONBF, 0);
  assert(sppc_init() == 0);
  _gt_io_start(); // as the first spawn would
  printf("io_uring available: %s\n", _gt_io_ready() ? "yes" : "no");
  if (!_gt_io_ready()) { printf("SKIPPED (no ring)\n"); return 77; }
#if SPPC_ASYNC_IO_URING
  printf("ring: ext_arg=%d timeout_clocks=%d read=%d timeout=%d\n", _gt_R.io.ext_arg, _gt_R.io.timeout_clocks,
    _gt_io_has(IORING_OP_READ), _gt_io_has(IORING_OP_TIMEOUT));
#endif

  int fds[2]; assert(pipe(fds) == 0);
  char buf[16] = {0}; ssize_t got = -1;

  rd_t *re = sppc_malloc(sizeof *re); *re = (rd_t){fds[0], buf, &got};
  wr_t *we = sppc_malloc(sizeof *we); *we = (wr_t){fds[1]};
  int hr, hw;
  assert(sppc_async(&hr, (sppc_closure){reader, re}) == 0);
  assert(sppc_async(&hw, (sppc_closure){writer, we}) == 0);
  assert(sppc_await(hr) == 0);
  assert(sppc_await(hw) == 0);

  log_[log_n] = 0;
  printf("order=%s (want RWwr: the reader parks, the writer runs, then the reader wakes)\n", log_);
  printf("read %zd bytes: %.5s\n", got, buf);
  assert(got == 5 && memcmp(buf, "hello", 5) == 0);
  assert(strcmp(log_, "RWwr") == 0);

#if SPPC_ASYNC_IO_URING
  int hm, hi;
  assert(sppc_async(&hm, (sppc_closure){check_missing_features_declined, NULL}) == 0);
  assert(sppc_async(&hi, (sppc_closure){companion, NULL}) == 0);
  assert(sppc_await(hm) == 0);
  assert(sppc_await(hi) == 0);
#endif
  check_timed_wait_parks();

  // The wall clock is timed on the ring only with the timeout clocks (5.15).
#if SPPC_ASYNC_IO_URING
  const bool wall_on_ring = _gt_R.io.timeout_clocks;
#else
  const bool wall_on_ring = true;
#endif
  check_sleep(sleeper, "sleep", true);
  check_sleep(public_sleeper, "sppc_clock_nanosleep", wall_on_ring);
  check_sleep(deadline_sleeper, "sppc_clock_nanosleep (deadline)", true);

  // A clock the ring cannot time against falls back to the plain call, and its error is reported rather than lost.
  const struct timespec d = {0, 1000};
  const sppc_timespec sd = {0, 1000};
  int r;
  assert(_gt_try_sleep(CLOCK_THREAD_CPUTIME_ID, 0, &d, &r) == 0);
  assert(sppc_clock_nanosleep(SPPC_CLOCK_THREAD_CPUTIME_ID, 0, &sd) == SPPC_EINVAL);
  printf("unsupported clock falls back and reports EINVAL\n");

  assert(sppc_cleanup() == 0);
  printf("ALL OK\n");
  return 0;
}
