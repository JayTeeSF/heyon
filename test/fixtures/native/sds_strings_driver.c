/* SDS String primitives (docs/agents/sds-strings.md): the data pointer is the String, its header precedes it. */
#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Exported producers the header does not declare. */
char *hey_llvm_env_os_string(void);
char *hey_llvm_string_cstr_lit_i64(const char *prefix, long prefix_length, long value, const char *suffix, long suffix_length);

static int failures = 0;
#define CHECK(label, condition) do { if (condition) printf("ok   %s\n", label); else { printf("FAIL %s\n", label); failures++; } } while (0)

int main(void) {
  hey_runtime_init();

  char *a = hey_sds_new("hello, world", 12);
  CHECK("new: bytes and NUL terminator", memcmp(a, "hello, world", 13) == 0);
  CHECK("new: header length", hey_sds_length(a) == 12);
  CHECK("new: one reference", hey_sds_refs(a) == 1);

  const char nul_text[] = {'a', 0, 'b', 0, 'c'};
  char *n = hey_sds_new(nul_text, sizeof(nul_text));
  CHECK("embedded NUL: length is the header's, not strlen", hey_sds_length(n) == 5 && strlen(n) == 1);
  CHECK("embedded NUL: bytes preserved", memcmp(n, nul_text, 5) == 0 && n[5] == 0);

  char *e = hey_sds_new("", 0);
  char *x = hey_sds_new("x", 1);
  CHECK("short: empty String has length 0", hey_sds_length(e) == 0 && e[0] == 0);
  CHECK("short: one-byte Strings are shared", x == hey_sds_new("x", 1) && hey_sds_length(x) == 1);
  hey_sds_release(e);
  hey_sds_release(x);

  hey_sds_retain(a);
  CHECK("retain: two references", hey_sds_refs(a) == 2);
  hey_sds_release(a);
  CHECK("release: back to one reference", hey_sds_refs(a) == 1);

  HeyValue boxed = hey_sds_to_value(n);
  CHECK("to_value: shares the header", boxed.as.str.data == n && hey_sds_refs(n) == 2);
  CHECK("to_value: keeps embedded NUL length", boxed.as.str.length == 5);
  char *back = hey_sds_from_value(&boxed);
  CHECK("from_value: whole inline String is the same pointer", back == n && hey_sds_refs(n) == 3);
  hey_sds_release(back);
  hey_value_release(boxed);
  CHECK("value release: one reference left", hey_sds_refs(n) == 1);

  HeyValue view = hey_string_from_range("prefix-tail", 6);
  char *copied = hey_sds_from_value(&view);
  CHECK("from_value: a String round trips with its length", hey_sds_length(copied) == 6 && memcmp(copied, "prefix", 6) == 0);
  hey_sds_release(copied);
  hey_value_release(view);

  char *malloced = strdup("adopted text");
  char *adopted = hey_sds_adopt(malloced);
  CHECK("adopt: copies into the inline form", hey_sds_length(adopted) == 12 && strcmp(adopted, "adopted text") == 0 && hey_sds_refs(adopted) == 1);
  hey_sds_release(adopted);

  HeyValue *boxed_sds = hey_llvm_string_value_sds((HeySds){a});
  CHECK("string_value_sds: box shares the String", boxed_sds->as.str.data == a && hey_sds_refs(a) == 2);
  hey_llvm_release_value_ptr(boxed_sds);
  CHECK("string_value_sds: release returns the reference", hey_sds_refs(a) == 1);

  /* Producers build SDS Strings directly and read input lengths from the header (embedded NUL is data). */
  char *joined = hey_llvm_concat_string(n, a);
  CHECK("concat: header length counts embedded NUL", hey_sds_length(joined) == 17 && memcmp(joined, nul_text, 5) == 0 && memcmp(joined + 5, "hello, world", 13) == 0);
  char *empty_join = hey_llvm_concat_string(hey_sds_new("", 0), NULL);
  CHECK("concat: empty and NULL give the empty String", hey_sds_length(empty_join) == 0);
  char *middle = hey_llvm_slice_string(joined, 3, 4);
  CHECK("slice: crosses embedded NUL by length", hey_sds_length(middle) == 4 && memcmp(middle, joined + 3, 4) == 0);
  char *clamped = hey_llvm_slice_string(joined, 15, 10);
  CHECK("slice: clamps to the header length", hey_sds_length(clamped) == 2 && strcmp(clamped, "ld") == 0);
  HeyValue *slice_box = hey_llvm_slice_string_value(joined, 0, 5);
  CHECK("slice value: box keeps embedded NUL", slice_box->kind == HEY_STRING && slice_box->as.str.length == 5);
  hey_llvm_release_value_ptr(slice_box);
  char *padded = hey_sds_new("  a\0b  ", 7);
  char *trimmed = hey_llvm_trim_string(padded);
  CHECK("trim: by header length", hey_sds_length(trimmed) == 3 && memcmp(trimmed, "a\0b", 4) == 0);
  char *twice = hey_llvm_string_repeat_value(n, 2);
  CHECK("repeat: header length", hey_sds_length(twice) == 10 && memcmp(twice + 5, nul_text, 5) == 0);
  char *none = hey_llvm_string_repeat_value(a, -1);
  CHECK("repeat: negative count gives the empty String", hey_sds_length(none) == 0);
  char *fixed = hey_llvm_format_fixed_string(12345, 2);
  char *digits = hey_llvm_format_fixed_string(-9223372036854775807L - 1, 0);
  CHECK("format_fixed: scale 0 renders the most negative Int", strcmp(digits, "-9223372036854775808") == 0 && hey_sds_length(digits) == 20);
  char *digit = hey_llvm_format_fixed_string(7, 0);
  CHECK("format_fixed: a single digit is a shared String", digit == hey_sds_new("7", 1));
  hey_sds_release(digits);
  hey_sds_release(digit);
  CHECK("format_fixed: an SDS String", hey_sds_length(fixed) == strlen(fixed) && strcmp(fixed, "123.45") == 0);
  HeyValue *acc = hey_llvm_string_value(HEY_SDS_ARG(""));
  acc = hey_llvm_string_append_cstr_owned(acc, a);
  acc = hey_llvm_string_append_cstr_owned(acc, n);
  CHECK("append: piece shared by length, embedded NUL kept", acc->as.str.length == 17 && memcmp(acc->as.str.data + 12, nul_text, 5) == 0);
  CHECK("append: the piece keeps its own reference", hey_sds_refs(n) == 1);
  char *snapshot = hey_llvm_string_acc_cstr(acc);
  CHECK("acc read-out: shares the accumulator String", snapshot == acc->as.str.data && hey_sds_length(snapshot) == 17);
  acc = hey_llvm_string_append_cstr_owned(acc, a);
  CHECK("acc read-out: a later append leaves the read-out unchanged", hey_sds_length(snapshot) == 17 && acc->as.str.length == 29 && snapshot != acc->as.str.data);
  hey_sds_release(snapshot);
  hey_llvm_release_value_ptr(acc);
  CHECK("starts_with: compares past embedded NUL", hey_llvm_string_starts_with(joined, n) == 1 && hey_llvm_string_starts_with(n, joined) == 0);
  char *nul_b = hey_sds_new("a\0x", 3);
  CHECK("starts_with: a different byte after NUL does not match", hey_llvm_string_starts_with(n, nul_b) == 0);
  CHECK("ends_with: by header length", hey_llvm_string_ends_with(joined, n) == 0 && hey_llvm_string_ends_with(joined, clamped) == 1);
  CHECK("ends_with: empty suffix matches", hey_llvm_string_ends_with(n, hey_sds_new("", 0)) == 1);
  hey_sds_release(nul_b);
  /* Map keys from compiled code are SDS Strings: the map shares the key instead of copying it. */
  char *station = hey_sds_new("Abo", 3);
  char *other = hey_sds_new("Abu", 3);
  HeyValue *seed = hey_llvm_json_object_literal_seed_value(4);
  HeyValue *map = hey_llvm_json_put_key_i64(seed, station, 7);
  CHECK("map key: inserted key is shared, not copied", hey_sds_refs(station) == 2);
  HeyValue *map2 = hey_llvm_json_put_key_i64(map, other, 9);
  CHECK("map key: shared keys are found again", hey_llvm_json_get_key_i64(map2, station) == 7 && hey_llvm_json_get_key_i64(map2, other) == 9 && hey_llvm_json_len_i64(map2) == 2);
  HeyValue *map3 = hey_llvm_json_put_key_i64(map2, NULL, 3);
  CHECK("map key: NULL is the empty String", hey_llvm_json_get_key_i64(map3, hey_sds_new("", 0)) == 3);
  hey_llvm_release_value_ptr(seed);
  hey_llvm_release_value_ptr(map);
  hey_llvm_release_value_ptr(map2);
  hey_llvm_release_value_ptr(map3);
  CHECK("map key: releasing the maps returns the key references", hey_sds_refs(station) == 1 && hey_sds_refs(other) == 1);
  char *nul_c = hey_sds_new("Ab\0c", 4);
  char *nul_d = hey_sds_new("Ab\0d", 4);
  HeyValue *seed_nul = hey_llvm_json_object_literal_seed_value(4);
  HeyValue *nul_map = hey_llvm_json_put_key_i64(seed_nul, nul_c, 1);
  HeyValue *nul_map2 = hey_llvm_json_put_key_i64(nul_map, nul_d, 2);
  CHECK("map read: key length from the header (embedded NUL)", hey_llvm_json_len_i64(nul_map2) == 2 && hey_llvm_json_get_key_i64(nul_map2, nul_c) == 1 && hey_llvm_json_get_key_i64(nul_map2, nul_d) == 2 && hey_llvm_json_has_key_i64(nul_map2, nul_d) == 1);
  hey_llvm_release_value_ptr(seed_nul);
  hey_llvm_release_value_ptr(nul_map);
  hey_llvm_release_value_ptr(nul_map2);
  hey_sds_release(nul_c);
  hey_sds_release(nul_d);
  hey_sds_release(station);
  hey_sds_release(other);
  char *cmp_ab = hey_sds_new("ab", 2);
  char *cmp_ab_copy = hey_sds_new("ab", 2);
  char *cmp_abc = hey_sds_new("abc", 3);
  char *cmp_nul_x = hey_sds_new("a\0x", 3);
  CHECK("compare: equal Strings and the same pointer", hey_sds_compare(cmp_ab, cmp_ab_copy) == 0 && hey_sds_compare(cmp_ab, cmp_ab) == 0);
  CHECK("compare: embedded NUL is an ordinary byte", hey_sds_compare(cmp_nul_x, n) > 0 && hey_sds_compare(n, cmp_nul_x) < 0);
  CHECK("compare: a prefix sorts first", hey_sds_compare(cmp_ab, cmp_abc) < 0 && hey_sds_compare(cmp_abc, cmp_ab) > 0);
  CHECK("compare: NULL is the empty String", hey_sds_compare(NULL, hey_sds_new("", 0)) == 0 && hey_sds_compare(NULL, cmp_ab) < 0);
  hey_sds_release(cmp_ab);
  hey_sds_release(cmp_ab_copy);
  hey_sds_release(cmp_abc);
  hey_sds_release(cmp_nul_x);
  HeyValue *nul_box = hey_llvm_string_value_sds((HeySds){n});
  char *cut_short = hey_sds_new("a", 1);
  CHECK("value_eq: a String box against an SDS String by length", hey_llvm_value_eq_cstr_i64(nul_box, n) == 1 && hey_llvm_value_eq_cstr_i64(nul_box, cut_short) == 0);
  CHECK("value_find: needle length from the header", hey_llvm_value_find_cstr_i64(nul_box, hey_sds_new("c", 1)) == 4);
  hey_llvm_release_value_ptr(nul_box);
  hey_sds_release(cut_short);
  char *n_copy = hey_llvm_slice_string(n, 0, 5);
  char *cut_short_eq = hey_sds_new("a", 1);
  char *find_text = hey_sds_new("ab\0abc", 6);
  char *find_needle = hey_sds_new("abc", 3);
  char *find_nul = hey_sds_new("b\0a", 3);
  CHECK("equal: by header length", hey_sds_equal_i64(n, n_copy) == 1 && n_copy != n && hey_sds_equal_i64(n, cut_short_eq) == 0);
  CHECK("find: past an embedded NUL", hey_sds_find_i64(find_text, find_needle) == 3 && hey_sds_find_i64(find_text, find_nul) == 1);
  CHECK("find: missing, empty and longer needles", hey_sds_find_i64(find_needle, find_text) == -1 && hey_sds_find_i64(find_text, hey_sds_new("", 0)) == 0 && hey_sds_find_i64(find_text, hey_sds_new("z", 1)) == -1);
  CHECK("contains: counted, NULL is false", hey_sds_contains_i64(find_text, find_nul) == 1 && hey_sds_contains_i64(NULL, find_nul) == 0);
  hey_sds_release(find_text);
  hey_sds_release(find_needle);
  hey_sds_release(find_nul);
  hey_sds_release(n_copy);
  char *list_text = hey_sds_new("[]", 2);
  HeyValue *list_seed = hey_llvm_json_parse_cstr((HeySds){list_text});
  HeyValue *list = hey_llvm_json_push_cstr(list_seed, a);
  CHECK("push: a raw String is shared, not copied", hey_sds_refs(a) == 2 && hey_llvm_json_len_i64(list) == 1);
  hey_llvm_release_value_ptr(list);
  hey_llvm_release_value_ptr(list_seed);
  hey_sds_release(list_text);
  CHECK("push: releasing the list returns the reference", hey_sds_refs(a) == 1);
  char *mixed_case = hey_sds_new("Ab\0c", 4);
  char *upper_case = hey_llvm_text_upper_string(mixed_case);
  CHECK("upper: header length, embedded NUL kept", hey_sds_length(upper_case) == 4 && memcmp(upper_case, "AB\0C", 4) == 0);
  char *already = hey_llvm_text_upper_string(upper_case);
  CHECK("upper: an unchanged String is shared", already == upper_case && hey_sds_refs(upper_case) == 2);
  hey_sds_release(already);
  hey_sds_release(upper_case);
  hey_sds_release(mixed_case);
  char *dashed = hey_sds_new("a-b\0-c", 6);
  char *dash = hey_sds_new("-", 1);
  char *plus = hey_sds_new("+", 1);
  char *replaced = hey_llvm_text_replace_string(dashed, dash, plus);
  CHECK("replace: an SDS String by length, embedded NUL kept", hey_sds_length(replaced) == 6 && memcmp(replaced, "a+b\0+c", 6) == 0);
  char *os_name = hey_llvm_env_os_string();
  CHECK("env_os: a producer hands over its String as SDS", hey_sds_length(os_name) == strlen(os_name) && hey_sds_length(os_name) > 0);
  hey_sds_release(os_name);
  hey_sds_release(replaced);
  hey_sds_release(dashed);
  char *doc_text = hey_sds_new("{\"a\":[1,2],\"b\":\"x\"}", 19);
  HeyValue *doc = hey_llvm_json_parse_cstr((HeySds){doc_text});
  char *rendered = hey_llvm_json_stringify_cstr(doc);
  CHECK("stringify: built in place as an SDS String", hey_sds_length(rendered) == strlen(rendered) && strcmp(rendered, "{\"a\":[1,2],\"b\":\"x\"}") == 0 && hey_sds_refs(rendered) == 1);
  char big_text[512];
  size_t big_used = 0;
  big_text[big_used++] = '[';
  for (int item = 0; item < 30; item++) big_used += (size_t)snprintf(big_text + big_used, sizeof(big_text) - big_used, "%s\"item-%02d\"", item ? "," : "", item);
  big_text[big_used++] = ']';
  char *big_sds = hey_sds_new(big_text, big_used);
  HeyValue *big = hey_llvm_json_parse_cstr((HeySds){big_sds});
  char *big_rendered = hey_llvm_json_stringify_cstr(big);
  CHECK("stringify: a buffer grown past its first block is still one SDS String", hey_sds_length(big_rendered) == big_used && memcmp(big_rendered, big_text, big_used) == 0 && ((uintptr_t)big_rendered & 15u) == 0);
  hey_sds_release(big_rendered);
  hey_llvm_release_value_ptr(big);
  hey_sds_release(big_sds);
  hey_sds_release(rendered);
  hey_llvm_release_value_ptr(doc);
  hey_sds_release(doc_text);
  char *word = hey_sds_new("word", 4);
  char *keyed = hey_llvm_string_cstr_lit_i64(word, 4, -37, "", 0);
  CHECK("literal + Int: an SDS String", hey_sds_length(keyed) == 7 && strcmp(keyed, "word-37") == 0 && ((uintptr_t)keyed & 15u) == 0);
  char *pair_text = hey_sds_new("[\"a\",\"b\"]", 9);
  HeyValue *pair = hey_llvm_json_parse_cstr((HeySds){pair_text});
  char *joined_pair = hey_llvm_join_value_string(pair, HEY_SDS_ARG("-"));
  CHECK("join: the joined String is handed over as SDS", hey_sds_length(joined_pair) == 3 && strcmp(joined_pair, "a-b") == 0);
  hey_sds_release(joined_pair);
  hey_llvm_release_value_ptr(pair);
  hey_sds_release(pair_text);
  hey_sds_release(keyed);
  hey_sds_release(word);
  HeyValue *null_box = hey_llvm_string_value_sds((HeySds){NULL});
  CHECK("string_value_sds: NULL boxes as the empty String", null_box->kind == HEY_STRING && null_box->as.str.length == 0);
  hey_llvm_release_value_ptr(null_box);
  hey_sds_release(joined);
  hey_sds_release(empty_join);
  hey_sds_release(middle);
  hey_sds_release(clamped);
  hey_sds_release(padded);
  hey_sds_release(trimmed);
  hey_sds_release(twice);
  hey_sds_release(none);
  hey_sds_release(fixed);

  hey_sds_release(a);
  hey_sds_release(n);
  hey_runtime_shutdown();
  printf("sds_strings: %s (%d failures)\n", failures ? "FAIL" : "PASS", failures);
  return failures ? 1 : 0;
}
