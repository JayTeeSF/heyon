/* Runtime verification suite for Pos 710 (v0.1.1-runtime):
 *   1. Global shared netpoller cross-thread actor fiber migration (thread ID before park != after resume
 *      while original OS worker threads are pegged by CPU-bound actors; zero deadlock, fast latency).
 *   2. Concurrent socket I/O + rapid spawn/close/cancel + timeout stress (TSan & ASan/UBSan clean).
 *   3. Demand-paged virtual stack headroom (512 KB default, clamped 256..1024 KB; >256 KB deep recursion
 *      on a fiber stack without overflow; 5,000 idle actors + 200 parked fibers keep physical RSS lean). */
#define HEY_RT_BUNDLE_TU 1
#include "hey_runtime_bundle.c"

#if HEY_FIBERS_SUPPORTED
#if defined(__APPLE__)
#include <mach/mach.h>
#endif

static size_t current_rss_bytes(void) {
#if defined(__APPLE__)
  struct mach_task_basic_info info;
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) == KERN_SUCCESS) {
    return (size_t)info.resident_size;
  }
  return 0;
#elif defined(__linux__)
  FILE *f = fopen("/proc/self/statm", "r");
  if (!f) return 0;
  unsigned long total_pages = 0, rss_pages = 0;
  int ok = fscanf(f, "%lu %lu", &total_pages, &rss_pages);
  fclose(f);
  if (ok == 2) return (size_t)rss_pages * (size_t)sysconf(_SC_PAGESIZE);
  return 0;
#else
  return 0;
#endif
}

/* ---- 1. Cross-thread actor fiber migration -------------------------------- */
#define MIGR_ACTORS 16
#define CPU_HOGS 3

static int g_migr_fds[MIGR_ACTORS][2];
static pthread_t g_before_tid[MIGR_ACTORS];
static pthread_t g_after_tid[MIGR_ACTORS];
static size_t g_before_worker[MIGR_ACTORS];
static size_t g_after_worker[MIGR_ACTORS];
static _Atomic int g_migr_parked = 0;
static _Atomic int g_migr_done = 0;
static _Atomic int g_migr_sum = 0;
static _Atomic int g_cpu_hogs_active = 0;
static _Atomic int g_cpu_hogs_release = 0;
static _Atomic int g_cpu_hogs_done = 0;

static long cpu_hog_step(HeyValue *msg) {
  hey_llvm_release_value_ptr(msg);
  atomic_fetch_add(&g_cpu_hogs_active, 1);
  unsigned long long start = hey_fiber_clock_ns();
  volatile uint64_t acc = 1;
  /* Peg this OS worker thread until the socket actors migrate & complete (3s safety ceiling). */
  while (atomic_load_explicit(&g_cpu_hogs_release, memory_order_acquire) == 0) {
    for (int k = 0; k < 4096; k++) acc = acc * 6364136223846793005ULL + 1442695040888963407ULL;
    if (hey_fiber_clock_ns() - start > 3000000000ULL) break;
  }
  (void)acc;
  atomic_fetch_add(&g_cpu_hogs_done, 1);
  return 0;
}

static long migr_io_step(HeyValue *msg) {
  long idx = (msg && msg->kind == HEY_INT) ? msg->as.int_value : -1;
  hey_llvm_release_value_ptr(msg);
  if (idx < 0 || idx >= MIGR_ACTORS) return 0;
  g_before_tid[idx] = pthread_self();
  g_before_worker[idx] = hey_current_worker_index_reload();
  atomic_fetch_add(&g_migr_parked, 1);
  int ready = hey_wait_fd_readable(g_migr_fds[idx][0], 5000);
  g_after_tid[idx] = pthread_self();
  g_after_worker[idx] = hey_current_worker_index_reload();
  if (ready == 1) {
    unsigned char b = 0;
    if (read(g_migr_fds[idx][0], &b, 1) == 1) {
      atomic_fetch_add(&g_migr_sum, (int)b);
      atomic_fetch_add(&g_migr_done, 1);
    }
  }
  return 0;
}

