#include "../../../runtime/jyt_runtime_bundle.c"
#ifdef JYT_RUNTIME_NO_OPENSSL
#error "Explicit host OpenSSL headers required"
#endif
#include "native_type_symbol.h"
/* The export's typed ABI returns its String boxed (result_kind boxed, semantic String). */
extern JytValue *CALL_TYPE(JytValue *);
static int failed;
static void check_type(JytValue *value, const char *expected) {
  JytFrameCleanup *before = jyt_thread_errors.frames;
  JytValue *boxed = CALL_TYPE(value);
  if (!boxed || boxed->kind != JYT_STRING) { failed = 1; if (boxed) jyt_llvm_release_value_ptr(boxed); return; }
  JytStr *result = &boxed->as.str;
  size_t length = strlen(expected);
  if (jyt_str_length(result) != length || memcmp(jyt_str_data(result), expected, length) != 0)
    failed = 1;
  if (length > JYT_STR_INLINE_MAX && (jyt_str_class(result) != JYT_STR_OWNED || jyt_sds_refs(jyt_str_data(result)) != 1))
    failed = 1;
  if (jyt_thread_errors.frames != before) failed = 1;
  jyt_llvm_release_value_ptr(boxed);
}
int main(void) {
  jyt_runtime_init();
  const char bytes[] = "long\0counted input String";
  JytValue *text = jyt_llvm_box_value(jyt_string_from_range(bytes, sizeof bytes - 1));
  size_t references = jyt_sds_refs(jyt_str_data(&text->as.str));
  JytValue integer = jyt_int(7), boolean = jyt_bool(1), absent = jyt_nil();
  /* Only the tag is read. No fake actor payload is created or freed. */
  JytValue actor_definition = jyt_nil();
  actor_definition.kind = JYT_ACTOR_DEFINITION;
  for (int i = 0; i < 1000; ++i) {
    check_type(text, "string");
    check_type(&integer, "integer");
    check_type(&boolean, "boolean");
    check_type(&absent, "nil");
    check_type(&actor_definition, "actor_definition");
    if (jyt_sds_refs(jyt_str_data(&text->as.str)) != references) failed = 1;
  }
  jyt_llvm_release_value_ptr(text);
  jyt_runtime_shutdown();
  puts(failed ? "native type result FAIL" : "native type result PASS");
  return failed ? 91 : 0;
}
