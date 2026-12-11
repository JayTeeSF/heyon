#include "worker_constructor_runtime.c"
#include <stdio.h>
#include <string.h>
extern HeyValue *hey_fn_make_job(HeyValue *, HeyValue *);
extern HeyValue *hey_fn_make_failed_job(HeyValue *);
extern HeyValue *hey_fn_make_ordered_job(HeyValue *, HeyValue *);
static void check(int condition, const char *message) {
  if (!condition) { fprintf(stderr, "native worker: %s\n", message); exit(91); }
}
static void stop_job(HeyValue *job) {
  HeyValue stopped = hey_jobs_named_stop_builtin(hey_value_clone(*job));
  hey_value_release(stopped); hey_llvm_release_value_ptr(job);
}
static void roundtrip(HeyValue *job, HeyValue payload) {
  HeyValue *receipt = hey_llvm_workers_enqueue_value(job, &payload);
  HeyValue timeout = hey_int(5000);
  HeyValue *outcome = hey_llvm_jobs_named_result_value(job, receipt, &timeout);
  HeyValue status = hey_json_get_key_borrowed(outcome, "status");
  check(status.kind == HEY_STRING && !strcmp(hey_string_value_data(&status), "completed"), "real callback did not complete");
  HeyValue result = hey_json_get_key_borrowed(outcome, "value");
  check(hey_value_equal_borrowed(result, payload), "borrowed message/result alias changed");
  hey_llvm_release_value_ptr(receipt); hey_llvm_release_value_ptr(outcome);
  check(hey_value_equal_borrowed(result, payload), "result retired before surviving alias");
  hey_value_release(status); hey_value_release(result); hey_value_release(payload);
}
static void fault(HeyValue *name, HeyValue *count, int ordered, const char *message) {
  HeyRuntimeRecovery recovery; HeyFrameCleanup *frame = hey_thread_errors.frames;
  volatile int returned = 0;
  hey_runtime_error_silence_push(); hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    HeyValue *result = ordered ? hey_fn_make_ordered_job(name, count) : hey_fn_make_job(name, count);
    hey_llvm_release_value_ptr(result); returned = 1;
  }
  hey_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  check(!returned && hey_thread_errors.count == 1, "constructor requires one managed failure");
  check(strstr(hey_runtime_last_error_message(), message) != NULL, "wrong constructor failure reason");
  check(hey_thread_errors.frames == frame, "constructor left registered owners");
  hey_runtime_error_silence_pop(); hey_runtime_clear_error();
}
int main(void) {
  hey_runtime_init();
  HeyValue count = hey_int(1);
  for (int i = 0; i < 4; ++i) {
    HeyValue name = hey_string(i % 2 ? "long counted native worker job name" : "short");
    HeyValue *job = hey_fn_make_job(&name, &count);
    hey_value_release(name);
    roundtrip(job, hey_string_from_range("long payload\0suffix survives", 28));
    stop_job(job);
  }
HeyValue duplicate_name = hey_string("live duplicate long worker name exercises leased backing recovery");
HeyValue *original_job = hey_fn_make_job(&duplicate_name, &count);
fault(&duplicate_name, &count, 0, "already defined");
roundtrip(original_job, hey_string("original job remains usable after duplicate failure"));
stop_job(original_job); hey_value_release(duplicate_name);
HeyValue name = hey_string("ordered"), bad = hey_int(0);

  HeyValue *job = hey_fn_make_ordered_job(&name, &count);
  roundtrip(job, hey_int(7)); stop_job(job);
  fault(&name, &bad, 1, "option count must be at least 1");
  HeyValue nul = hey_string_from_range("bad\0name", 8);
  fault(&nul, &count, 1, "embedded NUL"); hey_value_release(nul);
  HeyValue wrong = hey_bool(1); fault(&wrong, &count, 0, "name must be a non-empty string");
  uint64_t limbs[] = {0, 1}; HeyValue huge = hey_big_make(limbs, 2, 0);
  fault(&name, &huge, 0, "native integer range"); hey_value_release(huge);
  job = hey_fn_make_failed_job(&name);
  HeyValue message = hey_string("managed worker failure"), timeout = hey_int(5000);
  HeyValue *receipt = hey_llvm_workers_enqueue_value(job, &message);
  hey_value_release(message);
  HeyValue *outcome = hey_llvm_jobs_named_result_value(job, receipt, &timeout);
  HeyValue status = hey_json_get_key_borrowed(outcome, "status");
  check(status.kind == HEY_STRING && !strcmp(hey_string_value_data(&status), "failed"), "worker failure did not become failed job result");
  hey_value_release(status); hey_llvm_release_value_ptr(outcome); hey_llvm_release_value_ptr(receipt); stop_job(job);
  hey_value_release(name); hey_runtime_shutdown();
  puts("native worker constructor PASS"); return 0;
}
