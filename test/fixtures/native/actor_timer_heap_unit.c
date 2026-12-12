/* Component test of the actual runtime heap, with explicit deadline values.
 * It starts no actors and measures no performance. ASan here verifies the
 * heap array, not the sleeping-fiber path (which ASan disables). */
#ifndef HEY_TIMER_RUNTIME_SOURCE
#define HEY_TIMER_RUNTIME_SOURCE "../../../runtime/jyt_runtime_bundle.c"
#endif
#include HEY_TIMER_RUNTIME_SOURCE

enum { COUNT = 257 };

static int insert(JytFiber *node) {
  if (!jyt_fiber_timer_reserve()) return 0;
  (void)jyt_fiber_timer_push(node);
  return 1;
}

int main(void) {
  JytFiber nodes[COUNT] = {0};
  if (hey_fiber_timer_pop() != NULL) return 1;
  /* Permute arrival order across seven exact, deliberately tied deadlines.
   * Expected output is grouped by deadline, then original arrival order. */
  for (unsigned arrival = 0; arrival < COUNT; arrival++) {
    unsigned id = (arrival * 113) % COUNT;
    nodes[id].wake_ns = 100 + id % 7;
    nodes[id].wake_order = arrival;
    if (!insert(&nodes[id])) return 2;
  }
  if (jyt_fibers.sleep_count != COUNT || jyt_fibers.sleep_capacity < COUNT) return 3;
  for (unsigned deadline = 0; deadline < 7; deadline++) {
    for (unsigned arrival = 0; arrival < COUNT; arrival++) {
      unsigned id = (arrival * 113) % COUNT;
      if (id % 7 == deadline && hey_fiber_timer_pop() != &nodes[id]) {
        fprintf(stderr, "FAIL exact deadline FIFO: deadline=%u arrival=%u\n", deadline, arrival);
        return 4;
      }
    }
  }
  if (jyt_fibers.sleep_count != 0 || hey_fiber_timer_pop() != NULL) return 5;
  /* Reuse the drained storage under reverse deadline insertion. */
  for (unsigned id = 0; id < COUNT; id++) {
    nodes[id].wake_ns = COUNT - id;
    nodes[id].wake_order = id;
    if (!insert(&nodes[id])) return 6;
  }
  for (unsigned id = COUNT; id > 0; id--) {
    if (hey_fiber_timer_pop() != &nodes[id - 1]) return 7;
  }
  if (hey_fiber_timer_pop() != NULL) return 8;
  free(jyt_fibers.sleep_heap);
  jyt_fibers.sleep_heap = NULL;
  jyt_fibers.sleep_capacity = 0;
  puts("PASS actual timer heap:257 nodes, exact deadline FIFO, growth, reverse insertion, empty reuse");
  return 0;
}
