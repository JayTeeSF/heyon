/* Cross-thread frees through the runtime's own worker pool (small block pages). The main thread sends
 * messages of Strings it allocated; a worker frees them (remote frees into main's pages) and allocates new
 * Strings that the main thread checks and frees (remote frees into the worker's pages). Afterwards main's
 * pages hold exactly the blocks they held before, and every String arrived intact. */
#include "../../runtime/jyt_runtime_bundle.c"

#include <stdio.h>

#define MESSAGES 20000
#define PER_MESSAGE 8
#define RING 1024

static pthread_mutex_t ring_lock = PTHREAD_MUTEX_INITIALIZER;
static JytValue ring[RING];
static size_t ring_count = 0;
static atomic_long processed = 0;
static atomic_int corrupted = 0;

static void fill(char *text, size_t n, unsigned int salt) {
  for (size_t k = 0; k < n; k++) text[k] = (char)('a' + (n + k + salt) % 26);
}

static int intact(JytValue value, unsigned int salt) {
  if (value.kind != JYT_STRING) return 0;
  size_t n = jyt_string_value_length(&value);
  for (size_t k = 0; k < n; k++) if (jyt_string_value_data(&value)[k] != (char)('a' + (n + k + salt) % 26)) return 0;
  return 1;
}

static JytValue worker(JytValue message, void *context) {
  (void)context;
  if (message.kind != JYT_ARRAY || !message.as.array_value) atomic_fetch_add(&corrupted, 1);
  else for (size_t i = 0; i < message.as.array_value->count; i++)
    if (!intact(jyt_json_array_get_elem(message.as.array_value, i), 1)) atomic_fetch_add(&corrupted, 1);
  long id = atomic_load(&processed);
  jyt_value_release(message);
  char text[200];
  for (int i = 0; i < PER_MESSAGE; i++) {
    size_t n = 2 + (size_t)((id * 7 + i * 13) % 180);
    fill(text, n, 2);
    JytValue made = jyt_string_from_range(text, n);
    for (;;) {
      pthread_mutex_lock(&ring_lock);
      if (ring_count < RING) { ring[ring_count++] = made; pthread_mutex_unlock(&ring_lock); break; }
      pthread_mutex_unlock(&ring_lock);
      sched_yield();
    }
  }
  atomic_fetch_add(&processed, 1);
  return jyt_nil();
}

static void drain_ring(void) {
  pthread_mutex_lock(&ring_lock);
  size_t n = ring_count;
  JytValue taken[RING];
  memcpy(taken, ring, n * sizeof(JytValue));
  ring_count = 0;
  pthread_mutex_unlock(&ring_lock);
  for (size_t i = 0; i < n; i++) {
    if (!intact(taken[i], 2)) atomic_fetch_add(&corrupted, 1);
    jyt_value_release(taken[i]);
  }
}

int main(void) {
  jyt_runtime_init();
  size_t before[JYT_SMALL_CLASSES], after[JYT_SMALL_CLASSES];
  JytValue pool = jyt_workers_create_common("small-pages-stress", worker, NULL, NULL, NULL, 4, 0, 0, 0, MESSAGES + 1, 0);
  jyt_small_debug_live(before);
  char text[200];
  for (long m = 0; m < MESSAGES; m++) {
    JytJsonArray *array = jyt_json_array_new();
    for (int i = 0; i < PER_MESSAGE; i++) {
      size_t n = 2 + (size_t)((m * 11 + i * 5) % 180);
      fill(text, n, 1);
      jyt_json_array_append_take(array, jyt_string_from_range(text, n));
    }
    jyt_value_release(jyt_workers_enqueue_builtin(jyt_value_clone(pool), jyt_json_array_value_take(array)));
    if ((m & 63) == 0) drain_ring();
  }
  for (long spins = 0; atomic_load(&processed) < MESSAGES && spins < 200000000L; spins++) {
    drain_ring();
    sched_yield();
  }
  drain_ring();
  jyt_value_release(jyt_workers_stop_builtin(jyt_value_clone(pool)));
  jyt_value_release(pool);
  jyt_small_debug_live(after);
  int ok = atomic_load(&processed) == MESSAGES && atomic_load(&corrupted) == 0;
  if (!ok) printf("small_pages_workers=RED processed=%ld corrupted=%d\n", atomic_load(&processed), atomic_load(&corrupted));
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
    if (after[c] > before[c]) {
      printf("small_pages_workers=RED class_bytes=%zu main_live_before=%zu after=%zu\n", jyt_small_class_bytes(c), before[c], after[c]);
      ok = 0;
    }
  }
  jyt_runtime_shutdown();
  if (!ok) return 1;
  puts("small_pages_workers=PASS");
  return 0;
}
