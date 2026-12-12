/* Copy census probe (test/gate_copy_census_counters.sh): drives the runtime's clone and copy paths directly and
 * prints what allocations() reports, one key=value per line. Run with JYT_ALLOC_STATS=1 in the gates' build
 * (JYT_RUNTIME_TEST_HOOKS). The phases:
 *   alias:  one retain of a 1000-element array (no payload copied);
 *   write:  a push onto that shared array, which must copy it (copy-on-write);
 * and the process's peak resident memory. This translation unit includes the runtime source, as the other
 * native probes do, so it tests exactly the runtime in this checkout. */
#include <stdio.h>
#include <stddef.h>

#include "jyt_runtime_bundle.c"

static long probe_field(JytValue stats, const char *key) {
  const JytValue *value = jyt_json_find_value(stats.as.json_value, key);  /* borrowed: stats stays owned here */
  return value && value->kind == JYT_INT ? value->as.int_value : -1;
}

static void probe_report(const char *phase) {
  static const char *keys[] = {"clones", "scalar_copies", "retains", "deep_copies", "deep_copy_bytes", "peak_rss_bytes"};
  JytValue stats = jyt_allocations_value();
  for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) printf("%s.%s=%ld\n", phase, keys[i], probe_field(stats, keys[i]));
  jyt_value_release(stats);
}

int main(void) {
  jyt_runtime_init();
  JytValue items = jyt_json_empty_array();
  for (long i = 0; i < 1000; i++) items = jyt_json_push(items, jyt_int(i));
  jyt_allocations_reset();
  JytValue alias = jyt_value_clone(items);
  probe_report("alias");
  jyt_allocations_reset();
  JytValue changed = jyt_json_push(alias, jyt_int(1000));
  probe_report("write");
  printf("lengths=%zu,%zu\n", items.as.array_value->count, changed.as.array_value->count);
  jyt_value_release(changed);
  jyt_value_release(items);
  return 0;
}
