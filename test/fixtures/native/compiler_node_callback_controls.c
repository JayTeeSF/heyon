#include "hey_runtime.h"
#include "hey_compiler_nodes.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The boxed direct-callable constructors left the runtime with a5a36c276; compiled code builds a callable through
 * hey_llvm_callable_described_value, and so does this harness (a function, no reflection source, bound by position). */
HeyValue *hey_llvm_callable_described_value(const char *name, long arity, HeyCallableEntry entry, long effects, long kind,
                                            const char *source, const char *source_path, long source_line, long binding);
static HeyValue *hey_llvm_callable_direct_effect_value(const char *name, long arity, HeyCallableEntry entry, long effects) {
  return hey_llvm_callable_described_value(name, arity, entry, effects, 0, "", "", 0, HEY_CALLABLE_BINDS_BY_POSITION);
}
static HeyValue *hey_llvm_callable_direct_value(const char *name, long arity, HeyCallableEntry entry) { return hey_llvm_callable_direct_effect_value(name, arity, entry, 0); }

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "callback control failed: %s:%d: %s\n", __FILE__, __LINE__, #x); exit(2); } } while (0)
static HeyValue *node;
static long entered, outer_dispatches, inner_dispatches;

static void string_is(HeyValue value, const char *expected) {
  CHECK(value.kind == HEY_STRING && hey_string_value_length(&value) == strlen(expected) && !memcmp(hey_string_value_data(&value), expected, strlen(expected)));
}
static void live_borrow(HeyValue **argv, long argc, long expected, long index) {
  CHECK(argv && argc == expected && argv[index]);
  string_is(hey_compiler_node_borrow_peek(*argv[index]), "fn");
  ++entered;
}
static HeyValue *boolean_entry(HeyValue **argv, long argc) {
  live_borrow(argv, argc, 1, 0);
  return hey_llvm_bool_value(1);
}
static HeyValue *promote_entry(HeyValue **argv, long argc) {
  live_borrow(argv, argc, 1, 0);
  return hey_llvm_compiler_node_borrow_to_owned_value(argv[0]);
}
static HeyValue *consume_entry(HeyValue **argv, long argc) {
  live_borrow(argv, argc, 1, 0);
  /* invoke_1 supplies an owned clone for CONSUME_ARG0, not the adapter box. */
  HeyValue *result = hey_llvm_compiler_node_borrow_to_owned_value(argv[0]);
  hey_llvm_release_value_ptr(argv[0]);
  return result;
}
static HeyValue *operand_entry(HeyValue **argv, long argc) {
  live_borrow(argv, argc, 2, 0);
  string_is(*argv[1], "ordinary operand");
  return hey_llvm_value_clone_ptr(argv[1]);
}
static HeyValue *capture_entry(HeyValue **argv, long argc) {
  live_borrow(argv, argc, 2, 1);
  string_is(*argv[0], "captured payload");
  return hey_llvm_value_clone_ptr(argv[0]);
}
static HeyValue *escape_entry(HeyValue **argv, long argc) {
  live_borrow(argv, argc, 1, 0);
  return hey_llvm_value_clone_ptr(argv[0]);
}
static HeyValue *inner_dispatch(HeyValue *callable, HeyValue *argument) {
  ++inner_dispatches;
  return hey_llvm_callable_invoke_1(callable, argument);
}
static HeyValue *outer_dispatch(HeyValue *callable, HeyValue *argument) {
  ++outer_dispatches;
  return hey_llvm_callable_invoke_1(callable, argument);
}
static HeyValue *nested_entry(HeyValue **argv, long argc) {
  live_borrow(argv, argc, 1, 0);
  HeyValue outer = *argv[0];
  HeyValue *borrow = hey_llvm_compiler_node_read_index_borrowed_value(node, 0);
  HeyValue inner = *borrow;
  HeyValue *consumer = hey_llvm_callable_direct_value("inner", 1, boolean_entry);
  HeyValue *result = hey_llvm_compiler_node_with_borrow_callable_value(borrow, consumer, inner_dispatch);
  CHECK(result->kind == HEY_BOOL && result->as.bool_value);
  hey_llvm_release_value_ptr(result);
  CHECK(hey_compiler_node_borrow_peek(inner).kind == HEY_NIL);
  string_is(hey_compiler_node_borrow_peek(outer), "fn");
  /* Also nest the other adapter context while the outer one remains live. */
  borrow = hey_llvm_compiler_node_read_index_borrowed_value(node, 0);
  inner = *borrow;
  result = hey_llvm_compiler_node_with_borrow2_callable_value(borrow,
    hey_llvm_callable_direct_value("inner2", 2, operand_entry),
    hey_llvm_string_value(HEY_SDS_ARG("ordinary operand")), hey_llvm_callable_invoke_2);
  string_is(*result, "ordinary operand");
  hey_llvm_release_value_ptr(result);
  CHECK(hey_compiler_node_borrow_peek(inner).kind == HEY_NIL);
  string_is(hey_compiler_node_borrow_peek(outer), "fn");
  return hey_llvm_bool_value(1);
}

