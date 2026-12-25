#include "hey_runtime.h"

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

static int exact_string(HeyValue value, const unsigned char *bytes, size_t length,
                        const char *message) {
  int okay = value.kind == HEY_STRING && value.as.str.length == length &&
             (!length || memcmp(value.as.str.data, bytes, length) == 0);
  if (!okay) fprintf(stderr, "FAIL: %s kind=%d length=%zu expected_length=%zu\n",
                     message, value.kind, value.kind == HEY_STRING ? value.as.str.length : 0,
                     length);
  return okay;
}

/* Pre-existing length-aware ingress keeps the semantic RED independent of the
 * new constructor/formatter declarations. No missing symbol counts as a RED. */
static HeyValue core_string(const unsigned char *bytes, size_t length) {
  return hey_text_builtin2(hey_bytes_from_parts(bytes, length), hey_string("utf8"));
}

static int borrowed_clone(void) {
  unsigned char caller[] = {'A', 0, 0xc3, 0xa9, 'Z', 0};
  static const unsigned char expected[] = {'A', 0, 0xc3, 0xa9, 'Z'};
  HeyValue borrowed = {0};
  borrowed.kind = HEY_STRING;
  borrowed.as.str.data = (char *)caller;
  borrowed.as.str.length = sizeof expected;
  borrowed.as.str.backing = NULL; /* Valid non-owning view, test-owned storage. */
  HeyValue clone = hey_value_clone(borrowed);
  int okay = exact_string(clone, expected, sizeof expected, "borrowed clone lost bytes");
  okay &= check(clone.kind == HEY_STRING && clone.as.str.backing != NULL,
                "borrowed clone did not acquire an owned backing");
  caller[0] = 'X';
  okay &= exact_string(clone, expected, sizeof expected, "borrowed clone aliases caller storage");
  hey_value_release(clone);
  hey_value_release(borrowed);
  okay &= check(caller[0] == 'X' && caller[2] == 0xc3, "clone retirement changed borrowed storage");
  return okay;
}

static int shared_concat(void) {
  HeyValue left = core_string(left_bytes, sizeof left_bytes);
  HeyValue right = core_string(right_bytes, sizeof right_bytes);
  HeyValue *result = hey_llvm_add_value(&left, &right);
  int okay = exact_string(*result, joined_bytes, sizeof joined_bytes, "shared concat truncated NUL");
  okay &= exact_string(left, left_bytes, sizeof left_bytes, "shared concat mutated left caller");
  okay &= exact_string(right, right_bytes, sizeof right_bytes, "shared concat mutated right caller");
  hey_llvm_release_value_ptr(result);
  okay &= exact_string(left, left_bytes, sizeof left_bytes, "concat result retirement invalidated caller");
  hey_value_release(left);
  hey_value_release(right);
  return okay;
}

static int alias_concat(void) {
  HeyValue original = core_string(left_bytes, sizeof left_bytes);
  HeyValue result = hey_add(hey_value_clone(original), hey_value_clone(original));
  int okay = exact_string(result, doubled_bytes, sizeof doubled_bytes, "alias concat truncated NUL");
  okay &= exact_string(original, left_bytes, sizeof left_bytes, "alias concat mutated caller");
  hey_value_release(result);
  okay &= exact_string(original, left_bytes, sizeof left_bytes, "alias result retirement invalidated caller");
  hey_value_release(original);
  return okay;
}

#ifndef STRUCTURED_STRING_CORE_ONLY
static int adapters(void) {
  unsigned char caller[] = {'A', 0, 0xc3, 0xa9, 'Z'};
  static const unsigned char expected[] = {'A', 0, 0xc3, 0xa9, 'Z'};
  HeyValue *input = hey_llvm_string_range_value((const char *)caller, sizeof caller);
  int okay = exact_string(*input, expected, sizeof expected, "constant range ingress lost bytes");
  caller[0] = 'X';
  okay &= exact_string(*input, expected, sizeof expected, "constant range aliases source payload");
  HeyValue *result = hey_llvm_to_s_borrowed_value(input);
  okay &= check(result != input && result->box_refs == 0, "formatter did not return a fresh owned box");
  okay &= exact_string(*result, expected, sizeof expected, "formatter truncated String identity");
  okay &= exact_string(*input, expected, sizeof expected, "formatter changed borrowed input");
  hey_llvm_release_value_ptr(result);
  okay &= exact_string(*input, expected, sizeof expected, "formatter result retirement invalidated caller");
  hey_llvm_release_value_ptr(input);

  HeyValue borrowed = {0};
  borrowed.kind = HEY_STRING;
  borrowed.as.str.data = (char *)caller;
  borrowed.as.str.length = sizeof caller;
  borrowed.as.str.backing = NULL;
  result = hey_llvm_to_s_borrowed_value(&borrowed);
  okay &= exact_string(*result, caller, sizeof caller, "formatter lost borrowed String bytes");
  caller[0] = 'Y';
  static const unsigned char snapshot[] = {'X', 0, 0xc3, 0xa9, 'Z'};
  okay &= exact_string(*result, snapshot, sizeof snapshot, "formatter result aliases borrowed view");
  hey_llvm_release_value_ptr(result);

  HeyValue *empty = hey_llvm_string_range_value(NULL, 0);
  okay &= exact_string(*empty, (const unsigned char *)"", 0, "empty constant ingress changed");
  hey_llvm_release_value_ptr(empty);
  return okay;
}

