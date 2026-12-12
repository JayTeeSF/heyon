#include "declared_return_runtime.c"
#include "declared_return_symbols.h"
extern long CALL_BOOL(JytValue *);
extern long CALL_OWNED_BOOL(JytValue *);
extern JytStr CALL_STRING(JytValue *);
extern JytStr CALL_OWNED(JytValue *);
extern JytStr CALL_ALIAS(JytValue *);
extern JytStr CALL_CHOOSE(JytValue *, long);
static int failed;
static void expect(int ok, const char *message) {
  if (!ok) { fprintf(stderr, "declared returns: %s\n", message); failed = 1; }
}
static void mismatch(JytValue *value, int which, const char *kind) {
  JytFrameCleanup *before = jyt_thread_errors.frames;
  volatile int continued = 0;
  JytRuntimeRecovery recovery;
  jyt_runtime_error_silence_push();
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    if (which == 0 || which == 4) {
      if (which == 0) (void)CALL_BOOL(value);
      else (void)CALL_OWNED_BOOL(value);
    }
    else {
      JytStr result = which == 1 ? CALL_STRING(value) : which == 2 ? CALL_OWNED(value) : CALL_ALIAS(value);
      jyt_str_release(&result);
    }
    continued = 1;
  }
  jyt_runtime_recovery_pop(&recovery, continued ? 0 : 1);
  expect(!continued && jyt_thread_errors.count == 1, "wrong payload continued or duplicated diagnostic");
  expect(strstr(jyt_runtime_last_error_message(), "return type mismatch") != NULL && strstr(jyt_runtime_last_error_message(), kind) != NULL, "wrong failure contract");
  expect(jyt_thread_errors.frames == before, "owned frame survived unwind");
  jyt_runtime_error_silence_pop();
  jyt_runtime_clear_error();
}
int main(void) {
  jyt_runtime_init();
  JytValue *yes = jyt_llvm_box_value(jyt_bool(1));
  JytValue *no = jyt_llvm_box_value(jyt_bool(0));
  JytValue *integer = jyt_llvm_int_value(7);
  JytValue *floating = jyt_llvm_box_value(jyt_float(2.5));
  JytValue *nothing = jyt_llvm_box_value(jyt_nil());
  const char bytes[] = "counted\0long String with retained backing";
  const size_t lengths[] = {0, 1, 12, 13, sizeof bytes - 1};
  for (size_t k = 0; k < sizeof lengths / sizeof lengths[0]; ++k) {
    JytValue *text = jyt_llvm_box_value(jyt_string_from_range(bytes, lengths[k]));
    size_t refs = lengths[k] > 12 ? jyt_sds_refs(jyt_str_data(&text->as.str)) : 0;
    unsigned long long live = return_backings_created - return_backings_retired;
    for (int i = 0; i < 200; ++i) {
      expect(CALL_BOOL(yes) == 1 && CALL_BOOL(no) == 0, "Bool is not exact payload");
      expect(CALL_OWNED_BOOL(yes) == 1 && CALL_OWNED_BOOL(no) == 0, "owned Bool result differs");
      JytStr strings[] = {CALL_STRING(text), CALL_OWNED(text), CALL_ALIAS(text), CALL_CHOOSE(text, 1)};
      for (size_t j = 0; j < sizeof strings / sizeof strings[0]; ++j) {
        expect(jyt_str_length(&strings[j]) == lengths[k] && memcmp(jyt_str_data(&strings[j]), bytes, lengths[k]) == 0, "counted String result differs");
        jyt_str_release(&strings[j]);
      }
      JytStr fallback = CALL_CHOOSE(integer, 0);
      expect(jyt_str_length(&fallback) == 15 && memcmp(jyt_str_data(&fallback), "static fallback", 15) == 0, "unexecuted mismatch was evaluated");
      jyt_str_release(&fallback);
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
      expect(lengths[k] <= 12 || jyt_sds_refs(jyt_str_data(&text->as.str)) == refs, "borrowed String reference credit changed");
      expect(text->kind == JYT_STRING && jyt_str_length(&text->as.str) == lengths[k] && memcmp(jyt_str_data(&text->as.str), bytes, lengths[k]) == 0, "borrowed input was consumed");
    }
    jyt_llvm_release_value_ptr(text);
  }
  jyt_llvm_release_value_ptr(yes); jyt_llvm_release_value_ptr(no);
  jyt_llvm_release_value_ptr(integer); jyt_llvm_release_value_ptr(floating); jyt_llvm_release_value_ptr(nothing);
  jyt_runtime_shutdown();
  expect(return_backings_created > 0 && return_backings_created == return_backings_retired, "String backing owner census disagrees");
  printf("declared returns %s backings=%llu retired=%llu live=%llu\n", failed ? "FAIL" : "PASS", return_backings_created, return_backings_retired, return_backings_created-return_backings_retired);
  return failed ? 91 : 0;
}
