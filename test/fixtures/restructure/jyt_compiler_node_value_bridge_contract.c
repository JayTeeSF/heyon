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

static int value_is_string(JytValue value, const char *expected) {
  int result = value.kind == JYT_STRING && value.as.string_value && strcmp(value.as.string_value, expected) == 0;
  jyt_value_release(value);
  return result;
}

static int value_is_nil(JytValue value) {
  int result = value.kind == JYT_NIL;
  jyt_value_release(value);
  return result;
}

static int value_is_int(JytValue value, long expected) {
  int result = value.kind == JYT_INT && value.as.int_value == expected;
  jyt_value_release(value);
  return result;
}

static int array_contains_string(JytValue array, const char *expected) {
  JytValue length = jyt_json_len(jyt_value_clone(array));
  long count = length.kind == JYT_INT ? length.as.int_value : 0;
  long index;
  jyt_value_release(length);
  for (index = 0; index < count; index += 1) {
    JytValue item = jyt_json_get(jyt_value_clone(array), jyt_int(index));
    int match = item.kind == JYT_STRING && item.as.string_value && strcmp(item.as.string_value, expected) == 0;
    jyt_value_release(item);
    if (match) {
      jyt_value_release(array);
      return 1;
    }
  }
  jyt_value_release(array);
  return 0;
}

static JytValue make_expr(const char *text, long line) {
  JytValue fields[4] = {jyt_string("sample.jyt"), jyt_int(line), jyt_string(text), jyt_string(text)};
  return hey_compiler_node_make_builtin(jyt_string("expr"), jyt_json_array_new_values(4, fields));
}

int main(void) {
  JytValue expr;
  JytValue retained;
  JytValue rewritten;
  JytValue body;
  JytValue program_fields[4];
  JytValue program;
  JytValue legacy;
  JytValue round_trip;
  JytValue child;
  JytValue keys;

  jyt_runtime_init();

  expr = make_expr("ready", 7);
require_true(hey_node_from_value_borrow(&expr) != NULL, "constructor returns an exact node through JytValue");
require_true(hey_compiler_node_read_index_borrow(&expr, 0) == hey_node_field_borrow(hey_node_from_value_borrow(&expr), 0), "direct indexed borrow returns the physical slot without cloning");
require_true(value_is_string(jyt_json_get_key(jyt_value_clone(expr), "n_kind"), "expr"), "physical n_kind lookup reads exact storage");
/* LANE D leaves this assertion exactly as it was, and that is the point.
 * jyt_json_get_key is GENERIC lookup, so it stays physical-key-only; a logical
 * name reads back nil here. Exact-node logical introspection lives at one
 * reviewed boundary that generic lookup never reaches -- see
 * hey_compiler_node_find_logical_pair and
 * test/regression_exact_node_logical_field_reads.sh. This line is what stops
 * that boundary leaking back into ordinary property lookup. */
require_true(value_is_nil(jyt_json_get_key(jyt_value_clone(expr), "kind")), "generic logical-name lookup does not alias exact storage");
require_true(value_is_nil(jyt_json_get_key(jyt_value_clone(expr), "not_a_schema_field")), "an undeclared name reads back nil");
require_true(value_is_int(jyt_json_get_key(jyt_value_clone(expr), "n_line"), 7), "physical integer slot lookup reads exact storage");
keys = jyt_json_keys(jyt_value_clone(expr));
require_true(array_contains_string(jyt_value_clone(keys), "n_kind"), "exact-node iteration exposes the physical n_kind slot");
require_true(!array_contains_string(jyt_value_clone(keys), "kind"), "exact-node storage does not duplicate the logical kind key");
jyt_value_release(keys);

  retained = jyt_value_clone(expr);
  jyt_value_release(expr);
  require_true(value_is_string(hey_compiler_node_read_index_builtin(jyt_value_clone(retained), jyt_int(1)), "sample.jyt"), "indexed source reader retains exact storage after original release");

  rewritten = hey_compiler_node_with_field_builtin(jyt_value_clone(retained), jyt_string("line"), jyt_int(8));
  require_true(value_is_int(hey_compiler_node_read_index_builtin(jyt_value_clone(rewritten), jyt_int(8)), 8), "generated indexed reader observes rebuilt exact storage");
  require_true(value_is_int(hey_compiler_node_read_index_builtin(jyt_value_clone(retained), jyt_int(8)), 7), "field replacement preserves immutable original");

  body = jyt_json_empty_array();
  body = jyt_json_push(body, jyt_value_clone(rewritten));
  program_fields[0] = jyt_string("sample.jyt");
  program_fields[1] = jyt_int(1);
  program_fields[2] = jyt_string("program");
  program_fields[3] = body;
  program = hey_compiler_node_make_builtin(jyt_string("program"), jyt_json_array_new_values(4, program_fields));
  legacy = hey_compiler_node_to_legacy_builtin(jyt_value_clone(program));
  require_true(hey_node_from_value_borrow(&legacy) == NULL, "legacy conversion returns an ordinary map");
keys = jyt_json_keys(jyt_value_clone(legacy));
require_true(array_contains_string(jyt_value_clone(keys), "kind"), "legacy transport restores the logical kind key");
require_true(!array_contains_string(jyt_value_clone(keys), "n_kind"), "legacy transport does not leak physical node slots");
jyt_value_release(keys);
  child = jyt_json_get(jyt_json_get_key(jyt_value_clone(legacy), "body"), jyt_int(0));
  require_true(hey_node_from_value_borrow(&child) == NULL, "legacy conversion recursively converts child arrays");
  require_true(value_is_string(jyt_json_get_key(child, "kind"), "expr"), "recursive legacy child preserves kind");

  round_trip = hey_compiler_node_from_legacy_builtin(jyt_value_clone(legacy));
  require_true(hey_node_from_value_borrow(&round_trip) != NULL, "legacy root converts back to exact node");
  child = jyt_json_get(hey_compiler_node_read_index_builtin(jyt_value_clone(round_trip), jyt_int(10)), jyt_int(0));
  require_true(hey_node_from_value_borrow(&child) != NULL, "legacy child arrays recursively convert back to exact nodes");
  jyt_value_release(child);

  keys = jyt_json_keys(jyt_value_clone(round_trip));
  require_true(value_is_int(jyt_json_len(keys), 5), "generic iteration exposes only present exact-node fields");

  jyt_value_release(round_trip);
  jyt_value_release(legacy);
  jyt_value_release(program);
  jyt_value_release(rewritten);
  jyt_value_release(retained);
  jyt_runtime_shutdown();
  puts("PASS: exact compiler nodes cross JytValue with immutable reads, ownership, rewrites, and recursive legacy conversion");
  return 0;
}
