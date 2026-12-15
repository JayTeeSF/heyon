#include "hey_runtime.h"
#include "hey_str.h"
#include <string.h>
#include <stdio.h>
extern long long hey_append_probe_backings_live(void);
extern unsigned long long hey_append_probe_backings_created(void);
extern HeyValue *APPEND_BEFORE(HeyValue *, HeyValue *);
extern HeyValue *APPEND_AFTER(HeyValue *, HeyValue *);
extern HeyValue *APPEND_EFFECT(HeyValue *, HeyValue *);
extern HeyValue *APPEND_TERMINAL(HeyValue *, HeyValue *);
extern HeyValue *APPEND_INDEX(HeyValue *, HeyValue *);
static HeyValue *indexed_input, *input, *piece;
static int same(HeyValue *value, const char *bytes, size_t n) {
  size_t length = 0; const char *data = hey_host_string_view(value, &length);
  return data && length == n && !memcmp(data, bytes, n);
}
/* point 0/1 fail inside the program's own `replacement` callee (HEY_APPEND_INJECT_FAILURE=1, a source-level
 * fault); its message is unique to that callee, so the message proves the callee was entered, and a
 * failure unwinds, so it is entered exactly once. */
static int point, continued;
static int64_t exercise(void) {
  HeyValue *result = point==0 ? APPEND_BEFORE(input,piece) : point==1 ? APPEND_AFTER(input,piece) : point==2 ? APPEND_TERMINAL(input,piece) : APPEND_INDEX(indexed_input,piece);
  continued++;
  hey_llvm_release_value_ptr(result);
  return 0;
}
static int64_t effects(void) {
  HeyValue *value = APPEND_EFFECT(input, piece);
  int bad = !same(value, "leftrhs", 7);
  hey_llvm_release_value_ptr(value);
  return bad ? 10 : 0;
}
int main(void) {
  hey_runtime_init();
  hey_runtime_error_silence_push();
  const size_t sizes[] = {0, 1, 12, 13, 97};
  for (int repeat = 0; repeat < 100; repeat++) for (int k = 0; k < 5; k++) for (point = 0; point < 4; point++) {
    long long initial_live = hey_append_probe_backings_live();
    char a[97], b[97];
    size_t n = sizes[k];
    for (size_t i = 0; i < 97; i++) { a[i] = (char)(i % 31); b[i] = (char)(i + 2); }
    input = hey_llvm_string_range_value(a, n);
    piece = hey_llvm_string_range_value(b, n);
    indexed_input = point==3 ? hey_llvm_string_range_value(a,n) : NULL;
    continued = 0;
    int64_t status = hey_runtime_run_entry(exercise);
    /* Read the finished unit's thread-local count. No compiled entry runs in
     * probe mode; the global unrecovered-error counter excludes this jump. */
    int error_count=hey_runtime_error_probe_begin();
    int count_changed=hey_runtime_error_probe_end(error_count);
    int kind=point<3?HEY_FAILURE_USER:HEY_FAILURE_NATIVE;
    const char *message=point<2?"append injected failure":point==2?"String policy terminal failure":"a String has no position index; loop with `for ch in s`, or index the bytes with `bytes(s)[i]`";
    if (status != 70 || continued || hey_runtime_last_failure_kind() != kind || error_count!=1 || count_changed || strcmp(hey_runtime_last_error_message(),message)) {
      fprintf(stderr,"failure point=%d size=%zu status=%lld continued=%d kind=%d count=%d message=%s\n",point,n,(long long)status,continued,hey_runtime_last_failure_kind(),error_count,hey_runtime_last_error_message());
      return 3;
    }


    if (!same(input, a, n) || !same(piece, b, n)) return 4;
    if (n > 12 && (hey_sds_refs(hey_string_value_data(input)) != 1 || hey_sds_refs(hey_string_value_data(piece)) != 1)) return 5;
    hey_llvm_release_value_ptr(indexed_input); indexed_input=NULL;
    hey_llvm_release_value_ptr(input); hey_llvm_release_value_ptr(piece); hey_runtime_clear_error();
#ifdef APPEND_TRACK_SDS
    if (hey_append_probe_backings_live() != initial_live) {
      fprintf(stderr,"SDS backing leak: before=%lld after=%lld point=%d\n",initial_live,hey_append_probe_backings_live(),point);return 11;
    }
#endif
  }
#ifdef APPEND_TRACK_SDS
  if (!hey_append_probe_backings_created()) return 12;
#endif
  hey_runtime_error_silence_pop();
  input = hey_llvm_string_range_value("left", 4); piece = hey_llvm_string_range_value("rhs", 3);
  int64_t status = hey_runtime_run_entry(effects);
  hey_llvm_release_value_ptr(input); hey_llvm_release_value_ptr(piece);
  fprintf(stderr,"APPEND_SDS live=%lld created=%llu\n",hey_append_probe_backings_live(),hey_append_probe_backings_created());
  hey_runtime_shutdown();
  return (int)status;
}
