#include "exports.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *context = "initial";
static void check(int valid, const char *label) {
  if (!valid) { fprintf(stderr, "archive C caller [%s]: %s\n", context, label); exit(21); }
}
static void text_is(HeyValue *value, const char *bytes, size_t length) {
  check(value && value->kind == HEY_STRING, "result is a boxed String");
  check(value->as.str.length == length && memcmp(value->as.str.data, bytes, length) == 0, "literal String payload");
}
static void result_text_is(HeyValue *value, const char *bytes) {
  text_is(value, bytes, strlen(bytes));
  hey_llvm_release_value_ptr(value);
}
static long callback_count;
static HeyValue *handler(HeyValue **argv, long argc) {
  check(argc == 1 && argv[0] && argv[0]->kind == HEY_JSON, "callback receives borrowed boxed request");
  result_text_is(hey_fn_Web__path(argv[0]), "/abi");
  ++callback_count;
  HeyValue *body = hey_llvm_string_range_value("a\0b", 3);
  HeyValue *response = hey_fn_Web__text(body);
  text_is(body, "a\0b", 3); /* the exported function borrows its input */
  hey_llvm_release_value_ptr(body);
  return response; /* owned boxed result crosses the callback ABI */
}
#ifdef GOLDEN_WRONG_BODY
HeyValue *golden_bad_trim(HeyValue *value) {
  (void)value;
  return hey_llvm_string_value(HEY_SDS_ARG("wrong"));
}
#endif
#ifdef GOLDEN_WITHDRAW_OWNER
HeyValue *golden_bad_routes(HeyValue *value) { return value; }
#endif

#ifdef GOLDEN_WRONG_SDS_BODY
char *golden_bad_cache_body(void) { return hey_sds_new("wrong", 5); }
#endif
#ifdef GOLDEN_WRONG_SDS_REPRESENTATION
/* Intentional withdrawal: a plain static C literal is not an SDS String.
 * No acceptance path treats it as one or converts/casts a boxed value. */
char *golden_bad_cache_representation(void) { return "plain-c-string"; }
#endif