static int test_cross_thread_migration(void) {
  for (int i = 0; i < MIGR_ACTORS; i++) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_migr_fds[i]) != 0) {
      perror("socketpair");
      return 1;
    }
  }
  HeyValue io_actors[MIGR_ACTORS];
  for (int i = 0; i < MIGR_ACTORS; i++) {
    io_actors[i] = hey_actor_spawn_record_owned("migr_io", migr_io_step, 0, 0, NULL);
    hey_actor_enqueue_take(io_actors[i].as.actor_value, hey_int(i));
  }
  for (int spin = 0; spin < 1000 && atomic_load(&g_migr_parked) < MIGR_ACTORS; spin++) {
    struct timespec ts = {0, 1000000L};
    nanosleep(&ts, NULL);
  }
  if (atomic_load(&g_migr_parked) != MIGR_ACTORS) {
    fprintf(stderr, "FAIL migration: only %d/%d actors parked\n", atomic_load(&g_migr_parked), MIGR_ACTORS);
    return 1;
  }
  /* Allow all 16 fibers to finish parking in the global netpoller before pegging 3 of 4 worker threads. */
  for (int spin = 0; spin < 500 && atomic_load(&hey_netpoller.wait_count) < MIGR_ACTORS; spin++) {
    struct timespec ts = {0, 1000000L};
    nanosleep(&ts, NULL);
  }
  if (atomic_load(&hey_netpoller.wait_count) < MIGR_ACTORS) {
    fprintf(stderr, "FAIL migration: netpoller wait_count=%zu expected %d\n",
            atomic_load(&hey_netpoller.wait_count), MIGR_ACTORS);
    return 1;
  }

  /* Peg 3 of the 4 OS worker threads with CPU-bound actors; only 1 worker thread remains free! */
  HeyValue hogs[CPU_HOGS];
  for (int i = 0; i < CPU_HOGS; i++) {
    hogs[i] = hey_actor_spawn_record_owned("cpu_hog", cpu_hog_step, 0, 0, NULL);
    hey_actor_enqueue_take(hogs[i].as.actor_value, hey_int(i));
  }
  for (int spin = 0; spin < 1000 && atomic_load(&g_cpu_hogs_active) < CPU_HOGS; spin++) {
    struct timespec ts = {0, 1000000L};
    nanosleep(&ts, NULL);
  }
  if (atomic_load(&g_cpu_hogs_active) != CPU_HOGS) {
    fprintf(stderr, "FAIL migration: only %d/%d CPU hogs active\n", atomic_load(&g_cpu_hogs_active), CPU_HOGS);
    return 1;
  }

  /* Now deliver socket data while 3 of 4 worker threads are pegged on CPU! */
  unsigned long long t0 = hey_fiber_clock_ns();
  int expected_sum = 0;
  for (int i = 0; i < MIGR_ACTORS; i++) {
    unsigned char b = (unsigned char)(i + 10);
    expected_sum += (int)b;
    if (write(g_migr_fds[i][1], &b, 1) != 1) { perror("write"); return 1; }
  }
  for (int spin = 0; spin < 2000 && atomic_load(&g_migr_done) < MIGR_ACTORS; spin++) {
    struct timespec ts = {0, 1000000L};
    nanosleep(&ts, NULL);
  }
  unsigned long long elapsed_ms = (hey_fiber_clock_ns() - t0) / 1000000ULL;

  /* Verify all 16 socket actors finished BEFORE we even release the 3 CPU hogs! */
  int done_before_release = atomic_load(&g_migr_done);
  int hogs_still_pegged = (atomic_load(&g_cpu_hogs_done) == 0);
  atomic_store_explicit(&g_cpu_hogs_release, 1, memory_order_release);
  hey_runtime_drain_actors();

  for (int i = 0; i < MIGR_ACTORS; i++) {
    hey_value_release(io_actors[i]);
    close(g_migr_fds[i][0]);
    close(g_migr_fds[i][1]);
  }
  for (int i = 0; i < CPU_HOGS; i++) hey_value_release(hogs[i]);

  int tid_migrated = 0;
  int worker_migrated = 0;
  for (int i = 0; i < MIGR_ACTORS; i++) {
    if (!pthread_equal(g_before_tid[i], g_after_tid[i])) tid_migrated++;
    if (g_before_worker[i] != g_after_worker[i]) worker_migrated++;
  }
  if (done_before_release != MIGR_ACTORS || atomic_load(&g_migr_sum) != expected_sum) {
    fprintf(stderr, "FAIL migration: done=%d/%d sum=%d/%d elapsed=%llums\n",
            done_before_release, MIGR_ACTORS, atomic_load(&g_migr_sum), expected_sum, elapsed_ms);
    return 1;
  }
  if (!hogs_still_pegged) {
    fprintf(stderr, "FAIL migration: CPU hogs exited before socket actors finished (possible deadlock)\n");
    return 1;
  }
  if (tid_migrated == 0 || worker_migrated == 0) {
    fprintf(stderr, "FAIL migration: expected cross-thread fiber migration, got tid_migrated=%d worker_migrated=%d\n",
            tid_migrated, worker_migrated);
    return 1;
  }
  if (atomic_load(&hey_worker_pool.handoffs) != 0) {
    fprintf(stderr, "FAIL migration: expected 0 OS thread handoffs, got %llu\n",
            (unsigned long long)atomic_load(&hey_worker_pool.handoffs));
    return 1;
  }
  printf("cross_thread_migration: PASS (actors=%d/%d tid_migrated=%d worker_migrated=%d netpoller_cross_resumes=%llu latency_ms=%llu handoffs=0)\n",
         done_before_release, MIGR_ACTORS, tid_migrated, worker_migrated,
         (unsigned long long)atomic_load(&hey_netpoller.cross_thread_resumes), elapsed_ms);
  return 0;
}

