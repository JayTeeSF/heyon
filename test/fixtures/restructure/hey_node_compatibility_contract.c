#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "hey_node_compatibility.h"

static void require_true(int condition, const char *message) {
  if (condition) return;
  fprintf(stderr, "node compatibility contract failed: %s\n", message);
  exit(1);
}

static int value_is_string(const HeyValue *value, const char *expected) {
  return value && value->kind == HEY_STRING && hey_string_value_compare_cstr(value, expected) == 0;
}

static int value_is_int(const HeyValue *value, long expected) {
  return value && value->kind == HEY_INT && value->as.int_value == expected;
}

typedef struct {
  size_t visits;
  size_t many;
} WalkState;

static int count_child(
  const char *kind,
  const HeyGeneratedNodeChildField *field,
  const HeyValue *value,
  void *context
) {
  WalkState *state = (WalkState *)context;
  require_true(strcmp(kind, "if") == 0, "walker reports node kind");
  require_true(field != NULL, "walker reports child metadata");
  require_true(value != NULL, "walker reports child value");
  state->visits += 1;
  if (field->many) state->many += 1;
  return 1;
}

static int clone_child(
  const char *kind,
  const HeyGeneratedNodeChildField *field,
  const HeyValue *value,
  HeyValue *replacement_out,
  void *context
) {
  size_t *rewrites = (size_t *)context;
  require_true(strcmp(kind, "if") == 0, "rewriter reports node kind");
  require_true(field != NULL && value != NULL, "rewriter reports child metadata and value");
  *replacement_out = hey_value_clone(*value);
  *rewrites += 1;
  return 1;
}

static void test_schema_coverage(void) {
  size_t index;
  require_true(hey_generated_node_kind_count() == 28, "all schema kinds are generated");
  require_true(strlen(hey_generated_node_schema_sha256()) == 64, "schema digest is generated");
  for (index = 0; index < hey_generated_node_kind_count(); index += 1) {
    const char *kind = hey_generated_node_kind_name_at(index);
    require_true(kind != NULL && *kind, "every descriptor has a kind name");
    require_true(hey_generated_node_kind_id(kind) > 0, "every descriptor has a stable id");
    require_true(hey_generated_node_field_count_for_kind(kind) > 0, "every descriptor has fields");
  }
  require_true(hey_generated_node_kind_id("if") == 40, "stable if kind id is projected");
  require_true(hey_generated_node_kind_name_at(hey_generated_node_kind_count()) == NULL,
               "kind enumeration is bounds checked");
}

static void test_constructor_readers_walk_and_rewrite(void) {
  HeyGeneratedNodeError error;
  HeyNode *node = hey_generated_node_make_if(
    hey_string("sample.hey"),
    hey_int(7),
    hey_string("if ready"),
    hey_string("ready"),
    hey_json_empty_array(),
    hey_json_empty_array()
  );
  HeyNode *rewritten;
  WalkState walk = {0, 0};
  size_t rewrites = 0;
  size_t child_count = 0;
  const HeyGeneratedNodeChildField *children;

  require_true(node != NULL, "generated constructor returns an exact node");
  require_true(hey_generated_node_validate_if(node, &error), "generated kind validator accepts node");
  require_true(hey_generated_node_validate(node, &error), "generic validator accepts node");
  require_true(strcmp(hey_generated_node_kind_name(node), "if") == 0, "kind reader uses generated descriptor");
  require_true(value_is_string(hey_generated_node_if_kind(node), "if"), "named tag reader works");
  require_true(value_is_string(hey_generated_node_if_source(node), "sample.hey"), "named source reader works");
  require_true(value_is_int(hey_generated_node_if_line(node), 7), "named line reader works");

  children = hey_generated_node_child_fields_for_kind("if", &child_count);
  require_true(children != NULL && child_count == 2, "generated child table covers if bodies");
  require_true(strcmp(children[0].field_name, "body") == 0, "first child table entry is body");
  require_true(strcmp(children[1].field_name, "else_body") == 0, "second child table entry is else_body");
  require_true(hey_generated_node_walk_if_children(node, count_child, &walk, &error),
               "generated walker visits children");
  require_true(walk.visits == 2 && walk.many == 2, "walker preserves child cardinality metadata");

  rewritten = hey_generated_node_rewrite_if_children(node, clone_child, &rewrites, &error);
  require_true(rewritten != NULL, "generated rewriter reconstructs an exact node");
  require_true(rewrites == 2, "generated rewriter visits both child fields");
  require_true(hey_generated_node_validate_if(rewritten, &error), "rewritten node validates");
  require_true(value_is_int(hey_generated_node_if_line(rewritten), 7), "rewriter preserves non-child fields");

  hey_node_release(rewritten);
  hey_node_release(node);
}

