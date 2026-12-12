#include "jyt_runtime.h"

#include <stdio.h>
#include <string.h>

#define CHECK(test, message) do { if (!(test)) { fprintf(stderr, "%s\n", message); return 1; } } while (0)

static int bytes_equal(JytValue value, const unsigned char *expected, size_t length) {
  return value.kind == JYT_BYTES && value.as.bytes_value.length == length &&
    (!length || memcmp(value.as.bytes_value.data, expected, length) == 0);
}

static int string_equal(JytValue value, const unsigned char *expected, size_t length) {
  return value.kind == JYT_STRING && value.as.str.length == length &&
    (!length || memcmp(value.as.str.data, expected, length) == 0);
}

static JytValue string_data(const unsigned char *data, size_t length) {
  return jyt_text_builtin2(jyt_bytes_from_parts(data, length), jyt_string("utf8"));
}

int main(int argc, char **argv) {
  CHECK(argc == 2, "select one probe");
  jyt_runtime_init();
  static const unsigned char nul_a[] = {0, 'A'};
  static const unsigned char mixed[] = {'A', 0, 0xc3, 0xa9, 0xf0, 0x9f, 0x98, 0x80, 'Z'};
  if (strcmp(argv[1], "bytes") == 0) {
    JytValue original = string_data(nul_a, sizeof nul_a);
    CHECK(string_equal(original, nul_a, sizeof nul_a), "text lost source bytes");
    JytValue plain = jyt_bytes_builtin(jyt_value_clone(original));
    CHECK(bytes_equal(plain, nul_a, sizeof nul_a), "bytes(string) truncated embedded NUL");
    jyt_value_release(plain);
    JytValue encoded = jyt_bytes_builtin2(jyt_value_clone(original), jyt_string("utf8"));
    CHECK(bytes_equal(encoded, nul_a, sizeof nul_a), "bytes(string, utf8) truncated embedded NUL");
    jyt_value_release(encoded);
    JytValue ascii = jyt_bytes_builtin2(original, jyt_string("ascii"));
    CHECK(bytes_equal(ascii, nul_a, sizeof nul_a), "bytes(string, ascii) truncated embedded NUL");
    jyt_value_release(ascii);
  } else if (strcmp(argv[1], "json") == 0) {
    JytValue original = string_data(nul_a, sizeof nul_a);
    JytValue json = jyt_json_stringify(jyt_value_clone(original));
    const unsigned char *expected = (const unsigned char *)"\"\\u0000A\"";
    CHECK(string_equal(json, expected, strlen((const char *)expected)), "to_json truncated embedded NUL");
    jyt_value_release(json);
    json = jyt_json_stringify_canonical(original);
    CHECK(string_equal(json, expected, strlen((const char *)expected)), "canonical to_json truncated embedded NUL");
    jyt_value_release(json);
  } else if (strcmp(argv[1], "parse") == 0) {
    JytValue parsed = hey_json_parse(jyt_string("\"\\u0000A\""));
    CHECK(string_equal(parsed, nul_a, sizeof nul_a), "JSON decoded value truncated embedded NUL");
    jyt_value_release(parsed);
  } else if (strcmp(argv[1], "roundtrip") == 0) {
    JytValue array = jyt_json_push(jyt_json_empty_array(), string_data(mixed, sizeof mixed));
    JytValue json = jyt_json_stringify(array);
    const unsigned char expected[] = "[\"A\\u0000\xc3\xa9\xf0\x9f\x98\x80Z\"]";
    CHECK(string_equal(json, expected, sizeof expected - 1), "nested UTF-8 JSON data changed");
    JytValue parsed = hey_json_parse(json);
    JytValue value = jyt_json_get(parsed, jyt_int(0));
    CHECK(string_equal(value, mixed, sizeof mixed), "nested UTF-8 JSON roundtrip changed");
    JytValue bytes = jyt_bytes_builtin2(value, jyt_string("utf8"));
    CHECK(bytes_equal(bytes, mixed, sizeof mixed), "UTF-8 bytes roundtrip changed");
    jyt_value_release(bytes);
  } else if (strcmp(argv[1], "ascii") == 0) {
    static const unsigned char non_ascii_after_nul[] = {0, 0xc3, 0xa9};
    hey_runtime_set_count_errors(1);
    int before = jyt_runtime_error_count();
    jyt_runtime_error_silence_push();
    JytValue result = jyt_bytes_builtin2(string_data(non_ascii_after_nul, sizeof non_ascii_after_nul), jyt_string("ascii"));
    jyt_runtime_error_silence_pop();
    CHECK(result.kind == JYT_NIL && jyt_runtime_error_count() == before + 1,
          "ASCII validation skipped non-ASCII bytes after NUL");
    jyt_value_release(result);
  } else {
    CHECK(0, "unknown probe");
  }
  jyt_runtime_shutdown();
  puts("PASS: exact string data");
  return 0;
}