/* ---- 2. Concurrent socket I/O + rapid close/cancel + timeout stress ------- */
#define STRESS_IO_ACTORS 32
#define STRESS_ROUNDS 4
#define STRESS_CLOSE_ACTORS 16
#define STRESS_TIMEOUT_ACTORS 8

static int g_stress_fds[STRESS_IO_ACTORS][2];
static _Atomic int g_stress_io_done = 0;
static _Atomic int g_stress_io_sum = 0;
static int g_close_fds[STRESS_CLOSE_ACTORS][2];
static _Atomic int g_close_parked = 0;
static _Atomic int g_close_ebadf = 0;
static int g_tmo_fds[STRESS_TIMEOUT_ACTORS][2];
static _Atomic int g_tmo_done = 0;

static long stress_io_step(HeyValue *msg) {
  long idx = (msg && msg->kind == HEY_INT) ? msg->as.int_value : -1;
  hey_llvm_release_value_ptr(msg);
  if (idx < 0 || idx >= STRESS_IO_ACTORS) return 0;
  int fd = g_stress_fds[idx][0];
  int sum = 0;
  for (int r = 0; r < STRESS_ROUNDS; r++) {
    int rd = hey_wait_fd_readable(fd, 5000);
    if (rd != 1) return 0;
    unsigned char b = 0;
    if (read(fd, &b, 1) != 1) return 0;
    sum += (int)b;
    int wr = hey_wait_fd_writable(fd, 5000);
    if (wr != 1) return 0;
    unsigned char ack = (unsigned char)(b + 1);
    if (write(fd, &ack, 1) != 1) return 0;
  }
  atomic_fetch_add(&g_stress_io_sum, sum);
  atomic_fetch_add(&g_stress_io_done, 1);
  return 0;
}

static long stress_close_step(HeyValue *msg) {
  long idx = (msg && msg->kind == HEY_INT) ? msg->as.int_value : -1;
  hey_llvm_release_value_ptr(msg);
  if (idx < 0 || idx >= STRESS_CLOSE_ACTORS) return 0;
  atomic_fetch_add(&g_close_parked, 1);
  errno = 0;
  int rc = hey_wait_fd_readable(g_close_fds[idx][0], 5000);
  if (rc == -1 && errno == EBADF) atomic_fetch_add(&g_close_ebadf, 1);
  return 0;
}

