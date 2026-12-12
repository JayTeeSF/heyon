#include "../../../runtime/jyt_runtime_bundle.c"
#ifdef JYT_RUNTIME_NO_OPENSSL
#error "Explicit host OpenSSL headers required"
#endif
#include "runtime_call_symbols.h"
extern JytValue *CALL_LENGTH(JytValue *);
extern long CALL_PREFIX(JytValue *, JytValue *);
extern JytValue *CALL_LITERAL(void);
extern JytValue *CALL_HEAP(void);
extern JytValue *CALL_FAILURE(JytValue *, JytValue *);
extern long CALL_ORDER(JytValue *, JytValue *);
static int failed;
static void expect(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "runtime calls: %s\n", message); failed = 1; }
}
/* Public source Int results use the canonical owned box. The native len
 * runtime primitive remains i64; the compiled function performs that adapter. */
static long integer_result(JytValue *result) {
  expect(result && jyt_int_is_canonical(*result), "source result is not canonical Int");
  expect(result && result->kind == JYT_INT, "bounded length result changed value domain");
  long answer = result && result->kind == JYT_INT ? result->as.int_value : -1;
  jyt_llvm_release_value_ptr(result);
  return answer;
}
int main(void) {
  jyt_runtime_init();
  const char bytes[] = "prefix\0long counted argument";
  JytValue *text = jyt_llvm_box_value(jyt_string_from_range(bytes, sizeof bytes - 1));
  JytValue *prefix = jyt_llvm_box_value(jyt_string("prefix"));
  JytValue *invalid = jyt_llvm_int_value(42);
  size_t refs = jyt_sds_refs(jyt_str_data(&text->as.str));
  expect(CALL_ORDER(text, prefix) == 1, "once/source-order result differs");
  for (int i = 0; i < 1000; ++i) {
    expect(integer_result(CALL_LENGTH(text)) == (long)(sizeof bytes - 1), "counted borrowed length differs");
    expect(CALL_PREFIX(text, prefix) == 1, "borrowed prefix differs");
    expect(integer_result(CALL_LITERAL()) == 15, "decoded NUL literal length differs");
    expect(integer_result(CALL_HEAP()) == 58, "owned heap argument length differs");
    expect(jyt_sds_refs(jyt_str_data(&text->as.str)) == refs, "borrowed reference credit changed");
    JytFrameCleanup *before = jyt_thread_errors.frames;
    volatile int continued = 0;
    JytRuntimeRecovery recovery;
    jyt_runtime_error_silence_push();
    jyt_runtime_recovery_push(&recovery);
    if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
      jyt_llvm_release_value_ptr(CALL_FAILURE(text, invalid));
      continued = 1;
    }
    jyt_runtime_recovery_pop(&recovery, continued ? 0 : 1);
    expect(!continued && jyt_thread_errors.count == 1, "runtime failure continued or duplicated");
    expect(strstr(jyt_runtime_last_error_message(), "len expects") != NULL, "runtime failure reason changed");
    expect(jyt_sds_refs(jyt_str_data(&text->as.str)) == refs, "failure changed borrowed reference credit");
    expect(jyt_thread_errors.frames == before, "compiled owner frame survived unwind");
    jyt_runtime_error_silence_pop();
    jyt_runtime_clear_error();
  }
  jyt_llvm_release_value_ptr(text);
  jyt_llvm_release_value_ptr(prefix);
  jyt_llvm_release_value_ptr(invalid);
  jyt_runtime_shutdown();
  puts(failed ? "runtime calls native FAIL" : "runtime calls native PASS");
  return failed ? 91 : 0;
}
