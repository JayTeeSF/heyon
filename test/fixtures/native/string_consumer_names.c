#include "hey_compiler_nodes.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(p) do { if (!(p)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #p); failures++; } } while (0)

static HeyValue fields(void) {
  HeyValue values[] = {hey_string("source.hey"), hey_int(1), hey_string("ready"), hey_string("ready")};
  return hey_json_array_new_values(4, values);
}

int main(void) {
  hey_runtime_init();
  hey_runtime_set_count_errors(1);
  hey_runtime_error_silence_push();
  /* The source buffers deliberately have no terminator. Construction owns an
     exact counted copy; schema names must not require a payload terminator. */
  const char expr[] = {'e','x','p','r'};
  const char text[] = {'t','e','x','t'};
  HeyValue node = hey_compiler_node_make_builtin(hey_string_from_range(expr, sizeof expr), fields());
  CHECK(node.kind != HEY_NIL);
  HeyValue read = hey_compiler_node_read_builtin(hey_value_clone(node), hey_string_from_range(text, sizeof text));
  CHECK(read.kind == HEY_STRING && hey_string_length(&read) == 5);
  hey_value_release(read);

  /* A C-prefix lookalike must not select a different counted schema name. */
  int before = hey_runtime_error_count();
  HeyValue bad = hey_compiler_node_make_builtin(hey_string_from_range("expr\0other", 10), fields());
  CHECK(bad.kind == HEY_NIL && hey_runtime_error_count() == before + 1);
  hey_value_release(bad);
  before = hey_runtime_error_count();
  bad = hey_compiler_node_read_builtin(hey_value_clone(node), hey_string_from_range("text\0other", 10));
  CHECK(bad.kind == HEY_NIL && hey_runtime_error_count() == before + 1);
  hey_value_release(bad);
  before = hey_runtime_error_count();
  bad = hey_compiler_node_with_field_builtin(hey_value_clone(node), hey_string_from_range("text\0other", 10), hey_string("changed"));
  CHECK(bad.kind == HEY_NIL && hey_runtime_error_count() == before + 1);
  hey_value_release(bad);
  read = hey_compiler_node_read_builtin(hey_value_clone(node), hey_string("text"));
  CHECK(read.kind == HEY_STRING && hey_string_length(&read) == 5);
  hey_value_release(read);
  hey_value_release(node);
  hey_runtime_error_silence_pop();
  hey_runtime_shutdown();
  if (failures) return 1;
  puts("string_consumer_names=PASS counted-name/refusal/retained-owner");
  return 0;
}
