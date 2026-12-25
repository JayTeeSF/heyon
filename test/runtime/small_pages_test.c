/* The small block page allocator (runtime SMALL BLOCK PAGES), linked as the runtime's own source.
 *   accounting   a record unshaped in place and a String backing grown past its class leave every class's
 *                live block count where it started
 *   cross-thread blocks freed by another thread return to their page and are reused, not replaced
 *   stress       many threads allocate, check and free each other's blocks; afterwards every block is back
 *   rss          freeing a large retained population returns most of its pages to the system, adjacent pages
 *                together: one system call per batch of adjacent pages, not one per page. It runs first, so its
 *                pages are fresh from the segments in address order and the count depends on no other thread. */
#include "../../runtime/hey_runtime_bundle.c"

#include <stdio.h>
#if defined(__APPLE__)
#include <mach/mach.h>
#endif

static int failures = 0;
#define CHECK(cond, ...) do { if (!(cond)) { printf("small_pages=RED "); printf(__VA_ARGS__); putchar('\n'); failures++; } } while (0)

static size_t resident_bytes(void) {
#if defined(__APPLE__)
  mach_task_basic_info_data_t info;
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) != KERN_SUCCESS) return 0;
  return (size_t)info.resident_size;
#else
  long pages = 0, resident = 0;
  FILE *f = fopen("/proc/self/statm", "r");
  if (!f) return 0;
  if (fscanf(f, "%ld %ld", &pages, &resident) != 2) resident = 0;
  fclose(f);
  return (size_t)resident * (size_t)sysconf(_SC_PAGESIZE);
#endif
}

static void accounting(void) {
  static const char *const keys[] = {"word", "freq"};
  size_t before[HEY_SMALL_CLASSES], after[HEY_SMALL_CLASSES];
  HeyValue *warm = hey_llvm_json_record_seed_value(keys, 2);
  hey_llvm_release_value_ptr(warm);
  hey_small_debug_live(before);
  for (int i = 0; i < 64; i++) {
    HeyValue *record = hey_llvm_json_record_seed_value(keys, 2);
    hey_json_object_unshape(record->as.json_value);
    hey_llvm_release_value_ptr(record);
    HeyStringBacking *backing = hey_string_backing_new_owned("abc", 3);
    backing = hey_string_backing_grow(backing, 100);
    if (memcmp(backing->base, "abc", 4) != 0) { CHECK(0, "case=accounting grown backing lost its bytes"); break; }
    hey_string_backing_release(backing);
  }
  hey_small_debug_live(after);
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++)
    CHECK(before[c] == after[c], "case=accounting class_bytes=%zu before=%zu after=%zu", hey_small_class_bytes(c), before[c], after[c]);
}

#define CROSS_COUNT 50000
static HeyStringBacking *cross_blocks[CROSS_COUNT];
static void *cross_release(void *arg) {
  (void)arg;
  for (int i = 0; i < CROSS_COUNT; i++) hey_string_backing_release(cross_blocks[i]);
  return NULL;
}

static void cross_thread(void) {
  for (int round = 0; round < 3; round++) {
    for (int i = 0; i < CROSS_COUNT; i++) cross_blocks[i] = hey_string_backing_new_owned("cross-thread", 12);
    size_t mapped = hey_small_debug_pages_mapped();
    pthread_t thread;
    pthread_create(&thread, NULL, cross_release, NULL);
    pthread_join(thread, NULL);
    for (int i = 0; i < CROSS_COUNT; i++) cross_blocks[i] = hey_string_backing_new_owned("cross-thread", 12);
    CHECK(hey_small_debug_pages_mapped() <= mapped + 1, "case=cross-thread round=%d pages before=%zu after=%zu", round,
          mapped, hey_small_debug_pages_mapped());
    for (int i = 0; i < CROSS_COUNT; i++) hey_string_backing_release(cross_blocks[i]);
  }
}

#define STRESS_THREADS 8
#define STRESS_SLOTS 4096
static HeyStringBacking *stress_slots[STRESS_SLOTS];
static pthread_mutex_t stress_lock = PTHREAD_MUTEX_INITIALIZER;
static atomic_int stress_bad = 0;

static int backing_ok(HeyStringBacking *b) {
  size_t n = b->length;
  for (size_t i = 0; i < n; i++) if ((unsigned char)b->base[i] != (unsigned char)('a' + (n + i) % 26)) return 0;
  return b->base[n] == '\0';
}

