#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "hey_node_builder.h"

static void require_true(int condition, const char *message) {
  if (!condition) {
    fprintf(stderr, "FAIL: %s\n", message);
    exit(1);
  }
}

static void require_status(
  const HeyNodeBuilder *builder,
  HeyNodeStatus expected,
  const char *message
) {
  HeyNodeStatus actual = hey_node_builder_status(builder);
  if (actual != expected) {
    fprintf(
      stderr,
      "FAIL: %s (expected %s, got %s)\n",
      message,
      hey_node_status_name(expected),
      hey_node_status_name(actual)
    );
    exit(1);
  }
}

static void prove_successful_exact_construction(void) {
  const unsigned char required[] = {1, 0, 1};
  HeyNodeBuilder *builder;
  HeyNode *node;
  const JytValue *field;

  hey_node_builder_test_counters_reset();
  builder = hey_node_builder_create(3, required);
  require_true(builder != NULL, "builder allocates");
  require_true(hey_node_builder_test_allocation_count() == 1, "builder uses one allocation");
  require_true(hey_node_builder_test_reallocation_count() == 0, "builder never reallocates");

  require_true(hey_node_builder_write_take(builder, 2, jyt_int(30)), "slot 2 writes");
  require_true(hey_node_builder_write_take(builder, 0, jyt_int(10)), "slot 0 writes out of order");
  node = hey_node_builder_finish(builder);
  require_true(node != NULL, "complete builder freezes");
  require_true(hey_node_field_count(node) == 3, "frozen node keeps exact field count");
  require_true(hey_node_has_field(node, 0), "required field 0 is present");
  require_true(!hey_node_has_field(node, 1), "unwritten optional field stays absent");
  require_true(hey_node_has_field(node, 2), "required field 2 is present");
  require_true(hey_node_field_borrow(node, 1) == NULL, "absent optional field has no borrowed value");
  field = hey_node_field_borrow(node, 2);
  require_true(field != NULL && field->kind == JYT_INT && field->as.int_value == 30, "field value is preserved");
  require_true(hey_node_allocation_bytes(node) >= sizeof(JytValue) * 3, "allocation reports complete storage");
  require_true(hey_node_builder_test_allocation_count() == 1, "writes and freeze add no allocations");
  require_true(hey_node_builder_test_reallocation_count() == 0, "writes and freeze add no reallocations");

  hey_node_release(node);
  require_true(hey_node_builder_test_value_release_count() == 2, "node release releases exactly written values");
}

static void prove_explicit_nil_is_distinct_from_absent(void) {
  const unsigned char required[] = {0};
  HeyNodeBuilder *builder = hey_node_builder_create(1, required);
  HeyNode *node;
  const JytValue *field;

  require_true(builder != NULL, "optional builder allocates");
  require_true(hey_node_builder_write_take(builder, 0, jyt_nil()), "explicit nil writes");
  node = hey_node_builder_finish(builder);
  require_true(node != NULL, "explicit nil node freezes");
  require_true(hey_node_has_field(node, 0), "explicit nil counts as written");
  field = hey_node_field_borrow(node, 0);
  require_true(field != NULL && field->kind == JYT_NIL, "explicit nil is readable");
  hey_node_release(node);
}

static void prove_duplicate_write_poison_and_cleanup(void) {
  const unsigned char required[] = {1, 0};
  HeyNodeBuilder *builder;

  hey_node_builder_test_counters_reset();
  builder = hey_node_builder_create(2, required);
  require_true(builder != NULL, "duplicate-test builder allocates");
  require_true(hey_node_builder_write_take(builder, 0, jyt_int(1)), "first write succeeds");
  require_true(!hey_node_builder_write_take(builder, 0, jyt_int(2)), "duplicate write fails");
  require_status(builder, HEY_NODE_STATUS_DUPLICATE_WRITE, "duplicate write records status");
  require_true(hey_node_builder_error_index(builder) == 0, "duplicate write records index");
  require_true(hey_node_builder_finish(builder) == NULL, "poisoned builder cannot freeze");
  require_true(!hey_node_builder_write_take(builder, 1, jyt_int(3)), "poisoned builder rejects later writes");
  hey_node_builder_discard(builder);
  require_true(hey_node_builder_test_value_release_count() == 3, "duplicate, poisoned, and stored values are all released once");
}

static void prove_out_of_range_poison_and_cleanup(void) {
  const unsigned char required[] = {0};
  HeyNodeBuilder *builder;

  hey_node_builder_test_counters_reset();
  builder = hey_node_builder_create(1, required);
  require_true(builder != NULL, "range-test builder allocates");
  require_true(!hey_node_builder_write_take(builder, 9, jyt_int(9)), "out-of-range write fails");
  require_status(builder, HEY_NODE_STATUS_OUT_OF_RANGE, "out-of-range write records status");
  require_true(hey_node_builder_error_index(builder) == 9, "out-of-range write records index");
  hey_node_builder_discard(builder);
  require_true(hey_node_builder_test_value_release_count() == 1, "out-of-range value is consumed and released");
}

static void prove_missing_required_slot_and_cleanup(void) {
  const unsigned char required[] = {1, 0, 1};
  HeyNodeBuilder *builder;

  hey_node_builder_test_counters_reset();
  builder = hey_node_builder_create(3, required);
  require_true(builder != NULL, "missing-test builder allocates");
  require_true(hey_node_builder_write_take(builder, 0, jyt_int(10)), "first required write succeeds");
  require_true(hey_node_builder_finish(builder) == NULL, "missing required slot prevents freeze");
  require_status(builder, HEY_NODE_STATUS_MISSING_REQUIRED, "missing required status is recorded");
  require_true(hey_node_builder_error_index(builder) == 2, "first missing required index is recorded");
  hey_node_builder_discard(builder);
  require_true(hey_node_builder_test_value_release_count() == 1, "stored value is released after failed finish");
}

static void prove_zero_field_and_overflow_boundaries(void) {
  HeyNodeBuilder *empty = hey_node_builder_create(0, NULL);
  HeyNode *node;

  require_true(empty != NULL, "zero-field builder is valid");
  node = hey_node_builder_finish(empty);
  require_true(node != NULL, "zero-field node freezes");
  require_true(hey_node_field_count(node) == 0, "zero-field node reports zero fields");
  hey_node_release(node);

  require_true(hey_node_builder_create(SIZE_MAX, NULL) == NULL, "overflow/invalid input fails without allocation");
}

int main(void) {
  prove_successful_exact_construction();
  prove_explicit_nil_is_distinct_from_absent();
  prove_duplicate_write_poison_and_cleanup();
  prove_out_of_range_poison_and_cleanup();
  prove_missing_required_slot_and_cleanup();
  prove_zero_field_and_overflow_boundaries();
  puts("PASS: exact-sized node builder allocates once, fills once, validates, freezes, and cleans up");
  return 0;
}
