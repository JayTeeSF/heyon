#include "jyt_runtime.h"

#include <stdio.h>
#include <string.h>

static const unsigned char left_bytes[] = {'A', 0, 'B'};
static const unsigned char right_bytes[] = {'C', 0, 0xc3, 0xa9};
static const unsigned char joined_bytes[] = {'A', 0, 'B', 'C', 0, 0xc3, 0xa9};
static const unsigned char doubled_bytes[] = {'A', 0, 'B', 'A', 0, 'B'};

static int check(int condition, const char *message) {
  if (!condition) fprintf(stderr, "FAIL: %s\n", message);
  return condition;
}

static int exact_string(JytValue value, const unsigned char *bytes, size_t length,
                        const char *message) {
  int okay = value.kind == JYT_STRING && value.as.str.length == length &&
             (!length || memcmp(value.as.str.data, bytes, length) == 0);
  if (!okay) fprintf(stderr, "FAIL: %s kind=%d length=%zu expected_length=%zu\n",
                     message, value.kind, value.kind == JYT_STRING ? value.as.str.length : 0,
                     length);
  return okay;
}

/* Pre-existing length-aware ingress keeps the semantic RED independent of the
 * new constructor/formatter declarations. No missing symbol counts as a RED. */
static JytValue core_string(const unsigned char *bytes, size_t length) {
  return jyt_text_builtin2(jyt_bytes_from_parts(bytes, length), jyt_string("utf8"));
}

static int borrowed_clone(void) {
  unsigned char caller[] = {'A', 0, 0xc3, 0xa9, 'Z', 0};
  static const unsigned char expected[] = {'A', 0, 0xc3, 0xa9, 'Z'};
  JytValue borrowed = {0};
  borrowed.kind = JYT_STRING;
  borrowed.as.str.data = (char *)caller;
  borrowed.as.str.length = sizeof expected;
  borrowed.as.str.backing = NULL; /* Valid non-owning view, test-owned storage. */
  JytValue clone = jyt_value_clone(borrowed);
  int okay = exact_string(clone, expected, sizeof expected, "borrowed clone lost bytes");
  okay &= check(clone.kind == JYT_STRING && clone.as.str.backing != NULL,
                "borrowed clone did not acquire an owned backing");
  caller[0] = 'X';
  okay &= exact_string(clone, expected, sizeof expected, "borrowed clone aliases caller storage");
  jyt_value_release(clone);
  jyt_value_release(borrowed);
  okay &= check(caller[0] == 'X' && caller[2] == 0xc3, "clone retirement changed borrowed storage");
  return okay;
}

static int shared_concat(void) {
  JytValue left = core_string(left_bytes, sizeof left_bytes);
  JytValue right = core_string(right_bytes, sizeof right_bytes);
  JytValue *result = jyt_llvm_add_value(&left, &right);
  int okay = exact_string(*result, joined_bytes, sizeof joined_bytes, "shared concat truncated NUL");
  okay &= exact_string(left, left_bytes, sizeof left_bytes, "shared concat mutated left caller");
  okay &= exact_string(right, right_bytes, sizeof right_bytes, "shared concat mutated right caller");
  jyt_llvm_release_value_ptr(result);
  okay &= exact_string(left, left_bytes, sizeof left_bytes, "concat result retirement invalidated caller");
  jyt_value_release(left);
  jyt_value_release(right);
  return okay;
}

static int alias_concat(void) {
  JytValue original = core_string(left_bytes, sizeof left_bytes);
  JytValue result = jyt_add(jyt_value_clone(original), jyt_value_clone(original));
  int okay = exact_string(result, doubled_bytes, sizeof doubled_bytes, "alias concat truncated NUL");
  okay &= exact_string(original, left_bytes, sizeof left_bytes, "alias concat mutated caller");
  jyt_value_release(result);
  okay &= exact_string(original, left_bytes, sizeof left_bytes, "alias result retirement invalidated caller");
  jyt_value_release(original);
  return okay;
}

#ifndef STRUCTURED_STRING_CORE_ONLY
static int adapters(void) {
  unsigned char caller[] = {'A', 0, 0xc3, 0xa9, 'Z'};
  static const unsigned char expected[] = {'A', 0, 0xc3, 0xa9, 'Z'};
  JytValue *input = jyt_llvm_string_range_value((const char *)caller, sizeof caller);
  int okay = exact_string(*input, expected, sizeof expected, "constant range ingress lost bytes");
  caller[0] = 'X';
  okay &= exact_string(*input, expected, sizeof expected, "constant range aliases source payload");
  JytValue *result = jyt_llvm_to_s_borrowed_value(input);
  okay &= check(result != input && result->box_refs == 0, "formatter did not return a fresh owned box");
  okay &= exact_string(*result, expected, sizeof expected, "formatter truncated String identity");
  okay &= exact_string(*input, expected, sizeof expected, "formatter changed borrowed input");
  jyt_llvm_release_value_ptr(result);
  okay &= exact_string(*input, expected, sizeof expected, "formatter result retirement invalidated caller");
  jyt_llvm_release_value_ptr(input);

  JytValue borrowed = {0};
  borrowed.kind = JYT_STRING;
  borrowed.as.str.data = (char *)caller;
  borrowed.as.str.length = sizeof caller;
  borrowed.as.str.backing = NULL;
  result = jyt_llvm_to_s_borrowed_value(&borrowed);
  okay &= exact_string(*result, caller, sizeof caller, "formatter lost borrowed String bytes");
  caller[0] = 'Y';
  static const unsigned char snapshot[] = {'X', 0, 0xc3, 0xa9, 'Z'};
  okay &= exact_string(*result, snapshot, sizeof snapshot, "formatter result aliases borrowed view");
  jyt_llvm_release_value_ptr(result);

  JytValue *empty = jyt_llvm_string_range_value(NULL, 0);
  okay &= exact_string(*empty, (const unsigned char *)"", 0, "empty constant ingress changed");
  jyt_llvm_release_value_ptr(empty);
  return okay;
}