static void *stress_worker(void *arg) {
  unsigned int seed = (unsigned int)(uintptr_t)arg * 2654435761u + 1u;
  char text[256];
  for (int i = 0; i < 200000; i++) {
    seed = seed * 1103515245u + 12345u;
    size_t n = 1 + (seed >> 8) % 200;
    for (size_t k = 0; k < n; k++) text[k] = (char)('a' + (n + k) % 26);
    HeyStringBacking *mine = hey_string_backing_new_owned(text, n);
    size_t slot = (seed >> 4) % STRESS_SLOTS;
    pthread_mutex_lock(&stress_lock);
    HeyStringBacking *theirs = stress_slots[slot];
    stress_slots[slot] = mine;
    pthread_mutex_unlock(&stress_lock);
    if (theirs) {
      if (!backing_ok(theirs)) atomic_fetch_add(&stress_bad, 1);
      hey_string_backing_release(theirs);
    }
  }
  return NULL;
}

static void stress(void) {
  pthread_t threads[STRESS_THREADS];
  for (uintptr_t t = 0; t < STRESS_THREADS; t++) pthread_create(&threads[t], NULL, stress_worker, (void *)t);
  for (int t = 0; t < STRESS_THREADS; t++) pthread_join(threads[t], NULL);
  for (size_t s = 0; s < STRESS_SLOTS; s++) {
    if (stress_slots[s] && !backing_ok(stress_slots[s])) atomic_fetch_add(&stress_bad, 1);
    hey_string_backing_release(stress_slots[s]);
    stress_slots[s] = NULL;
  }
  CHECK(atomic_load(&stress_bad) == 0, "case=stress corrupted=%d", atomic_load(&stress_bad));
  /* Every worker has exited: its pages were abandoned. Adopting them all must find every block free. */
  hey_small_debug_adopt_all();
  size_t live[HEY_SMALL_CLASSES];
  hey_small_debug_live(live);
  size_t total = 0;
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) total += live[c];
  CHECK(total == 0, "case=stress live_after_all_freed=%zu", total);
  CHECK(hey_small_debug_pages_mapped() <= HEY_SMALL_POOL_PAGES + HEY_SMALL_CLASSES,
        "case=stress pages_still_mapped=%zu", hey_small_debug_pages_mapped());
}

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define SMALL_PAGES_TSAN 1
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer) || __has_feature(address_sanitizer)
#define SMALL_PAGES_TSAN 1
#endif
#endif

#ifndef SMALL_PAGES_TSAN
#define RSS_COUNT 400000
static void rss_returned(void) {
  HeyStringBacking **many = calloc(RSS_COUNT, sizeof *many);
  size_t start = resident_bytes();
  for (int i = 0; i < RSS_COUNT; i++) many[i] = hey_string_backing_new_owned("retained population", 19);
  size_t peak = resident_bytes();
  size_t mapped = hey_small_debug_pages_mapped(), calls = hey_small_debug_return_calls();
  for (int i = 0; i < RSS_COUNT; i++) hey_string_backing_release(many[i]);
  size_t end = resident_bytes();
  size_t returned = mapped - hey_small_debug_pages_mapped(), return_calls = hey_small_debug_return_calls() - calls;
  /* A full batch of adjacent pages is one call; a batch splits only where one segment ends and the next is not
   * adjacent to it, and the first and last batches may be partial. */
  size_t call_bound = returned / HEY_SMALL_RETURN_BATCH + returned / HEY_SMALL_SEGMENT_PAGES + 2;
  CHECK(returned > 0 && return_calls <= call_bound, "case=rss pages_returned=%zu return_calls=%zu bound=%zu", returned, return_calls, call_bound);
  free(many);
  CHECK(peak > start && end < start + (peak - start) / 4, "case=rss start=%zu peak=%zu end=%zu", start, peak, end);
}
#endif

int main(void) {
  hey_runtime_init();
  if (!hey_box_pool_current(1)) { puts("small_pages=SKIP reason=allocator-off"); return 0; }
  int cases = 3;
#ifndef SMALL_PAGES_TSAN
  /* Sanitizer shadow memory follows the application pages, so resident size says nothing there. First, while
   * every page it takes is fresh: see the case list above. */
  rss_returned();
  cases++;
#endif
  accounting();
  cross_thread();
  stress();
  hey_runtime_shutdown();
  if (failures) return 1;
  printf("small_pages=PASS cases=%d\n", cases);
  return 0;
}
