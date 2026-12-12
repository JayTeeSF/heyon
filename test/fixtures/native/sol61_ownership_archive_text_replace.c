#include "jyt_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The actual archived export takes three borrowed boxed values and returns
 * an owned boxed value. This probe does not emit substitute compiler code. */
extern JytValue *hey_fn_Text__replace(JytValue *, JytValue *, JytValue *);

/* Reuse the independently qualified fixed-storage Darwin allocation ledger.
 * Its scope excludes caller-owned setup and teardown; every allocation born
 * inside one replace operation must retire when the returned owner retires. */
typedef struct {
  size_t allocations, frees, live, live_bytes;
  size_t malloc_calls, calloc_calls, realloc_calls;
  unsigned error;
} LedgerStats;
extern size_t hey_callback_test_pool_drain(void);
extern void hey_callback_ledger_begin(void);
extern LedgerStats hey_callback_ledger_end(void);

int main(int argc, char **argv) {
  if ((argc != 3 && argc != 4) || (strcmp(argv[1], "archive") && strcmp(argv[1], "builtin"))) return 2;
  const char *scenario = argc == 4 ? argv[3] : "absent";
  const int empty = !strcmp(scenario, "empty");
  const int matched = !strcmp(scenario, "matched");
  const int aliased = !strcmp(scenario, "aliased");
  if (strcmp(scenario, "absent") && !empty && !matched && !aliased) return 2;
  char *end;
  const size_t bytes = strtoul(argv[2], &end, 10);
  if (*end || (bytes != 128 && bytes != 4096)) return 2;
  const long iterations = 64;
  char *source = malloc(bytes + 1);
  char *expected = malloc(bytes + 1);
  if (!source || !expected) return 2;
  memset(source, 'x', bytes); source[bytes] = 0;
  if (matched) source[bytes / 2] = 'y';
  memcpy(expected, source, bytes + 1);
  if (matched) expected[bytes / 2] = 'z';
  JytSds needle_text = empty ? HEY_SDS_ARG("") : matched ? HEY_SDS_ARG("y") : HEY_SDS_ARG("needle-not-present");
  JytSds replacement_text = matched ? HEY_SDS_ARG("z") : HEY_SDS_ARG("replacement");
  jyt_runtime_init();
  JytSds value_sds = jyt_sds_from_cstr(source);
  JytValue *value = hey_llvm_string_value(value_sds);
  jyt_sds_release(value_sds.data);
  JytValue *needle = aliased ? value : hey_llvm_string_value(needle_text);
  JytValue *replacement = aliased ? value : hey_llvm_string_value(replacement_text);
  /* Warm the exact lane before recording to keep unrelated lazy runtime
   * initialization out of the operation's owner inventory. */
  for (long i = -16; i < iterations; ++i) {
    if (i == 0) {
      /* Return real warmup cells before the operation ledger owns allocations. */
      hey_callback_test_pool_drain();
      hey_callback_ledger_begin();
    }
    if (!strcmp(argv[1], "archive")) {
      JytValue *answer = hey_fn_Text__replace(value, needle, replacement);
      if (!answer || answer->kind != JYT_STRING || strcmp(answer->as.string_value, expected)) return 2;
      jyt_llvm_release_value_ptr(answer);
    } else {
      JytValue answer = hey_text_replace_builtin(jyt_value_clone(*value),
                                                jyt_value_clone(*needle),
                                                jyt_value_clone(*replacement));
      if (answer.kind != JYT_STRING || strcmp(answer.as.string_value, expected)) return 2;
      jyt_value_release(answer);
    }
  }
  /* Cached cells are still actual allocator owners until this real drain. */
  hey_callback_test_pool_drain();
  LedgerStats measured = hey_callback_ledger_end();
  if (value->kind != JYT_STRING || strcmp(value->as.string_value, source) ||
      strcmp(needle->as.string_value, aliased ? source : needle_text.data) ||
      strcmp(replacement->as.string_value, aliased ? source : replacement_text.data)) return 2;
  if (!aliased) jyt_llvm_release_value_ptr(needle);
  if (!aliased) jyt_llvm_release_value_ptr(replacement);
  jyt_llvm_release_value_ptr(value);
  free(source);
  free(expected);
  jyt_runtime_shutdown();
  printf("sol61_archive_text_replace lane=%s scenario=%s iterations=%ld payload=%zu allocations=%zu frees=%zu live=%zu live_bytes=%zu error=%u caller_inputs=preserved returned_owners=retired\n",
         argv[1], scenario, iterations, bytes, measured.allocations, measured.frees,
         measured.live, measured.live_bytes, measured.error);
  /* The empty-needle builtin can transfer its already cloned String without
   * allocating. Other cells qualify positive allocation observations. */
  if (measured.error || (!empty && !measured.allocations)) {
    fputs("INVALID: allocation ledger error or absent observations\n", stderr);
    return 2;
  }
  if (measured.live || measured.live_bytes || measured.allocations != measured.frees) {
    fprintf(stderr, "RED: actual %s Text.replace retains %zu allocations/%zu bytes after result retirement\n",
            argv[1], measured.live, measured.live_bytes);
    return 1;
  }
  return 0;
}
