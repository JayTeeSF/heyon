#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hey_compiler_nodes.h"
#include "hey_node_compatibility.h"

static void require_true(int condition, const char *message) {
  if (condition) return;
  fprintf(stderr, "compiler node value bridge failed: %s\n", message);
  exit(1);
}

static int value_is_string(HeyValue value, const char *expected) {
  int result = value.kind == HEY_STRING && value.as.string_value && strcmp(value.as.string_value, expected) == 0;
  hey_value_release(value);
  return result;
}

static int value_is_nil(HeyValue value) {
  int result = value.kind == HEY_NIL;
  hey_value_release(value);
  return result;
}

static int value_is_int(HeyValue value, long expected) {
  int result = value.kind == HEY_INT && value.as.int_value == expected;
  hey_value_release(value);
  return result;
}

static int array_contains_string(HeyValue array, const char *expected) {
  HeyValue length = hey_json_len(hey_value_clone(array));
  long count = length.kind == HEY_INT ? length.as.int_value : 0;
  long index;
  hey_value_release(length);
  for (index = 0; index < count; index += 1) {
    HeyValue item = hey_json_get(hey_value_clone(array), hey_int(index));
    int match = item.kind == HEY_STRING && item.as.string_value && strcmp(item.as.string_value, expected) == 0;
    hey_value_release(item);
    if (match) {
      hey_value_release(array);
      return 1;
    }
  }
  hey_value_release(array);
  return 0;
}

static HeyValue make_expr(const char *text, long line) {
  HeyValue fields[4] = {hey_string("sample.hey"), hey_int(line), hey_string(text), hey_string(text)};
  return hey_compiler_node_make_builtin(hey_string("expr"), hey_json_array_new_values(4, fields));
}

int main(void) {
  HeyValue expr;
  HeyValue retained;
  HeyValue rewritten;
  HeyValue body;
  HeyValue program_fields[4];
  HeyValue program;
  HeyValue legacy;
  HeyValue round_trip;
  HeyValue child;
  HeyValue keys;

  hey_runtime_init();

  expr = make_expr("ready", 7);
require_true(hey_node_from_value_borrow(&expr) != NULL, "constructor returns an exact node through HeyValue");
require_true(hey_compiler_node_read_index_borrow(&expr, 0) == hey_node_field_borrow(hey_node_from_value_borrow(&expr), 0), "direct indexed borrow returns the physical slot without cloning");
require_true(value_is_string(hey_json_get_key(hey_value_clone(expr), "n_kind"), "expr"), "physical n_kind lookup reads exact storage");
/* LANE D leaves this assertion exactly as it was, and that is the point.
 * hey_json_get_key is GENERIC lookup, so it stays physical-key-only; a logical
 * name reads back nil here. Exact-node logical introspection lives at one
 * reviewed boundary that generic lookup never reaches -- see
 * hey_compiler_node_find_logical_pair and
 * test/regression_exact_node_logical_field_reads.sh. This line is what stops
 * that boundary leaking back into ordinary property lookup. */
require_true(value_is_nil(hey_json_get_key(hey_value_clone(expr), "kind")), "generic logical-name lookup does not alias exact storage");
require_true(value_is_nil(hey_json_get_key(hey_value_clone(expr), "not_a_schema_field")), "an undeclared name reads back nil");
require_true(value_is_int(hey_json_get_key(hey_value_clone(expr), "n_line"), 7), "physical integer slot lookup reads exact storage");
keys = hey_json_keys(hey_value_clone(expr));
require_true(array_contains_string(hey_value_clone(keys), "n_kind"), "exact-node iteration exposes the physical n_kind slot");
require_true(!array_contains_string(hey_value_clone(keys), "kind"), "exact-node storage does not duplicate the logical kind key");
hey_value_release(keys);

  retained = hey_value_clone(expr);
  hey_value_release(expr);
  require_true(value_is_string(hey_compiler_node_read_index_builtin(hey_value_clone(retained), hey_int(1)), "sample.hey"), "indexed source reader retains exact storage after original release");

  rewritten = hey_compiler_node_with_field_builtin(hey_value_clone(retained), hey_string("line"), hey_int(8));
  require_true(value_is_int(hey_compiler_node_read_index_builtin(hey_value_clone(rewritten), hey_int(8)), 8), "generated indexed reader observes rebuilt exact storage");
  require_true(value_is_int(hey_compiler_node_read_index_builtin(hey_value_clone(retained), hey_int(8)), 7), "field replacement preserves immutable original");

  body = hey_json_empty_array();
  body = hey_json_push(body, hey_value_clone(rewritten));
  program_fields[0] = hey_string("sample.hey");
  program_fields[1] = hey_int(1);
  program_fields[2] = hey_string("program");
  program_fields[3] = body;
  program = hey_compiler_node_make_builtin(hey_string("program"), hey_json_array_new_values(4, program_fields));
  legacy = hey_compiler_node_to_legacy_builtin(hey_value_clone(program));
  require_true(hey_node_from_value_borrow(&legacy) == NULL, "legacy conversion returns an ordinary map");
keys = hey_json_keys(hey_value_clone(legacy));
require_true(array_contains_string(hey_value_clone(keys), "kind"), "legacy transport restores the logical kind key");
require_true(!array_contains_string(hey_value_clone(keys), "n_kind"), "legacy transport does not leak physical node slots");
hey_value_release(keys);
  child = hey_json_get(hey_json_get_key(hey_value_clone(legacy), "body"), hey_int(0));
  require_true(hey_node_from_value_borrow(&child) == NULL, "legacy conversion recursively converts child arrays");
  require_true(value_is_string(hey_json_get_key(child, "kind"), "expr"), "recursive legacy child preserves kind");

  round_trip = hey_compiler_node_from_legacy_builtin(hey_value_clone(legacy));
  require_true(hey_node_from_value_borrow(&round_trip) != NULL, "legacy root converts back to exact node");
  child = hey_json_get(hey_compiler_node_read_index_builtin(hey_value_clone(round_trip), hey_int(10)), hey_int(0));
  require_true(hey_node_from_value_borrow(&child) != NULL, "legacy child arrays recursively convert back to exact nodes");
  hey_value_release(child);

  keys = hey_json_keys(hey_value_clone(round_trip));
  require_true(value_is_int(hey_json_len(keys), 5), "generic iteration exposes only present exact-node fields");

  hey_value_release(round_trip);
  hey_value_release(legacy);
  hey_value_release(program);
  hey_value_release(rewritten);
  hey_value_release(retained);
  hey_runtime_shutdown();
  puts("PASS: exact compiler nodes cross HeyValue with immutable reads, ownership, rewrites, and recursive legacy conversion");
  return 0;
}
