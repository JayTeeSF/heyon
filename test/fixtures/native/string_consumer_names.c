#include "hey_compiler_nodes.h"
#include <stdio.h>
#include <string.h>

static int failures;
#define CHECK(p) do { if (!(p)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #p); failures++; } } while (0)

static JytValue fields(void) {
  JytValue values[] = {jyt_string("source.jyt"), jyt_int(1), jyt_string("ready"), jyt_string("ready")};
  return jyt_json_array_new_values(4, values);
}

int main(void) {
  jyt_runtime_init();
  hey_runtime_set_count_errors(1);
  jyt_runtime_error_silence_push();
  /* The source buffers deliberately have no terminator. Construction owns an
     exact counted copy; schema names must not require a payload terminator. */
  const char expr[] = {'e','x','p','r'};
  const char text[] = {'t','e','x','t'};
  JytValue node = hey_compiler_node_make_builtin(jyt_string_from_range(expr, sizeof expr), fields());
  CHECK(node.kind != JYT_NIL);
  JytValue read = hey_compiler_node_read_builtin(jyt_value_clone(node), jyt_string_from_range(text, sizeof text));
  CHECK(read.kind == JYT_STRING && jyt_string_length(&read) == 5);
  jyt_value_release(read);

  /* A C-prefix lookalike must not select a different counted schema name. */
  int before = jyt_runtime_error_count();
  JytValue bad = hey_compiler_node_make_builtin(jyt_string_from_range("expr\0other", 10), fields());
  CHECK(bad.kind == JYT_NIL && jyt_runtime_error_count() == before + 1);
  jyt_value_release(bad);
  before = jyt_runtime_error_count();
  bad = hey_compiler_node_read_builtin(jyt_value_clone(node), jyt_string_from_range("text\0other", 10));
  CHECK(bad.kind == JYT_NIL && jyt_runtime_error_count() == before + 1);
  jyt_value_release(bad);
  before = jyt_runtime_error_count();
  bad = hey_compiler_node_with_field_builtin(jyt_value_clone(node), jyt_string_from_range("text\0other", 10), jyt_string("changed"));
  CHECK(bad.kind == JYT_NIL && jyt_runtime_error_count() == before + 1);
  jyt_value_release(bad);
  read = hey_compiler_node_read_builtin(jyt_value_clone(node), jyt_string("text"));
  CHECK(read.kind == JYT_STRING && jyt_string_length(&read) == 5);
  jyt_value_release(read);
  jyt_value_release(node);
  jyt_runtime_error_silence_pop();
  jyt_runtime_shutdown();
  if (failures) return 1;
  puts("string_consumer_names=PASS counted-name/refusal/retained-owner");
  return 0;
}
