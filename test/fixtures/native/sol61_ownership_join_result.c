#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern JytValue *sol61_join_boxed_borrowed(JytValue *, JytValue *, JytValue *, JytValue *);
extern JytValue *sol61_join_boxed_owned_child(JytValue *, JytValue *, JytValue *, JytValue *);
typedef struct {
  size_t allocations, frees, live, live_bytes;
  size_t malloc_calls, calloc_calls, realloc_calls;
  unsigned error;
} LedgerStats;
extern size_t hey_callback_test_pool_drain(void);
extern void hey_callback_ledger_begin(void);
extern LedgerStats hey_callback_ledger_end(void);

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  const int builtin = !strcmp(argv[1], "builtin");
  JytValue *(*run)(JytValue *, JytValue *, JytValue *, JytValue *) = NULL;
  if (!strcmp(argv[1], "sol61_join_boxed_borrowed")) run = sol61_join_boxed_borrowed;
  if (!strcmp(argv[1], "sol61_join_boxed_owned_child")) run = sol61_join_boxed_owned_child;
  if (!builtin && !run) return 2;
  char source[129]; memset(source, 'x', sizeof(source)-1); source[128] = 0;
  jyt_runtime_init();
  JytValue element = jyt_string(source);
  JytValue items = jyt_json_array_new_values(1, &element); /* takes element */
  JytValue *separator = hey_llvm_string_value(HEY_SDS_ARG("-"));
  JytSds value_sds = jyt_sds_from_cstr(source);
  JytValue *value = hey_llvm_string_value(value_sds);
  jyt_sds_release(value_sds.data);
  JytValue *needle = hey_llvm_string_value(HEY_SDS_ARG("needle-not-present"));
  for (long i = -8; i < 64; ++i) {
    if (i == 0) {
      /* Return real warmup cells before the operation ledger owns allocations. */
      hey_callback_test_pool_drain();
      hey_callback_ledger_begin();
    }
    if (builtin) {
      JytValue answer = hey_join_builtin(jyt_value_clone(items), jyt_value_clone(*separator));
      if (answer.kind != JYT_STRING || strcmp(answer.as.string_value, source)) return 2;
      jyt_value_release(answer);
    } else {
      JytValue *answer = run(&items, separator, value, needle);
      if (!answer || answer->kind != JYT_STRING || strcmp(answer->as.string_value, source)) return 2;
      jyt_llvm_release_value_ptr(answer);
    }
  }
  /* Cached cells are still actual allocator owners until this real drain. */
  hey_callback_test_pool_drain();
  LedgerStats measured = hey_callback_ledger_end();
  /* Caller collection/strings are borrowed by the operation. Check them after
   * every returned owner has retired; this control also rejects double drops. */
  JytValue after = hey_join_builtin(jyt_value_clone(items), jyt_value_clone(*separator));
  if (after.kind != JYT_STRING || strcmp(after.as.string_value, source) ||
      strcmp(separator->as.string_value, "-") || strcmp(value->as.string_value, source) ||
      strcmp(needle->as.string_value, "needle-not-present")) return 2;
  jyt_value_release(after);
  jyt_value_release(items);
  jyt_llvm_release_value_ptr(separator);
  jyt_llvm_release_value_ptr(value);
  jyt_llvm_release_value_ptr(needle);
  jyt_runtime_shutdown();
  printf("sol61_join_result cell=%s iterations=64 allocations=%zu frees=%zu live=%zu live_bytes=%zu error=%u caller_inputs=preserved returned_owners=retired\n",
         argv[1], measured.allocations, measured.frees, measured.live, measured.live_bytes, measured.error);
  if (measured.error || !measured.allocations) return 2;
  if (measured.live || measured.live_bytes || measured.allocations != measured.frees) {
    fprintf(stderr, "RED: %s retains %zu allocations/%zu bytes after boxed result retirement\n", argv[1], measured.live, measured.live_bytes);
    return 1;
  }
  return 0;
}
