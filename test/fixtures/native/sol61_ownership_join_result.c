#include "hey_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern HeyValue *sol61_join_boxed_borrowed(HeyValue *, HeyValue *, HeyValue *, HeyValue *);
extern HeyValue *sol61_join_boxed_owned_child(HeyValue *, HeyValue *, HeyValue *, HeyValue *);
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
  HeyValue *(*run)(HeyValue *, HeyValue *, HeyValue *, HeyValue *) = NULL;
  if (!strcmp(argv[1], "sol61_join_boxed_borrowed")) run = sol61_join_boxed_borrowed;
  if (!strcmp(argv[1], "sol61_join_boxed_owned_child")) run = sol61_join_boxed_owned_child;
  if (!builtin && !run) return 2;
  char source[129]; memset(source, 'x', sizeof(source)-1); source[128] = 0;
  hey_runtime_init();
  HeyValue element = hey_string(source);
  HeyValue items = hey_json_array_new_values(1, &element); /* takes element */
  HeyValue *separator = hey_llvm_string_value(HEY_SDS_ARG("-"));
  HeySds value_sds = hey_sds_from_cstr(source);
  HeyValue *value = hey_llvm_string_value(value_sds);
  hey_sds_release(value_sds.data);
  HeyValue *needle = hey_llvm_string_value(HEY_SDS_ARG("needle-not-present"));
  for (long i = -8; i < 64; ++i) {
    if (i == 0) {
      /* Return real warmup cells before the operation ledger owns allocations. */
      hey_callback_test_pool_drain();
      hey_callback_ledger_begin();
    }
    if (builtin) {
      HeyValue answer = hey_join_builtin(hey_value_clone(items), hey_value_clone(*separator));
      if (answer.kind != HEY_STRING || strcmp(answer.as.string_value, source)) return 2;
      hey_value_release(answer);
    } else {
      HeyValue *answer = run(&items, separator, value, needle);
      if (!answer || answer->kind != HEY_STRING || strcmp(answer->as.string_value, source)) return 2;
      hey_llvm_release_value_ptr(answer);
    }
  }
  /* Cached cells are still actual allocator owners until this real drain. */
  hey_callback_test_pool_drain();
  LedgerStats measured = hey_callback_ledger_end();
  /* Caller collection/strings are borrowed by the operation. Check them after
   * every returned owner has retired; this control also rejects double drops. */
  HeyValue after = hey_join_builtin(hey_value_clone(items), hey_value_clone(*separator));
  if (after.kind != HEY_STRING || strcmp(after.as.string_value, source) ||
      strcmp(separator->as.string_value, "-") || strcmp(value->as.string_value, source) ||
      strcmp(needle->as.string_value, "needle-not-present")) return 2;
  hey_value_release(after);
  hey_value_release(items);
  hey_llvm_release_value_ptr(separator);
  hey_llvm_release_value_ptr(value);
  hey_llvm_release_value_ptr(needle);
  hey_runtime_shutdown();
  printf("sol61_join_result cell=%s iterations=64 allocations=%zu frees=%zu live=%zu live_bytes=%zu error=%u caller_inputs=preserved returned_owners=retired\n",
         argv[1], measured.allocations, measured.frees, measured.live, measured.live_bytes, measured.error);
  if (measured.error || !measured.allocations) return 2;
  if (measured.live || measured.live_bytes || measured.allocations != measured.frees) {
    fprintf(stderr, "RED: %s retains %zu allocations/%zu bytes after boxed result retirement\n", argv[1], measured.live, measured.live_bytes);
    return 1;
  }
  return 0;
}
