#include "../../../runtime/hey_runtime_bundle.c"
#ifdef HEY_RUNTIME_NO_OPENSSL
#error "Explicit host OpenSSL headers required"
#endif
#include "runtime_call_symbols.h"
extern HeyValue *CALL_LENGTH(HeyValue *);
extern long CALL_PREFIX(HeyValue *, HeyValue *);
extern HeyValue *CALL_LITERAL(void);
extern HeyValue *CALL_HEAP(void);
extern HeyValue *CALL_FAILURE(HeyValue *, HeyValue *);
extern long CALL_ORDER(HeyValue *, HeyValue *);
static int failed;
static void expect(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "runtime calls: %s\n", message); failed = 1; }
}
/* Public source Int results use the canonical owned box. The native len
 * runtime primitive remains i64; the compiled function performs that adapter. */
static long integer_result(HeyValue *result) {
  expect(result && hey_int_is_canonical(*result), "source result is not canonical Int");
  expect(result && result->kind == HEY_INT, "bounded length result changed value domain");
  long answer = result && result->kind == HEY_INT ? result->as.int_value : -1;
  hey_llvm_release_value_ptr(result);
  return answer;
}
int main(void) {
  hey_runtime_init();
  const char bytes[] = "prefix\0long counted argument";
  HeyValue *text = hey_llvm_box_value(hey_string_from_range(bytes, sizeof bytes - 1));
  HeyValue *prefix = hey_llvm_box_value(hey_string("prefix"));
  HeyValue *invalid = hey_llvm_int_value(42);
  size_t refs = hey_sds_refs(hey_str_data(&text->as.str));
  expect(CALL_ORDER(text, prefix) == 1, "once/source-order result differs");
  for (int i = 0; i < 1000; ++i) {
    expect(integer_result(CALL_LENGTH(text)) == (long)(sizeof bytes - 1), "counted borrowed length differs");
    expect(CALL_PREFIX(text, prefix) == 1, "borrowed prefix differs");
    expect(integer_result(CALL_LITERAL()) == 15, "decoded NUL literal length differs");
    expect(integer_result(CALL_HEAP()) == 58, "owned heap argument length differs");
    expect(hey_sds_refs(hey_str_data(&text->as.str)) == refs, "borrowed reference credit changed");
    HeyFrameCleanup *before = hey_thread_errors.frames;
    volatile int continued = 0;
    HeyRuntimeRecovery recovery;
    hey_runtime_error_silence_push();
    hey_runtime_recovery_push(&recovery);
    if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
      hey_llvm_release_value_ptr(CALL_FAILURE(text, invalid));
      continued = 1;
    }
    hey_runtime_recovery_pop(&recovery, continued ? 0 : 1);
    expect(!continued && hey_thread_errors.count == 1, "runtime failure continued or duplicated");
    expect(strstr(hey_runtime_last_error_message(), "len expects") != NULL, "runtime failure reason changed");
    expect(hey_sds_refs(hey_str_data(&text->as.str)) == refs, "failure changed borrowed reference credit");
    expect(hey_thread_errors.frames == before, "compiled owner frame survived unwind");
    hey_runtime_error_silence_pop();
    hey_runtime_clear_error();
  }
  hey_llvm_release_value_ptr(text);
  hey_llvm_release_value_ptr(prefix);
  hey_llvm_release_value_ptr(invalid);
  hey_runtime_shutdown();
  puts(failed ? "runtime calls native FAIL" : "runtime calls native PASS");
  return failed ? 91 : 0;
}
