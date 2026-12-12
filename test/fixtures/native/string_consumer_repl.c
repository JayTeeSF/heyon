#define main hey_repl_test_embedded_main
#include "../../../runtime/hey_repl.c"
#undef main

static int failures;
#define CHECK(p) do { if (!(p)) { fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #p); failures++; } } while (0)

static void check_name(const char *bytes, size_t length, int admitted) {
  JytValue input = jyt_string_from_range(bytes, length);
  JytValue object = jyt_json_put_key(hey_json_from_cstr("{}"), "name", jyt_value_clone(input));
  char *name = jyt_web_owned_string_key(object, "name");
  char *callback = hey_web_owned_callback_name_key(object, "name");
  CHECK(jyt_string_length(&input) == length && memcmp(jyt_string_value_data(&input), bytes, length) == 0);
  jyt_value_release(object);
  jyt_value_release(input);
  if (admitted) {
    CHECK(name && strlen(name) == length && memcmp(name, bytes, length) == 0);
    CHECK(callback && strlen(callback) == length && memcmp(callback, bytes, length) == 0);
  } else {
    CHECK(name == NULL);
    CHECK(callback == NULL);
  }
  free(name); free(callback);
}

static void check_arithmetic(void) {
  JytValue input = jyt_string_from_range("planned\0tail", 12);
  JytValue values[] = {input};
  int ok = 1, before = jyt_runtime_error_count();
  hey_runtime_set_count_errors(1);
  jyt_runtime_error_silence_push();
  JytValue result = repl_binding_fail_arithmetic(values, 1, &ok);
  JytValue error = hey_runtime_last_error_value();
  const char expected[] = "arithmetic: planned\0tail";
  CHECK(!ok && result.kind == JYT_NIL);
  CHECK(jyt_runtime_error_count() == before + 1 && jyt_runtime_last_failure_kind() == JYT_FAILURE_ARITHMETIC);
  CHECK(error.kind == JYT_STRING && jyt_string_length(&error) == sizeof expected - 1 &&
        memcmp(jyt_string_value_data(&error), expected, sizeof expected - 1) == 0);
  CHECK(jyt_string_length(&input) == 12);
  jyt_value_release(error); jyt_value_release(result); jyt_value_release(input);
  before = jyt_runtime_error_count(); ok = 1;
  JytValue non_string = jyt_int(73);
  result = repl_binding_fail_arithmetic(&non_string, 1, &ok);
  error = hey_runtime_last_error_value();
  static const char fallback[] = "arithmetic: arithmetic failure";
  CHECK(!ok && result.kind == JYT_NIL && non_string.kind == JYT_INT && non_string.as.int_value == 73);
  CHECK(jyt_runtime_error_count() == before + 1 && jyt_runtime_last_failure_kind() == JYT_FAILURE_ARITHMETIC);
  CHECK(error.kind == JYT_STRING && jyt_string_length(&error) == sizeof fallback - 1 &&
        memcmp(jyt_string_value_data(&error), fallback, sizeof fallback - 1) == 0);
  jyt_value_release(error); jyt_value_release(result);
  jyt_runtime_error_silence_pop();
}

int main(int argc, char **argv) {
  jyt_runtime_init();
  if (argc == 2 && strcmp(argv[1], "arithmetic") == 0) {
    check_arithmetic();
    jyt_runtime_shutdown();
    if (!failures) puts("string_consumer_arithmetic=PASS counted-NUL/kind/count/borrow/fallback");
    return failures ? 1 : 0;
  }
  check_name("short", 5, 1);
  check_name("twelve-bytes", 12, 1);
  check_name("a long callback name beyond inline storage", sizeof("a long callback name beyond inline storage") - 1, 1);
  check_name("short\0other", 11, 0);
  check_name("long callback name\0other", 24, 0);
  jyt_runtime_shutdown();
  if (failures) return 1;
  puts("string_consumer_repl=PASS owned-name-copy/count/refusal/retained-input");
  return 0;
}