static long stress_timeout_step(HeyValue *msg) {
  long idx = (msg && msg->kind == HEY_INT) ? msg->as.int_value : -1;
  hey_llvm_release_value_ptr(msg);
  if (idx < 0 || idx >= STRESS_TIMEOUT_ACTORS) return 0;
  int rc = hey_wait_fd_readable(g_tmo_fds[idx][0], 10 + (idx % 4) * 5);
  if (rc == 0) atomic_fetch_add(&g_tmo_done, 1);
  return 0;
}

static int test_concurrent_io_and_close_stress(void) {
  HeyValue io_actors[STRESS_IO_ACTORS];
  for (int i = 0; i < STRESS_IO_ACTORS; i++) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_stress_fds[i]) != 0) return 1;
    io_actors[i] = hey_actor_spawn_record_owned("stress_io", stress_io_step, 0, 0, NULL);
    hey_actor_enqueue_take(io_actors[i].as.actor_value, hey_int(i));
  }
  HeyValue close_actors[STRESS_CLOSE_ACTORS];
  for (int i = 0; i < STRESS_CLOSE_ACTORS; i++) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_close_fds[i]) != 0) return 1;
    close_actors[i] = hey_actor_spawn_record_owned("stress_close", stress_close_step, 0, 0, NULL);
    hey_actor_enqueue_take(close_actors[i].as.actor_value, hey_int(i));
  }
  HeyValue tmo_actors[STRESS_TIMEOUT_ACTORS];
  for (int i = 0; i < STRESS_TIMEOUT_ACTORS; i++) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_tmo_fds[i]) != 0) return 1;
    tmo_actors[i] = hey_actor_spawn_record_owned("stress_tmo", stress_timeout_step, 0, 0, NULL);
    hey_actor_enqueue_take(tmo_actors[i].as.actor_value, hey_int(i));
  }

  /* Wait for close actors to park, then cancel+close concurrently while ping-ponging stress_io actors. */
  for (int spin = 0; spin < 500 && atomic_load(&g_close_parked) < STRESS_CLOSE_ACTORS; spin++) {
    struct timespec ts = {0, 1000000L};
    nanosleep(&ts, NULL);
  }
  struct timespec settle = {0, 10000000L};
  nanosleep(&settle, NULL);

  int expected_sum = 0;
  for (int r = 0; r < STRESS_ROUNDS; r++) {
    for (int i = 0; i < STRESS_IO_ACTORS; i++) {
      unsigned char b = (unsigned char)((i + r * 3) % 100 + 1);
      expected_sum += (int)b;
      if (write(g_stress_fds[i][1], &b, 1) != 1) return 1;
    }
    if (r == 1) {
      for (int i = 0; i < STRESS_CLOSE_ACTORS; i++) {
        hey_netpoller_cancel_fd(g_close_fds[i][0]);
        close(g_close_fds[i][0]);
        close(g_close_fds[i][1]);
      }
    }
    for (int i = 0; i < STRESS_IO_ACTORS; i++) {
      unsigned char ack = 0;
      if (read(g_stress_fds[i][1], &ack, 1) != 1) return 1;
    }
  }

  hey_runtime_drain_actors();
  for (int i = 0; i < STRESS_IO_ACTORS; i++) {
    hey_value_release(io_actors[i]);
    close(g_stress_fds[i][0]);
    close(g_stress_fds[i][1]);
  }
  for (int i = 0; i < STRESS_CLOSE_ACTORS; i++) hey_value_release(close_actors[i]);
  for (int i = 0; i < STRESS_TIMEOUT_ACTORS; i++) {
    hey_value_release(tmo_actors[i]);
    close(g_tmo_fds[i][0]);
    close(g_tmo_fds[i][1]);
  }

  if (atomic_load(&g_stress_io_done) != STRESS_IO_ACTORS || atomic_load(&g_stress_io_sum) != expected_sum) {
    fprintf(stderr, "FAIL stress_io: done=%d/%d sum=%d/%d\n",
            atomic_load(&g_stress_io_done), STRESS_IO_ACTORS, atomic_load(&g_stress_io_sum), expected_sum);
    return 1;
  }
  if (atomic_load(&g_close_ebadf) != STRESS_CLOSE_ACTORS) {
    fprintf(stderr, "FAIL stress_close: ebadf=%d/%d\n", atomic_load(&g_close_ebadf), STRESS_CLOSE_ACTORS);
    return 1;
  }
  if (atomic_load(&g_tmo_done) != STRESS_TIMEOUT_ACTORS) {
    fprintf(stderr, "FAIL stress_tmo: done=%d/%d\n", atomic_load(&g_tmo_done), STRESS_TIMEOUT_ACTORS);
    return 1;
  }
  printf("concurrent_io_stress: PASS (io=%d*%d close_cancel=%d/%d timeouts=%d/%d)\n",
         STRESS_IO_ACTORS, STRESS_ROUNDS, atomic_load(&g_close_ebadf), STRESS_CLOSE_ACTORS,
         atomic_load(&g_tmo_done), STRESS_TIMEOUT_ACTORS);
  return 0;
}

