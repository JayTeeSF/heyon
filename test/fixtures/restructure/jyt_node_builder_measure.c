#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "hey_node_builder.h"

static long long monotonic_ns(void) {
  struct timespec value;
  if (clock_gettime(CLOCK_MONOTONIC, &value) != 0) return 0;
  return (long long)value.tv_sec * 1000000000LL + value.tv_nsec;
}

static long stat_value(JytValue stats, const char *key) {
  JytValue value = jyt_json_get_key(jyt_value_clone(stats), key);
  long result = value.kind == JYT_INT ? value.as.int_value : -1;
  jyt_value_release(value);
  return result;
}

static void run_generic_map_path(size_t iterations) {
  size_t index;
  long long started;
  long long elapsed;
  JytValue stats;

  jyt_allocations_reset();
  started = monotonic_ns();
  for (index = 0; index < iterations; index += 1) {
    JytValue node = jyt_json_empty_object();
    node = jyt_json_put_key(node, "kind", jyt_int(20));
    node = jyt_json_put_key(node, "source", jyt_int(1));
    node = jyt_json_put_key(node, "line", jyt_int(2));
    node = jyt_json_put_key(node, "text", jyt_int(3));
    node = jyt_json_put_key(node, "name", jyt_int(4));
    node = jyt_json_put_key(node, "expr", jyt_int(5));
    jyt_value_release(node);
  }
  elapsed = monotonic_ns() - started;
  stats = jyt_allocations_value();
  printf("generic_map_iterations=%zu\n", iterations);
  printf("generic_map_elapsed_ns=%lld\n", elapsed);
  printf("generic_map_json_objects=%ld\n", stat_value(stats, "json_objects"));
  printf("generic_map_json_pairs=%ld\n", stat_value(stats, "json_pairs"));
  printf("generic_map_xmalloc_calls=%ld\n", stat_value(stats, "xmalloc_calls"));
  jyt_value_release(stats);
}

static void run_exact_node_path(size_t iterations) {
  const unsigned char required[] = {1, 1, 1, 1, 1, 1};
  size_t index;
  long long started;
  long long elapsed;

  hey_node_builder_test_counters_reset();
  started = monotonic_ns();
  for (index = 0; index < iterations; index += 1) {
    HeyNodeBuilder *builder = hey_node_builder_create(6, required);
    HeyNode *node;
    if (!builder ||
        !hey_node_builder_write_take(builder, 0, jyt_int(20)) ||
        !hey_node_builder_write_take(builder, 1, jyt_int(1)) ||
        !hey_node_builder_write_take(builder, 2, jyt_int(2)) ||
        !hey_node_builder_write_take(builder, 3, jyt_int(3)) ||
        !hey_node_builder_write_take(builder, 4, jyt_int(4)) ||
        !hey_node_builder_write_take(builder, 5, jyt_int(5))) {
      fprintf(stderr, "exact node construction failed\n");
      hey_node_builder_discard(builder);
      exit(1);
    }
    node = hey_node_builder_finish(builder);
    if (!node) {
      fprintf(stderr, "exact node finish failed\n");
      hey_node_builder_discard(builder);
      exit(1);
    }
    hey_node_release(node);
  }
  elapsed = monotonic_ns() - started;
  printf("exact_node_iterations=%zu\n", iterations);
  printf("exact_node_elapsed_ns=%lld\n", elapsed);
  printf("exact_node_allocations=%zu\n", hey_node_builder_test_allocation_count());
  printf("exact_node_reallocations=%zu\n", hey_node_builder_test_reallocation_count());
}

int main(int argc, char **argv) {
  size_t iterations = 10000;
  if (argc > 1) iterations = (size_t)strtoul(argv[1], NULL, 10);
  if (iterations == 0) iterations = 1;
  jyt_runtime_init();
  run_generic_map_path(iterations);
  run_exact_node_path(iterations);
  jyt_runtime_shutdown();
  return 0;
}