static int display(void) {
  HeyValue inputs[] = {hey_int(-42), hey_float(0.5), hey_bool(0), hey_nil()};
  const char *expected[] = {"-42", "0.5", "false", "nil"};
  int okay = 1;
  for (size_t index = 0; index < sizeof inputs / sizeof inputs[0]; ++index) {
    HeyKind kind = inputs[index].kind;
    HeyValue *result = hey_llvm_to_s_borrowed_value(&inputs[index]);
    okay &= exact_string(*result, (const unsigned char *)expected[index], strlen(expected[index]),
                         "scalar display changed");
    okay &= check(result != &inputs[index] && inputs[index].kind == kind,
                  "scalar formatter consumed caller or reused input box");
    hey_llvm_release_value_ptr(result);
    hey_value_release(inputs[index]);
  }
  HeyValue *result = hey_llvm_to_s_borrowed_value(NULL);
  okay &= exact_string(*result, (const unsigned char *)"nil", 3, "null box display changed");
  hey_llvm_release_value_ptr(result);

  const char *json_text = "{\"n\":0.5,\"text\":\"a\\u0000b\"}";
  HeyValue *json = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"n\":0.5,\"text\":\"a\\u0000b\"}"));
  result = hey_llvm_to_s_borrowed_value(json);
  okay &= exact_string(*result, (const unsigned char *)json_text, strlen(json_text), "JSON display changed");
  hey_llvm_release_value_ptr(result);
  HeyValue observed = hey_json_stringify(hey_value_clone(*json));
  okay &= exact_string(observed, (const unsigned char *)json_text, strlen(json_text),
                       "JSON display retirement changed caller");
  hey_value_release(observed);
  hey_llvm_release_value_ptr(json);
  return okay;
}

static int mixed(void) {
  HeyValue values[] = {
    hey_add(hey_string("n="), hey_int(7)),
    hey_add(hey_nil(), hey_string("x")),
    hey_add(hey_bool(0), hey_string("!")),
    hey_add(hey_string("n="), hey_float(0.5))
  };
  const char *expected[] = {"n=7", "nilx", "false!", "n=0.5"};
  int okay = 1;
  for (size_t index = 0; index < sizeof values / sizeof values[0]; ++index) {
    okay &= exact_string(values[index], (const unsigned char *)expected[index], strlen(expected[index]),
                         "mixed scalar concat display changed");
    hey_value_release(values[index]);
  }
  return okay;
}

static int retirement(void) {
  int okay = 1;
  for (size_t iteration = 0; iteration < 512; ++iteration) {
    HeyValue *input = hey_llvm_string_range_value((const char *)left_bytes, sizeof left_bytes);
    HeyValue *formatted = hey_llvm_to_s_borrowed_value(input);
    HeyValue *joined = hey_llvm_add_value(formatted, formatted);
    okay &= exact_string(*joined, doubled_bytes, sizeof doubled_bytes, "repeated concat changed bytes");
    hey_llvm_release_value_ptr(formatted);
    okay &= exact_string(*input, left_bytes, sizeof left_bytes, "repeated retirement invalidated caller");
    hey_llvm_release_value_ptr(input);
    okay &= exact_string(*joined, doubled_bytes, sizeof doubled_bytes, "returned result depends on retired caller");
    hey_llvm_release_value_ptr(joined);
  }
  return okay;
}
#endif

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  hey_runtime_init();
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
  okay &= check(hey_runtime_error_count() == 0, "runtime recorded an unexpected error");
  hey_runtime_shutdown();
  if (okay) puts("PASS: structured string boundary");
  return okay ? 0 : 1;
}