/* ---- 3. Demand-paged virtual stack headroom & lean RSS -------------------- */
#define DEEP_REC_FRAMES 256
#define IDLE_ACTOR_COUNT 5000
#define PARKED_FIBER_COUNT 200

static _Atomic uint64_t g_deep_checksum = 0;
static int g_deep_fds[2];
static int g_rss_fds[PARKED_FIBER_COUNT][2];
static _Atomic int g_rss_parked = 0;
static _Atomic int g_rss_done = 0;

__attribute__((noinline)) static uint64_t deep_recurse_1kb(int depth, uint64_t seed) {
  volatile uint8_t frame_buf[1024];
  frame_buf[0] = (uint8_t)(depth & 0xFF);
  frame_buf[511] = (uint8_t)((seed >> 8) & 0xFF);
  frame_buf[1023] = (uint8_t)((depth ^ 0x5A) & 0xFF);
  uint64_t local = (uint64_t)frame_buf[0] + (uint64_t)frame_buf[511] + (uint64_t)frame_buf[1023];
  if (depth <= 1) return seed + local;
  return deep_recurse_1kb(depth - 1, seed + local);
}

static long deep_recursion_actor_step(HeyValue *msg) {
  hey_llvm_release_value_ptr(msg);
  /* Park on netpoller first to guarantee we are executing on a real HeyFiber virtual stack, then recurse >256 KB! */
  if (hey_wait_fd_readable(g_deep_fds[0], 5000) == 1) {
    unsigned char ch = 0;
    if (read(g_deep_fds[0], &ch, 1) == 1) {
      uint64_t got = deep_recurse_1kb(DEEP_REC_FRAMES, (uint64_t)ch);
      atomic_store(&g_deep_checksum, got);
    }
  }
  return 0;
}

static long idle_noop_step(HeyValue *msg) {
  hey_llvm_release_value_ptr(msg);
  return 1; /* stay alive */
}

static long rss_parked_step(HeyValue *msg) {
  long idx = (msg && msg->kind == HEY_INT) ? msg->as.int_value : -1;
  hey_llvm_release_value_ptr(msg);
  if (idx < 0 || idx >= PARKED_FIBER_COUNT) return 0;
  atomic_fetch_add(&g_rss_parked, 1);
  if (hey_wait_fd_readable(g_rss_fds[idx][0], 5000) == 1) {
    unsigned char b = 0;
    if (read(g_rss_fds[idx][0], &b, 1) == 1) atomic_fetch_add(&g_rss_done, 1);
  }
  return 0;
}

