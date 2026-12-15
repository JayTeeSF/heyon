#include "../../../runtime/hey_runtime_bundle.c"
#ifdef HEY_RUNTIME_NO_OPENSSL
#error "Explicit host OpenSSL headers required"
#endif
#include "native_type_symbol.h"
/* The export's typed ABI returns its String boxed (result_kind boxed, semantic String). */
extern HeyValue *CALL_TYPE(HeyValue *);
static int failed;
static void check_type(HeyValue *value, const char *expected) {
  HeyFrameCleanup *before = hey_thread_errors.frames;
  HeyValue *boxed = CALL_TYPE(value);
  if (!boxed || boxed->kind != HEY_STRING) { failed = 1; if (boxed) hey_llvm_release_value_ptr(boxed); return; }
  HeyStr *result = &boxed->as.str;
  size_t length = strlen(expected);
  if (hey_str_length(result) != length || memcmp(hey_str_data(result), expected, length) != 0)
    failed = 1;
  if (length > HEY_STR_INLINE_MAX && (hey_str_class(result) != HEY_STR_OWNED || hey_sds_refs(hey_str_data(result)) != 1))
    failed = 1;
  if (hey_thread_errors.frames != before) failed = 1;
  hey_llvm_release_value_ptr(boxed);
}
int main(void) {
  hey_runtime_init();
  const char bytes[] = "long\0counted input String";
  HeyValue *text = hey_llvm_box_value(hey_string_from_range(bytes, sizeof bytes - 1));
  size_t references = hey_sds_refs(hey_str_data(&text->as.str));
  HeyValue integer = hey_int(7), boolean = hey_bool(1), absent = hey_nil();
  /* Only the tag is read. No fake actor payload is created or freed. */
  HeyValue actor_definition = hey_nil();
  actor_definition.kind = HEY_ACTOR_DEFINITION;
  for (int i = 0; i < 1000; ++i) {
    check_type(text, "string");
    check_type(&integer, "integer");
    check_type(&boolean, "boolean");
    check_type(&absent, "nil");
    check_type(&actor_definition, "actor_definition");
    if (hey_sds_refs(hey_str_data(&text->as.str)) != references) failed = 1;
  }
  hey_llvm_release_value_ptr(text);
  hey_runtime_shutdown();
  puts(failed ? "native type result FAIL" : "native type result PASS");
  return failed ? 91 : 0;
}