static void test_legacy_boundary(void) {
  HeyGeneratedNodeError error;
  HeyNode *node = hey_generated_node_make_if(
    hey_string("legacy.hey"),
    hey_int(3),
    hey_string("if ok"),
    hey_string("ok"),
    hey_json_empty_array(),
    hey_json_empty_array()
  );
  HeyValue legacy;
  HeyNode *round_trip;
  HeyValue invalid;
  HeyNode *invalid_node;

  require_true(node != NULL, "legacy fixture constructor succeeds");
  legacy = hey_generated_node_to_legacy_map(node, &error);
  require_true(legacy.kind == HEY_JSON, "exact node converts to one legacy object boundary");
  round_trip = hey_generated_node_from_legacy_map(legacy, &error);
  require_true(round_trip != NULL, "legacy object converts back to exact node");
  require_true(hey_generated_node_validate_if(round_trip, &error), "round-tripped node validates");
  require_true(value_is_string(hey_generated_node_if_source(round_trip), "legacy.hey"),
               "round trip preserves named fields");

  invalid = hey_json_empty_object();
  invalid = hey_json_put_key(invalid, "kind", hey_string("if"));
  invalid_node = hey_generated_node_from_legacy_map(invalid, &error);
  require_true(invalid_node == NULL, "legacy boundary rejects missing required fields");
  require_true(error.status == HEY_GENERATED_NODE_STATUS_MISSING_REQUIRED,
               "legacy boundary reports missing required status");
  require_true(error.field != NULL && strcmp(error.field, "source") == 0,
               "legacy boundary reports the first missing named field");

  hey_value_release(invalid);
  hey_node_release(round_trip);
  hey_value_release(legacy);
  hey_node_release(node);
}

/* A boxed kind is counted data, not a C-string prefix. This distinguishes
 * unknown-kind refusal from admitting `if` and failing its required fields. */
static void test_counted_kind_refusal(void) {
  const char kind[] = {'i','f',0,'x'};
  HeyGeneratedNodeError error;
  HeyValue legacy = hey_json_put_key(hey_json_empty_object(), "kind", hey_string_from_range(kind,sizeof(kind)));
  HeyNode *node = hey_generated_node_from_legacy_map(legacy,&error);
  require_true(!node && error.status == HEY_GENERATED_NODE_STATUS_UNKNOWN_KIND,
               "NUL kind prefix cannot select a schema descriptor");
  hey_value_release(legacy);
}

static void test_optional_absence(void) {
  HeyGeneratedNodeError error;
  HeyNode *node = hey_generated_node_make_hey_parse_tree(
    hey_string("source.hey"),
    hey_bool(1),
    hey_json_empty_array(),
    hey_json_empty_array(),
    hey_json_empty_array(),
    hey_bool(0),
    0,
    hey_nil()
  );
  HeyValue legacy;
  HeyValue has_cache_status;

  require_true(node != NULL, "constructor accepts absent optional field");
  require_true(hey_generated_node_hey_parse_tree_cache_status(node) == NULL,
               "named reader distinguishes absent optional field from nil");
  legacy = hey_generated_node_to_legacy_map(node, &error);
  has_cache_status = hey_json_has_key(hey_value_clone(legacy), "cache_status");
  require_true(!hey_truthy_release(has_cache_status), "legacy conversion omits absent optional field");

  hey_value_release(legacy);
  hey_node_release(node);
}

