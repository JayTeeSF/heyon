#include "worker_constructor_runtime.c"
#include <stdio.h>
#include <string.h>
extern JytValue *hey_fn_make_job(JytValue *, JytValue *);
extern JytValue *hey_fn_make_failed_job(JytValue *);
extern JytValue *hey_fn_make_ordered_job(JytValue *, JytValue *);
static void check(int condition, const char *message) {
  if (!condition) { fprintf(stderr, "native worker: %s\n", message); exit(91); }
}
static void stop_job(JytValue *job) {
  JytValue stopped = jyt_jobs_named_stop_builtin(jyt_value_clone(*job));
  jyt_value_release(stopped); jyt_llvm_release_value_ptr(job);
}
static void roundtrip(JytValue *job, JytValue payload) {
  JytValue *receipt = jyt_llvm_workers_enqueue_value(job, &payload);
  JytValue timeout = jyt_int(5000);
  JytValue *outcome = hey_llvm_jobs_named_result_value(job, receipt, &timeout);
  JytValue status = jyt_json_get_key_borrowed(outcome, "status");
  check(status.kind == JYT_STRING && !strcmp(jyt_string_value_data(&status), "completed"), "real callback did not complete");
  JytValue result = jyt_json_get_key_borrowed(outcome, "value");
  check(jyt_value_equal_borrowed(result, payload), "borrowed message/result alias changed");
  jyt_llvm_release_value_ptr(receipt); jyt_llvm_release_value_ptr(outcome);
  check(jyt_value_equal_borrowed(result, payload), "result retired before surviving alias");
  jyt_value_release(status); jyt_value_release(result); jyt_value_release(payload);
}
static void fault(JytValue *name, JytValue *count, int ordered, const char *message) {
  JytRuntimeRecovery recovery; JytFrameCleanup *frame = jyt_thread_errors.frames;
  volatile int returned = 0;
  jyt_runtime_error_silence_push(); jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    JytValue *result = ordered ? hey_fn_make_ordered_job(name, count) : hey_fn_make_job(name, count);
    jyt_llvm_release_value_ptr(result); returned = 1;
  }
  jyt_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  check(!returned && jyt_thread_errors.count == 1, "constructor requires one managed failure");
  check(strstr(jyt_runtime_last_error_message(), message) != NULL, "wrong constructor failure reason");
  check(jyt_thread_errors.frames == frame, "constructor left registered owners");
  jyt_runtime_error_silence_pop(); jyt_runtime_clear_error();
}
int main(void) {
  jyt_runtime_init();
  JytValue count = jyt_int(1);
  for (int i = 0; i < 4; ++i) {
    JytValue name = jyt_string(i % 2 ? "long counted native worker job name" : "short");
    JytValue *job = hey_fn_make_job(&name, &count);
    jyt_value_release(name);
    roundtrip(job, jyt_string_from_range("long payload\0suffix survives", 28));
    stop_job(job);
  }
JytValue duplicate_name = jyt_string("live duplicate long worker name exercises leased backing recovery");
JytValue *original_job = hey_fn_make_job(&duplicate_name, &count);
fault(&duplicate_name, &count, 0, "already defined");
roundtrip(original_job, jyt_string("original job remains usable after duplicate failure"));
stop_job(original_job); jyt_value_release(duplicate_name);
JytValue name = jyt_string("ordered"), bad = jyt_int(0);

  JytValue *job = hey_fn_make_ordered_job(&name, &count);
  roundtrip(job, jyt_int(7)); stop_job(job);
  fault(&name, &bad, 1, "option count must be at least 1");
  JytValue nul = jyt_string_from_range("bad\0name", 8);
  fault(&nul, &count, 1, "embedded NUL"); jyt_value_release(nul);
  JytValue wrong = jyt_bool(1); fault(&wrong, &count, 0, "name must be a non-empty string");
  uint64_t limbs[] = {0, 1}; JytValue huge = jyt_big_make(limbs, 2, 0);
  fault(&name, &huge, 0, "native integer range"); jyt_value_release(huge);
  job = hey_fn_make_failed_job(&name);
  JytValue message = jyt_string("managed worker failure"), timeout = jyt_int(5000);
  JytValue *receipt = jyt_llvm_workers_enqueue_value(job, &message);
  jyt_value_release(message);
  JytValue *outcome = hey_llvm_jobs_named_result_value(job, receipt, &timeout);
  JytValue status = jyt_json_get_key_borrowed(outcome, "status");
  check(status.kind == JYT_STRING && !strcmp(jyt_string_value_data(&status), "failed"), "worker failure did not become failed job result");
  jyt_value_release(status); jyt_llvm_release_value_ptr(outcome); jyt_llvm_release_value_ptr(receipt); stop_job(job);
  jyt_value_release(name); jyt_runtime_shutdown();
  puts("native worker constructor PASS"); return 0;
}
