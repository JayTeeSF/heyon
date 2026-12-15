/* Cross-thread frees through the runtime's own worker pool (small block pages). The main thread sends
 * messages of Strings it allocated; a worker frees them (remote frees into main's pages) and allocates new
 * Strings that the main thread checks and frees (remote frees into the worker's pages). Afterwards main's
 * pages hold exactly the blocks they held before, and every String arrived intact. */
#include "../../runtime/hey_runtime_bundle.c"

#include <stdio.h>

#define MESSAGES 20000
#define PER_MESSAGE 8
#define RING 1024

static pthread_mutex_t ring_lock = PTHREAD_MUTEX_INITIALIZER;
static HeyValue ring[RING];
static size_t ring_count = 0;
static atomic_long processed = 0;
static atomic_int corrupted = 0;

static void fill(char *text, size_t n, unsigned int salt) {
  for (size_t k = 0; k < n; k++) text[k] = (char)('a' + (n + k + salt) % 26);
}

static int intact(HeyValue value, unsigned int salt) {
  if (value.kind != HEY_STRING) return 0;
  size_t n = hey_string_value_length(&value);
  for (size_t k = 0; k < n; k++) if (hey_string_value_data(&value)[k] != (char)('a' + (n + k + salt) % 26)) return 0;
  return 1;
}

static HeyValue worker(HeyValue message, void *context) {
  (void)context;
  if (message.kind != HEY_ARRAY || !message.as.array_value) atomic_fetch_add(&corrupted, 1);
  else for (size_t i = 0; i < message.as.array_value->count; i++)
    if (!intact(hey_json_array_get_elem(message.as.array_value, i), 1)) atomic_fetch_add(&corrupted, 1);
  long id = atomic_load(&processed);
  hey_value_release(message);
  char text[200];
  for (int i = 0; i < PER_MESSAGE; i++) {
    size_t n = 2 + (size_t)((id * 7 + i * 13) % 180);
    fill(text, n, 2);
    HeyValue made = hey_string_from_range(text, n);
    for (;;) {
      pthread_mutex_lock(&ring_lock);
      if (ring_count < RING) { ring[ring_count++] = made; pthread_mutex_unlock(&ring_lock); break; }
      pthread_mutex_unlock(&ring_lock);
      sched_yield();
    }
  }
  atomic_fetch_add(&processed, 1);
  return hey_nil();
}

static void drain_ring(void) {
  pthread_mutex_lock(&ring_lock);
  size_t n = ring_count;
  HeyValue taken[RING];
  memcpy(taken, ring, n * sizeof(HeyValue));
  ring_count = 0;
  pthread_mutex_unlock(&ring_lock);
  for (size_t i = 0; i < n; i++) {
    if (!intact(taken[i], 2)) atomic_fetch_add(&corrupted, 1);
    hey_value_release(taken[i]);
  }
}

int main(void) {
  hey_runtime_init();
  size_t before[HEY_SMALL_CLASSES], after[HEY_SMALL_CLASSES];
  HeyValue pool = hey_workers_create_common("small-pages-stress", worker, NULL, NULL, NULL, 4, 0, 0, 0, MESSAGES + 1, 0);
  hey_small_debug_live(before);
  char text[200];
  for (long m = 0; m < MESSAGES; m++) {
    HeyJsonArray *array = hey_json_array_new();
    for (int i = 0; i < PER_MESSAGE; i++) {
      size_t n = 2 + (size_t)((m * 11 + i * 5) % 180);
      fill(text, n, 1);
      hey_json_array_append_take(array, hey_string_from_range(text, n));
    }
    hey_value_release(hey_workers_enqueue_builtin(hey_value_clone(pool), hey_json_array_value_take(array)));
    if ((m & 63) == 0) drain_ring();
  }
  for (long spins = 0; atomic_load(&processed) < MESSAGES && spins < 200000000L; spins++) {
    drain_ring();
    sched_yield();
  }
  drain_ring();
  hey_value_release(hey_workers_stop_builtin(hey_value_clone(pool)));
  hey_value_release(pool);
  hey_small_debug_live(after);
  int ok = atomic_load(&processed) == MESSAGES && atomic_load(&corrupted) == 0;
  if (!ok) printf("small_pages_workers=RED processed=%ld corrupted=%d\n", atomic_load(&processed), atomic_load(&corrupted));
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) {
    if (after[c] > before[c]) {
      printf("small_pages_workers=RED class_bytes=%zu main_live_before=%zu after=%zu\n", hey_small_class_bytes(c), before[c], after[c]);
      ok = 0;
    }
  }
  hey_runtime_shutdown();
  if (!ok) return 1;
  puts("small_pages_workers=PASS");
  return 0;
}