static void scope_one(HeyValue *caller, const char *expected, int nested) {
  HeyValue *borrow = hey_llvm_compiler_node_read_index_borrowed_value(node, 0);
  HeyValue stale = *borrow;
  HeyValue *result = hey_llvm_compiler_node_with_borrow_callable_value(borrow,
    hey_llvm_value_clone_ptr(caller), nested ? outer_dispatch : hey_llvm_callable_invoke_1);
  CHECK(hey_compiler_node_borrow_peek(stale).kind == HEY_NIL);
  if (expected) string_is(*result, expected);
  else CHECK(result->kind == HEY_BOOL && result->as.bool_value);
  CHECK(caller->kind == HEY_CALLABLE && hey_callable_arity(*caller) == 1);
  hey_llvm_release_value_ptr(result);
  hey_llvm_release_value_ptr(caller);
}
static void scope_two(void) {
  HeyValue *caller = hey_llvm_callable_direct_value("operand", 2, operand_entry);
  HeyValue *operand = hey_llvm_string_value(HEY_SDS_ARG("ordinary operand"));
  HeyValue *borrow = hey_llvm_compiler_node_read_index_borrowed_value(node, 0);
  HeyValue stale = *borrow;
  HeyValue *result = hey_llvm_compiler_node_with_borrow2_callable_value(borrow,
    hey_llvm_value_clone_ptr(caller), hey_llvm_value_clone_ptr(operand), hey_llvm_callable_invoke_2);
  CHECK(hey_compiler_node_borrow_peek(stale).kind == HEY_NIL);
  string_is(*result, "ordinary operand");
  string_is(*operand, "ordinary operand");
  CHECK(caller->kind == HEY_CALLABLE && !strcmp(hey_callable_name(*caller), "operand"));
  hey_llvm_release_value_ptr(result);
  hey_llvm_release_value_ptr(operand);
  hey_llvm_release_value_ptr(caller);
}
static void error_scope(int two, int scenario) {
  HeyValue *caller = scenario == 1 ? hey_llvm_callable_named_value("no_entry", two ? 2 : 1) :
    scenario == 2 ? hey_llvm_string_value(HEY_SDS_ARG("not callable")) :
    hey_llvm_callable_direct_value("valid", scenario == 4 ? (two ? 1 : 2) : (two ? 2 : 1),
      two ? operand_entry : boolean_entry);
  HeyValue *borrow = scenario == 3 ? hey_llvm_nil_value() :
    hey_llvm_compiler_node_read_index_borrowed_value(node, 0);
  HeyValue stale = *borrow;
  int errors = hey_runtime_error_count();
  long calls = entered;
  hey_runtime_set_count_errors(1);
  hey_runtime_error_silence_push();
  HeyValue *result = two ? hey_llvm_compiler_node_with_borrow2_callable_value(borrow,
    hey_llvm_value_clone_ptr(caller), hey_llvm_string_value(HEY_SDS_ARG("ordinary operand")),
    scenario == 0 ? NULL : hey_llvm_callable_invoke_2) :
    hey_llvm_compiler_node_with_borrow_callable_value(borrow, hey_llvm_value_clone_ptr(caller),
    scenario == 0 ? NULL : hey_llvm_callable_invoke_1);
  hey_runtime_error_silence_pop();
  hey_runtime_set_count_errors(0);
  CHECK(result->kind == HEY_NIL && entered == calls);
  CHECK(hey_runtime_error_count() == errors + (scenario == 3 ? 0 : 1));
  CHECK(hey_compiler_node_borrow_peek(stale).kind == HEY_NIL);
  CHECK(caller->kind == (scenario == 2 ? HEY_STRING : HEY_CALLABLE));
  hey_llvm_release_value_ptr(result);
  hey_llvm_release_value_ptr(caller);
}
static void controls(void) {
  scope_one(hey_llvm_callable_direct_value("bool", 1, boolean_entry), NULL, 0);
  scope_one(hey_llvm_callable_direct_value("promote", 1, promote_entry), "fn", 0);
  scope_one(hey_llvm_callable_direct_effect_value("consume", 1, consume_entry,
    HEY_CALLABLE_EFFECT_CONSUME_ARG0), "fn", 0);
  scope_one(hey_llvm_callable_bind_value(hey_llvm_callable_direct_value("capture", 2, capture_entry),
    hey_llvm_string_value(HEY_SDS_ARG("captured payload"))), "captured payload", 0);
  long outer = outer_dispatches, inner = inner_dispatches;
  scope_one(hey_llvm_callable_direct_value("nested", 1, nested_entry), NULL, 1);
  CHECK(outer_dispatches == outer + 1 && inner_dispatches == inner + 1);
  scope_two();
  for (int two = 0; two < 2; ++two)
    for (int scenario = 0; scenario < 5; ++scenario) error_scope(two, scenario);
}
int main(int argc, char **argv) {
  const char *mode = argc > 1 ? argv[1] : "controls";
  long iterations = argc > 2 ? strtol(argv[2], NULL, 10) : 2000;
  CHECK(iterations > 0 && iterations <= 400000);
  hey_runtime_init();
  HeyValue *legacy = hey_llvm_json_parse_cstr(
    HEY_SDS_ARG("{\"kind\":\"fn\",\"source\":\"controls.hey\",\"line\":1,"
    "\"text\":\"fn probe()\",\"name\":\"probe\",\"params\":[],"
    "\"param_types\":[],\"return_type\":\"\",\"private\":false,\"body\":[]}"));
  node = hey_llvm_compiler_node_from_legacy_value(legacy);
  hey_llvm_release_value_ptr(legacy);
  if (!strcmp(mode, "escape")) {
    scope_one(hey_llvm_callable_direct_value("escape", 1, escape_entry), NULL, 0);
    fputs("RED: escaped borrow was accepted\n", stderr);
    return 1;
  }
  CHECK(!strcmp(mode, "two") || !strcmp(mode, "controls"));
  for (long i = 0; i < iterations; ++i) { if (!strcmp(mode, "two")) scope_two(); else controls(); }
  /* These are semantic controls. Exact allocation balance belongs to the
   * separate address-ledger gate, not allocator zone initialization statistics. */
  printf("callback_controls mode=%s iterations=%ld callbacks=%ld proof=semantic-only\n",
    mode, iterations, entered);
  HeyValue *kind = hey_llvm_compiler_node_read_index_value(node, 0);
  string_is(*kind, "fn");
  hey_llvm_release_value_ptr(kind);
  hey_llvm_release_value_ptr(node);
  hey_runtime_shutdown();
  puts("callback_controls=PASS borrowed-callers preserved owned-results preserved scopes stale");
  return 0;
}
