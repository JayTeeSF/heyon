/* Copy census probe (test/gate_copy_census_counters.sh): drives the runtime's clone and copy paths directly and
 * prints what allocations() reports, one key=value per line. Run with HEY_ALLOC_STATS=1 in the gates' build
 * (HEY_RUNTIME_TEST_HOOKS). The phases:
 *   alias:  one retain of a 1000-element array (no payload copied);
 *   write:  a push onto that shared array, which must copy it (copy-on-write);
 * and the process's peak resident memory. This translation unit includes the runtime source, as the other
 * native probes do, so it tests exactly the runtime in this checkout. */
#include <stdio.h>
#include <stddef.h>

#include "hey_runtime_bundle.c"

static long probe_field(HeyValue stats, const char *key) {
  const HeyValue *value = hey_json_find_value(stats.as.json_value, key);  /* borrowed: stats stays owned here */
  return value && value->kind == HEY_INT ? value->as.int_value : -1;
}

static void probe_report(const char *phase) {
  static const char *keys[] = {"clones", "scalar_copies", "retains", "deep_copies", "deep_copy_bytes", "peak_rss_bytes"};
  HeyValue stats = hey_allocations_value();
  for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); i++) printf("%s.%s=%ld\n", phase, keys[i], probe_field(stats, keys[i]));
  hey_value_release(stats);
}

int main(void) {
  hey_runtime_init();
  HeyValue items = hey_json_empty_array();
  for (long i = 0; i < 1000; i++) items = hey_json_push(items, hey_int(i));
  hey_allocations_reset();
  HeyValue alias = hey_value_clone(items);
  probe_report("alias");
  hey_allocations_reset();
  HeyValue changed = hey_json_push(alias, hey_int(1000));
  probe_report("write");
  printf("lengths=%zu,%zu\n", items.as.array_value->count, changed.as.array_value->count);
  hey_value_release(changed);
  hey_value_release(items);
  return 0;
}
