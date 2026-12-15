#include "declared_return_runtime.c"
#include "declared_return_symbols.h"
extern long CALL_BOOL(HeyValue *);
extern long CALL_OWNED_BOOL(HeyValue *);
extern HeyStr CALL_STRING(HeyValue *);
extern HeyStr CALL_OWNED(HeyValue *);
extern HeyStr CALL_ALIAS(HeyValue *);
extern HeyStr CALL_CHOOSE(HeyValue *, long);
static int failed;
static void expect(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "declared returns: %s\n", message); failed = 1; }
}
static void mismatch(HeyValue *value, int which, const char *kind) {
  HeyFrameCleanup *before = hey_thread_errors.frames;
  volatile int continued = 0;
  HeyRuntimeRecovery recovery;
  hey_runtime_error_silence_push();
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    if (which == 0 || which == 4) {
      if (which == 0) (void)CALL_BOOL(value);
      else (void)CALL_OWNED_BOOL(value);
    }
    else {
      HeyStr result = which == 1 ? CALL_STRING(value) : which == 2 ? CALL_OWNED(value) : CALL_ALIAS(value);
      hey_str_release(&result);
    }
    continued = 1;
  }
  hey_runtime_recovery_pop(&recovery, continued ? 0 : 1);
  expect(!continued && hey_thread_errors.count == 1, "wrong payload continued or duplicated diagnostic");
  expect(strstr(hey_runtime_last_error_message(), "return type mismatch") != NULL && strstr(hey_runtime_last_error_message(), kind) != NULL, "wrong failure contract");
  expect(hey_thread_errors.frames == before, "owned frame survived unwind");
  hey_runtime_error_silence_pop();
  hey_runtime_clear_error();
}
int main(void) {
  hey_runtime_init();
  HeyValue *yes = hey_llvm_box_value(hey_bool(1));
  HeyValue *no = hey_llvm_box_value(hey_bool(0));
  HeyValue *integer = hey_llvm_int_value(7);
  HeyValue *floating = hey_llvm_box_value(hey_float(2.5));
  HeyValue *nothing = hey_llvm_box_value(hey_nil());
  const char bytes[] = "counted\0long String with retained backing";
  const size_t lengths[] = {0, 1, 12, 13, sizeof bytes - 1};
  for (size_t k = 0; k < sizeof lengths / sizeof lengths[0]; ++k) {
    HeyValue *text = hey_llvm_box_value(hey_string_from_range(bytes, lengths[k]));
    size_t refs = lengths[k] > 12 ? hey_sds_refs(hey_str_data(&text->as.str)) : 0;
    unsigned long long live = return_backings_created - return_backings_retired;
    for (int i = 0; i < 200; ++i) {
      expect(CALL_BOOL(yes) == 1 && CALL_BOOL(no) == 0, "Bool is not exact payload");
      expect(CALL_OWNED_BOOL(yes) == 1 && CALL_OWNED_BOOL(no) == 0, "owned Bool result differs");
      HeyStr strings[] = {CALL_STRING(text), CALL_OWNED(text), CALL_ALIAS(text), CALL_CHOOSE(text, 1)};
      for (size_t j = 0; j < sizeof strings / sizeof strings[0]; ++j) {
        expect(hey_str_length(&strings[j]) == lengths[k] && memcmp(hey_str_data(&strings[j]), bytes, lengths[k]) == 0, "counted String result differs");
        hey_str_release(&strings[j]);
      }
      HeyStr fallback = CALL_CHOOSE(integer, 0);
      expect(hey_str_length(&fallback) == 15 && memcmp(hey_str_data(&fallback), "static fallback", 15) == 0, "unexecuted mismatch was evaluated");
      hey_str_release(&fallback);
      mismatch(text, 0, "Bool");
      mismatch(integer, 0, "Bool");
      mismatch(nothing, 0, "Bool");
      mismatch(floating, 0, "Bool");
      mismatch(text, 4, "Bool");
      mismatch(integer, 4, "Bool");
      mismatch(nothing, 4, "Bool");
      mismatch(floating, 4, "Bool");
      mismatch(yes, 1, "String");
      mismatch(integer, 2, "String");
      mismatch(nothing, 3, "String");
      mismatch(floating, 1, "String");
      expect(return_backings_created - return_backings_retired == live, "temporary String owner leaked");
      expect(lengths[k] <= 12 || hey_sds_refs(hey_str_data(&text->as.str)) == refs, "borrowed String reference credit changed");
      expect(text->kind == HEY_STRING && hey_str_length(&text->as.str) == lengths[k] && memcmp(hey_str_data(&text->as.str), bytes, lengths[k]) == 0, "borrowed input was consumed");
    }
    hey_llvm_release_value_ptr(text);
  }
  hey_llvm_release_value_ptr(yes); hey_llvm_release_value_ptr(no);
  hey_llvm_release_value_ptr(integer); hey_llvm_release_value_ptr(floating); hey_llvm_release_value_ptr(nothing);
  hey_runtime_shutdown();
  expect(return_backings_created > 0 && return_backings_created == return_backings_retired, "String backing owner census disagrees");
  printf("declared returns %s backings=%llu retired=%llu live=%llu\n", failed ? "FAIL" : "PASS", return_backings_created, return_backings_retired, return_backings_created-return_backings_retired);
  return failed ? 91 : 0;
}