int main(int argc, char **argv) {
  check(argc == 2, "isolated directory argument required");
  hey_runtime_init();
  char source_path[4096], ignored_path[4096];
  check(snprintf(source_path, sizeof(source_path), "%s/a.hey", argv[1]) > 0, "input path");
  check(snprintf(ignored_path, sizeof(ignored_path), "%s/b.txt", argv[1]) > 0, "ignored path");
  for (int iteration = 0; iteration < 32; ++iteration) {
    HeyValue *input = hey_llvm_string_value(HEY_SDS_ARG("  abc  "));
    result_text_is(hey_fn_Text__trim(input), "abc");
    text_is(input, "  abc  ", 7);
    HeyValue *needle = hey_llvm_string_value(HEY_SDS_ARG("a"));
    HeyValue *replacement = hey_llvm_string_value(HEY_SDS_ARG("z"));
    result_text_is(hey_fn_Text__replace_all(input, needle, replacement), "  zbc  ");
    text_is(input, "  abc  ", 7); text_is(needle, "a", 1); text_is(replacement, "z", 1);
    hey_llvm_release_value_ptr(input); hey_llvm_release_value_ptr(needle); hey_llvm_release_value_ptr(replacement);

    HeyValue *abc = hey_llvm_string_value(HEY_SDS_ARG("abc"));
    result_text_is(hey_fn_Crypto__sha256_text(abc), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    text_is(abc, "abc", 3); hey_llvm_release_value_ptr(abc);
    HeyValue *name = hey_llvm_string_value(HEY_SDS_ARG("HEY_GOLDEN_ARCHIVE_MISSING"));
    HeyValue *fallback = hey_llvm_string_value(HEY_SDS_ARG("fallback"));
    result_text_is(hey_fn_Env__default(name, fallback), "fallback");
    text_is(fallback, "fallback", 8); hey_llvm_release_value_ptr(name); hey_llvm_release_value_ptr(fallback);
    HeyValue *dir = hey_llvm_string_value(HEY_SDS_ARG("/opt"));
    HeyValue *leaf = hey_llvm_string_value(HEY_SDS_ARG("app"));
    result_text_is(hey_fn_Files__join(dir, leaf), "/opt/app");
    text_is(dir, "/opt", 4); text_is(leaf, "app", 3);
    hey_llvm_release_value_ptr(dir); hey_llvm_release_value_ptr(leaf);
    HeyValue *record = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"b\":2,\"a\":1}"));
    result_text_is(hey_fn_Json__encode_canonical(record), "{\"a\":1,\"b\":2}");
    check(record->kind == HEY_JSON && hey_llvm_json_len_i64(record) == 2, "canonical encoding borrows record");
    hey_llvm_release_value_ptr(record);
    result_text_is(hey_fn_Version__current(), "0.99.606a"); /* ordinary Version source literal */
    context = "Cache.parser_dir typed SDS";
    char *cache = hey_fn_Cache__parser_dir();
    const char expected_cache[] = "/golden-archive/parser";
    check(hey_sds_length(cache) == sizeof(expected_cache) - 1 && memcmp(cache, expected_cache, sizeof(expected_cache) - 1) == 0, "typed SDS length and full bytes");
    hey_sds_retain(cache);
    hey_llvm_release_string_ptr(cache);
    check(hey_sds_length(cache) == sizeof(expected_cache) - 1 && memcmp(cache, expected_cache, sizeof(expected_cache) - 1) == 0, "retirement preserves retained SDS alias");
    hey_sds_release(cache);
    context = "Files.entries";
    HeySds directory_sds = hey_sds_from_cstr(argv[1]);
    HeyValue *directory = hey_llvm_string_value(directory_sds);
    hey_sds_release(directory_sds.data);
    HeyValue *entries = hey_fn_Files__entries(directory);
    check(entries->kind == HEY_ARRAY && hey_llvm_json_len_i64(entries) == 2, "sorted directory entries are boxed");
    result_text_is(hey_llvm_json_get_index_value(entries, 0), source_path);
    result_text_is(hey_llvm_json_get_index_value(entries, 1), ignored_path);
    hey_llvm_release_value_ptr(entries);
    HeyValue *sources = hey_fn_Files__hey_files(directory);
    check(sources->kind == HEY_ARRAY && hey_llvm_json_len_i64(sources) == 1, "source-file suffix filter");
    result_text_is(hey_llvm_json_get_index_value(sources, 0), source_path);
    hey_llvm_release_value_ptr(sources);
    text_is(directory, argv[1], strlen(argv[1])); hey_llvm_release_value_ptr(directory);
    HeySds source_sds = hey_sds_from_cstr(source_path);
    HeyValue *file_path = hey_llvm_string_value(source_sds);
    hey_sds_release(source_sds.data);
    HeyValue *chunk = hey_llvm_string_value(HEY_SDS_ARG("x"));
    result_text_is(hey_fn_Files__append_text(file_path, chunk), source_path);
    text_is(file_path, source_path, strlen(source_path)); text_is(chunk, "x", 1);
    hey_llvm_release_value_ptr(file_path); hey_llvm_release_value_ptr(chunk);
    FILE *file = fopen(source_path, "rb"); check(file != NULL, "read append effect");
    char contents[64]; size_t count = fread(contents, 1, sizeof(contents), file); fclose(file);
    check(count == (size_t)iteration + 1, "exact append effect length");
    for (size_t i = 0; i < count; ++i) check(contents[i] == 'x', "exact append effect bytes");


    HeyValue *request = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"method\":\"GET\",\"path\":\"/abi\",\"headers\":{},\"body\":\"\"}"));
    result_text_is(hey_fn_Web__path(request), "/abi");
    check(request->kind == HEY_JSON, "path export borrows request");
    HeyValue *path = hey_llvm_string_value(HEY_SDS_ARG("/abi"));
    HeyValue *callable = hey_llvm_callable_direct_value(HEY_SDS("independent_c_handler"), 1, handler);
    HeyValue *route = hey_fn_Web__get(path, callable);
    result_text_is(hey_llvm_json_get_key_value(route, HEY_SDS("method")), "GET");
    result_text_is(hey_llvm_json_get_key_value(route, HEY_SDS("path")), "/abi");
    HeyValue *registered = hey_llvm_json_get_key_value(route, HEY_SDS("handler"));
    check(registered->kind == HEY_CALLABLE && callable->kind == HEY_CALLABLE, "route preserves callable representation and borrows it");
    hey_llvm_release_value_ptr(registered);
    HeyValue *seed = hey_llvm_json_array_literal_seed_value(1);
    HeyValue *array = hey_llvm_json_push_value(seed, route);
    hey_llvm_release_value_ptr(seed);
    HeyValue *routes = hey_fn_Web__routes(array);
    check(routes->kind == HEY_ARRAY && hey_llvm_json_len_i64(routes) == 1, "routes returns boxed array");
    hey_llvm_release_value_ptr(routes);
    check(array->kind == HEY_ARRAY && hey_llvm_json_len_i64(array) == 1, "owned result retirement preserves caller alias");
    HeyValue *response = hey_llvm_web_dispatch_value(array, request);
    HeyValue *body = hey_llvm_json_get_key_value(response, HEY_SDS("body"));
    text_is(body, "a\0b", 3); hey_llvm_release_value_ptr(body);
    check(hey_llvm_json_get_key_value_i64(response, HEY_SDS("status")) == 200, "dispatch status literal");
    hey_llvm_release_value_ptr(response);
    check(callback_count == iteration + 1, "independent C callback runs exactly once");
    HeyValue *options = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"max_requests\":0,\"workers\":1,\"host\":\"127.0.0.1\",\"port\":0}"));
    HeyValue *served = hey_fn_Web__serve(array, options);
    HeyValue *ok = hey_llvm_json_get_key_value(served, HEY_SDS("ok"));
    check(ok->kind == HEY_BOOL && ok->as.bool_value, "zero-request serve returns success");
    hey_llvm_release_value_ptr(ok);
    HeyValue *service = hey_llvm_json_get_key_value(served, HEY_SDS("value"));
    result_text_is(hey_llvm_json_get_key_value(service, HEY_SDS("kind")), "web_service");
    HeyValue *dry = hey_llvm_json_get_key_value(service, HEY_SDS("dry_start"));
    check(dry->kind == HEY_BOOL && dry->as.bool_value, "documented no-bind dry-start boundary");
    hey_llvm_release_value_ptr(dry); hey_llvm_release_value_ptr(service); hey_llvm_release_value_ptr(served);
    check(options->kind == HEY_JSON && array->kind == HEY_ARRAY, "serve borrows both arguments");
    hey_llvm_release_value_ptr(options); hey_llvm_release_value_ptr(array); hey_llvm_release_value_ptr(route);
    hey_llvm_release_value_ptr(path); hey_llvm_release_value_ptr(callable); hey_llvm_release_value_ptr(request);
  }
  hey_runtime_shutdown();
  puts("archive_c_caller=PASS exports=16 iterations=32 callback=32 borrow_in=preserved owned_out=retired nul=preserved");
  return 0;
}