static int display(void) {
  JytValue inputs[] = {jyt_int(-42), jyt_float(0.5), jyt_bool(0), jyt_nil()};
  const char *expected[] = {"-42", "0.5", "false", "nil"};
  int okay = 1;
  for (size_t index = 0; index < sizeof inputs / sizeof inputs[0]; ++index) {
    JytKind kind = inputs[index].kind;
    JytValue *result = jyt_llvm_to_s_borrowed_value(&inputs[index]);
    okay &= exact_string(*result, (const unsigned char *)expected[index], strlen(expected[index]),
                         "scalar display changed");
    okay &= check(result != &inputs[index] && inputs[index].kind == kind,
                  "scalar formatter consumed caller or reused input box");
    jyt_llvm_release_value_ptr(result);
    jyt_value_release(inputs[index]);
  }
  JytValue *result = jyt_llvm_to_s_borrowed_value(NULL);
  okay &= exact_string(*result, (const unsigned char *)"nil", 3, "null box display changed");
  jyt_llvm_release_value_ptr(result);

  const char *json_text = "{\"n\":0.5,\"text\":\"a\\u0000b\"}";
  JytValue *json = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"n\":0.5,\"text\":\"a\\u0000b\"}"));
  result = jyt_llvm_to_s_borrowed_value(json);
  okay &= exact_string(*result, (const unsigned char *)json_text, strlen(json_text), "JSON display changed");
  jyt_llvm_release_value_ptr(result);
  JytValue observed = jyt_json_stringify(jyt_value_clone(*json));
  okay &= exact_string(observed, (const unsigned char *)json_text, strlen(json_text),
                       "JSON display retirement changed caller");
  jyt_value_release(observed);
  jyt_llvm_release_value_ptr(json);
  return okay;
}

static int mixed(void) {
  JytValue values[] = {
    jyt_add(jyt_string("n="), jyt_int(7)),
    jyt_add(jyt_nil(), jyt_string("x")),
    jyt_add(jyt_bool(0), jyt_string("!")),
    jyt_add(jyt_string("n="), jyt_float(0.5))
  };
  const char *expected[] = {"n=7", "nilx", "false!", "n=0.5"};
  int okay = 1;
  for (size_t index = 0; index < sizeof values / sizeof values[0]; ++index) {
    okay &= exact_string(values[index], (const unsigned char *)expected[index], strlen(expected[index]),
                         "mixed scalar concat display changed");
    jyt_value_release(values[index]);
  }
  return okay;
}

static int retirement(void) {
  int okay = 1;
  for (size_t iteration = 0; iteration < 512; ++iteration) {
    JytValue *input = jyt_llvm_string_range_value((const char *)left_bytes, sizeof left_bytes);
    JytValue *formatted = jyt_llvm_to_s_borrowed_value(input);
    JytValue *joined = jyt_llvm_add_value(formatted, formatted);
    okay &= exact_string(*joined, doubled_bytes, sizeof doubled_bytes, "repeated concat changed bytes");
    jyt_llvm_release_value_ptr(formatted);
    okay &= exact_string(*input, left_bytes, sizeof left_bytes, "repeated retirement invalidated caller");
    jyt_llvm_release_value_ptr(input);
    okay &= exact_string(*joined, doubled_bytes, sizeof doubled_bytes, "returned result depends on retired caller");
    jyt_llvm_release_value_ptr(joined);
  }
  return okay;
}
#endif

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  jyt_runtime_init();
  int okay = 0;
  if (!strcmp(argv[1], "borrowed-clone")) okay = borrowed_clone();
  else if (!strcmp(argv[1], "shared-concat")) okay = shared_concat();
  else if (!strcmp(argv[1], "alias-concat")) okay = alias_concat();
#ifndef STRUCTURED_STRING_CORE_ONLY
  else if (!strcmp(argv[1], "adapters")) okay = adapters();
  else if (!strcmp(argv[1], "display")) okay = display();
  else if (!strcmp(argv[1], "mixed")) okay = mixed();
  else if (!strcmp(argv[1], "retirement")) okay = retirement();
#endif
  else { fputs("unknown structured String boundary cell\n", stderr); return 2; }
  okay &= check(jyt_runtime_error_count() == 0, "runtime recorded an unexpected error");
  jyt_runtime_shutdown();
  if (okay) puts("PASS: structured string boundary");
  return okay ? 0 : 1;
}