static int test_virtual_stack_headroom_and_rss(void) {
  /* Verify >256 KB deep recursion on a demand-paged 512 KB fiber stack succeeds cleanly. */
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_deep_fds) != 0) return 1;
  HeyValue deep_actor = hey_actor_spawn_record_owned("deep_rec", deep_recursion_actor_step, 0, 0, NULL);
  hey_actor_enqueue_take(deep_actor.as.actor_value, hey_int(1));
  struct timespec settle = {0, 10000000L};
  nanosleep(&settle, NULL);
  unsigned char seed = 42;
  if (write(g_deep_fds[1], &seed, 1) != 1) return 1;
  hey_runtime_drain_actors();
  hey_value_release(deep_actor);
  close(g_deep_fds[0]);
  close(g_deep_fds[1]);

  uint64_t expected = deep_recurse_1kb(DEEP_REC_FRAMES, (uint64_t)seed);
  uint64_t got = atomic_load(&g_deep_checksum);
  if (got != expected) {
    fprintf(stderr, "FAIL deep_recursion: got=%llu expected=%llu\n",
            (unsigned long long)got, (unsigned long long)expected);
    return 1;
  }

  /* Spawn 5,000 idle actors and verify physical RSS stays lean. */
  size_t rss_before_idle = current_rss_bytes();
  HeyValue *idle_actors = (HeyValue *)calloc(IDLE_ACTOR_COUNT, sizeof(HeyValue));
  if (!idle_actors) return 1;
  for (int i = 0; i < IDLE_ACTOR_COUNT; i++) {
    idle_actors[i] = hey_actor_spawn_record_owned("idle_actor", idle_noop_step, 0, 0, NULL);
  }
  size_t rss_after_idle = current_rss_bytes();
  size_t idle_delta_kb = rss_after_idle > rss_before_idle ? (rss_after_idle - rss_before_idle) / 1024u : 0u;
  for (int i = 0; i < IDLE_ACTOR_COUNT; i++) {
    hey_actor_stop_value(idle_actors[i]);
    hey_value_release(idle_actors[i]);
  }
  free(idle_actors);

  /* Park 200 concurrent socket fibers (= 100 MB virtual reservation!) and verify demand-paged RSS is tiny. */
  size_t rss_before_fibers = current_rss_bytes();
  HeyValue parked_actors[PARKED_FIBER_COUNT];
  for (int i = 0; i < PARKED_FIBER_COUNT; i++) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_rss_fds[i]) != 0) return 1;
    parked_actors[i] = hey_actor_spawn_record_owned("rss_parked", rss_parked_step, 0, 0, NULL);
    hey_actor_enqueue_take(parked_actors[i].as.actor_value, hey_int(i));
  }
  for (int spin = 0; spin < 1000 && atomic_load(&g_rss_parked) < PARKED_FIBER_COUNT; spin++) {
    struct timespec ts = {0, 1000000L};
    nanosleep(&ts, NULL);
  }
  size_t rss_with_fibers = current_rss_bytes();
  size_t fibers_delta_kb = rss_with_fibers > rss_before_fibers ? (rss_with_fibers - rss_before_fibers) / 1024u : 0u;
  for (int i = 0; i < PARKED_FIBER_COUNT; i++) {
    unsigned char b = 1;
    if (write(g_rss_fds[i][1], &b, 1) != 1) return 1;
  }
  hey_runtime_drain_actors();
  for (int i = 0; i < PARKED_FIBER_COUNT; i++) {
    hey_value_release(parked_actors[i]);
    close(g_rss_fds[i][0]);
    close(g_rss_fds[i][1]);
  }
  if (atomic_load(&g_rss_done) != PARKED_FIBER_COUNT) {
    fprintf(stderr, "FAIL rss_parked: done=%d/%d\n", atomic_load(&g_rss_done), PARKED_FIBER_COUNT);
    return 1;
  }
#if !HEY_FIBER_TSAN && !defined(__SANITIZE_ADDRESS__)
  /* 5,000 idle actors must stay well under 32 MB RSS; 200 parked 512 KB virtual fibers (100 MB VA) must stay well under 32 MB RSS. */
  if (idle_delta_kb > 32768u) {
    fprintf(stderr, "FAIL idle_5000_rss_kb=%zu exceeds 32768 KB\n", idle_delta_kb);
    return 1;
  }
  if (fibers_delta_kb > 32768u) {
    fprintf(stderr, "FAIL parked_200_fibers_rss_kb=%zu exceeds 32768 KB (virtual=%zu KB)\n",
            fibers_delta_kb, (PARKED_FIBER_COUNT * hey_fiber_stack_bytes) / 1024u);
    return 1;
  }