/* The kind is resolved to its descriptor once, when a generated builder finishes the node, and every later
 * read indexes the descriptor table. A node no generated builder made carries no slot and still resolves
 * through its kind string, so both routes must give the same answer. */
static void test_kind_slot_resolved_once(void) {
  HeyGeneratedNodeError error;
  static const unsigned char required[] = {1, 1, 1, 1, 1, 1, 1};
  HeyNode *made = hey_generated_node_make_if(
    hey_string("slot.hey"), hey_int(1), hey_string("if x"), hey_string("x"),
    hey_json_empty_array(), hey_json_empty_array()
  );
  HeyValue fields = hey_json_empty_array();
  HeyNode *ordered;
  HeyNode *with_field;
  HeyNodeBuilder *builder;
  HeyNode *raw;
  size_t index;

  require_true(made != NULL, "slot fixture constructor succeeds");
  require_true(hey_node_kind_slot(made) != 0, "a generated constructor records the kind slot");
  require_true(strcmp(hey_generated_node_kind_name_at(hey_node_kind_slot(made) - 1), "if") == 0,
               "the recorded slot names the node's own kind");
  require_true(!hey_node_builder_set_kind_slot(made, 1), "a finished node refuses a new kind slot");
  require_true(strcmp(hey_generated_node_kind_name(made), "if") == 0, "the slot read is unchanged by the refusal");

  fields = hey_json_push(fields, hey_string("ordered.hey"));
  fields = hey_json_push(fields, hey_int(2));
  fields = hey_json_push(fields, hey_string("let y"));
  fields = hey_json_push(fields, hey_string("y"));
  fields = hey_json_push(fields, hey_int(3));
  ordered = hey_generated_node_make_from_ordered_values("let", fields, &error);
  require_true(ordered != NULL, "ordered-values constructor succeeds");
  require_true(strcmp(hey_generated_node_kind_name_at(hey_node_kind_slot(ordered) - 1), "let") == 0,
               "ordered-values constructor records the let slot");
  with_field = hey_generated_node_with_field(ordered, "expr", hey_int(4), &error);
  require_true(with_field != NULL && hey_node_kind_slot(with_field) == hey_node_kind_slot(ordered),
               "a field rewrite keeps the kind slot");

  builder = hey_node_builder_create(7, required);
  require_true(builder != NULL, "raw builder allocates");
  require_true(hey_node_builder_write_take(builder, 0, hey_string("if")), "raw builder takes the kind");
  for (index = 1; index < 7; index += 1) {
    require_true(hey_node_builder_write_take(builder, index, hey_nil()), "raw builder takes a field");
  }
  raw = hey_node_builder_finish(builder);
  require_true(raw != NULL && hey_node_kind_slot(raw) == 0, "a node no generated builder made has no slot");
  require_true(strcmp(hey_generated_node_kind_name(raw), "if") == 0, "it still resolves through its kind string");
  require_true(hey_generated_node_slot_for_field_id(raw, hey_generated_node_logical_field_id("expr")) ==
               hey_generated_node_slot_for_field_id(made, hey_generated_node_logical_field_id("expr")),
               "both routes map a logical field to the same slot");

  hey_node_release(raw);
  hey_node_release(with_field);
  hey_node_release(ordered);
  hey_node_release(made);
}

int main(void) {
  hey_runtime_init();
  test_schema_coverage();
  test_constructor_readers_walk_and_rewrite();
  test_legacy_boundary();
  test_optional_absence();
  test_counted_kind_refusal();
  test_kind_slot_resolved_once();
  hey_runtime_shutdown();
  puts("PASS: generated node compatibility covers constructors, readers, validators, child tables, walkers, rewriters, and the legacy boundary");
  return 0;
}