#endif
  printf("virtual_stack_and_rss: PASS (stack_kb=%zu deep_frames=%d (~256KB+) idle_5000_rss_delta_kb=%zu parked_200_va_kb=%zu parked_200_rss_delta_kb=%zu)\n",
         hey_fiber_stack_bytes / 1024u, DEEP_REC_FRAMES, idle_delta_kb,
         (PARKED_FIBER_COUNT * hey_fiber_stack_bytes) / 1024u, fibers_delta_kb);
  return 0;
}
#else
static int g_asan_fds[4][2];
static _Atomic int g_asan_done = 0;

static long asan_io_step(HeyValue *msg) {
  long idx = (msg && msg->kind == HEY_INT) ? msg->as.int_value : -1;
  hey_llvm_release_value_ptr(msg);
  if (idx < 0 || idx >= 4) return 0;
  if (hey_wait_fd_readable(g_asan_fds[idx][0], 2000) == 1) {
    unsigned char ch = 0;
    if (read(g_asan_fds[idx][0], &ch, 1) == 1) atomic_fetch_add(&g_asan_done, 1);
  }
  return 0;
}
#endif /* HEY_FIBERS_SUPPORTED */

int main(int argc, char **argv) {
  if (argc >= 2 && strcmp(argv[1], "--check-stack-kb") == 0) {
    (void)hey_fibers_enabled();
    printf("stack_kb=%zu\n", hey_fiber_stack_bytes / 1024u);
    return 0;
  }
  setenv("HEY_WORKERS", "4", 1);
#if HEY_FIBERS_SUPPORTED
  setenv("HEY_MAX_BLOCKING_THREADS", "0", 1);
#endif
  hey_runtime_init();

#if HEY_FIBERS_SUPPORTED
  (void)hey_fibers_enabled();
#if HEY_FIBER_TSAN
  size_t expected_stack = (size_t)1024 << 10;
#else
  size_t expected_stack = (size_t)512 << 10;
#endif
  if (hey_fiber_stack_bytes != expected_stack) {
    fprintf(stderr, "FAIL default hey_fiber_stack_bytes=%zu expected=%zu\n",
            hey_fiber_stack_bytes, expected_stack);
    return 1;
  }
  if (test_cross_thread_migration() != 0) return 1;
  if (test_concurrent_io_and_close_stress() != 0) return 1;
  if (test_virtual_stack_headroom_and_rss() != 0) return 1;
#else
  HeyValue asan_actors[4];
  for (int i = 0; i < 4; i++) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_asan_fds[i]) != 0) return 1;
    asan_actors[i] = hey_actor_spawn_record_owned("asan_io", asan_io_step, 0, 0, NULL);
    hey_actor_enqueue_take(asan_actors[i].as.actor_value, hey_int(i));
  }
  for (int i = 0; i < 4; i++) {
    unsigned char b = (unsigned char)(i + 1);
    if (write(g_asan_fds[i][1], &b, 1) != 1) return 1;
  }
  hey_runtime_drain_actors();
  for (int i = 0; i < 4; i++) {
    hey_netpoller_cancel_fd(g_asan_fds[i][0]);
    hey_value_release(asan_actors[i]);
    close(g_asan_fds[i][0]);
    close(g_asan_fds[i][1]);
  }
  if (atomic_load(&g_asan_done) != 4) {
    fprintf(stderr, "FAIL asan_io: done=%d/4\n", atomic_load(&g_asan_done));
    return 1;
  }
  printf("asan_actor_io_fallback: PASS (4/4 socket actors, 0 ASan/UBSan errors)\n");
#endif
  hey_worker_pool_shutdown();
  printf("v011_netpoller_and_fibers_test: ALL PASS\n");
  return 0;
}
