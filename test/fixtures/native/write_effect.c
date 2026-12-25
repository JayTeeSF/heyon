#include "write_effect_runtime.c"
#include "write_effect_symbols.h"
#include <stdio.h>
#include <string.h>

extern HeyValue *WRITE_ONE(HeyValue *);
extern HeyValue *WRITE_TWO(HeyValue *, HeyValue *);
extern HeyValue *WRITE_THREE(HeyValue *, HeyValue *, HeyValue *);
extern HeyValue *WRITE_FAIL_SECOND(HeyValue *);
extern HeyValue *WRITE_FAIL_THIRD(HeyValue *, HeyValue *);

static void require_write(int condition, const char *message) {
  if (!condition) { fprintf(stderr, "write effect: %s\n", message); exit(91); }
}

static void file_bytes(const char *path, const char *expected, size_t length) {
  FILE *file = fopen(path, "rb");
  require_write(file != NULL, "output absent");
  char buffer[64];
  size_t got = fread(buffer, 1, sizeof(buffer), file);
  fclose(file);
  require_write(got == length && !memcmp(buffer, expected, length), "counted bytes or write mode changed");
}

static void nul_mode(HeyValue *target, HeyValue *payload) {
  const char bytes[] = "a\0mode-must-not-truncate";
  HeyValue mode = hey_string_from_range(bytes, sizeof(bytes) - 1);
  HeyRuntimeRecovery recovery;
  HeyFrameCleanup *before = hey_thread_errors.frames;
  size_t refs = atomic_load(&hey_str_sds_header_of(hey_string_value_data(&mode))->refs);
  volatile int returned = 0;
  hey_runtime_error_silence_push();
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    HeyValue *result = WRITE_THREE(target, payload, &mode);
    hey_llvm_release_value_ptr(result);
    returned = 1;
  }
  hey_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  require_write(!returned && hey_thread_errors.count == 1, "requires one managed mode failure");
  require_write(strstr(hey_runtime_last_error_message(), "embedded NUL") != NULL, "original mode error changed");
  require_write(hey_thread_errors.frames == before &&
    atomic_load(&hey_str_sds_header_of(hey_string_value_data(&mode))->refs) == refs,
    "mode failure lost an owner or recovery frame");
  hey_runtime_error_silence_pop();
  hey_runtime_clear_error();
  hey_value_release(mode);
}

static void argument_failure(HeyValue *target, HeyValue *value, int third) {
  HeyRuntimeRecovery recovery;
  HeyFrameCleanup *before = hey_thread_errors.frames;
  size_t refs = atomic_load(&hey_str_sds_header_of(hey_string_value_data(target))->refs);
  size_t value_refs = third ? atomic_load(&hey_str_sds_header_of(hey_string_value_data(value))->refs) : 0;
  volatile int returned = 0;
  hey_runtime_error_silence_push();
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    HeyValue *result = third ? WRITE_FAIL_THIRD(target, value) : WRITE_FAIL_SECOND(target);
    hey_llvm_release_value_ptr(result);
    returned = 1;
  }
  hey_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  require_write(!returned && hey_thread_errors.count == 1 &&
    strstr(hey_runtime_last_error_message(), "later argument") != NULL,
    "requires only the original later-argument error");
  require_write(hey_thread_errors.frames == before &&
    atomic_load(&hey_str_sds_header_of(hey_string_value_data(target))->refs) == refs &&
    (!third || atomic_load(&hey_str_sds_header_of(hey_string_value_data(value))->refs) == value_refs),
    "earlier argument owner escaped later failure");
  hey_runtime_error_silence_pop();
  hey_runtime_clear_error();
}

int main(int argc, char **argv) {
  require_write(argc == 2, "output path required");
  hey_runtime_init();
  const char bytes[] = "A\0\xc3\xa9Z";
  HeyValue value = hey_string_from_range(bytes, sizeof(bytes) - 1);
  HeyValue target = hey_string(argv[1]);
  HeyValue mode = hey_string("a");
  HeyValue *result = WRITE_ONE(&value);
  require_write(hey_value_equal_borrowed(*result, value), "one-argument write consumed its input");
  hey_llvm_release_value_ptr(result);
  result = WRITE_TWO(&target, &value);
  hey_llvm_release_value_ptr(result);
  file_bytes(argv[1], bytes, sizeof(bytes) - 1);
  result = WRITE_THREE(&target, &value, &mode);
  hey_llvm_release_value_ptr(result);
  char twice[2 * (sizeof(bytes) - 1)];
  memcpy(twice, bytes, sizeof(bytes) - 1);
  memcpy(twice + sizeof(bytes) - 1, bytes, sizeof(bytes) - 1);
  file_bytes(argv[1], twice, sizeof(twice));
  nul_mode(&target, &value);
  file_bytes(argv[1], twice, sizeof(twice));
  argument_failure(&target, &value, 0);
  HeyValue earlier_heap_value = hey_string("earlier owned payload must survive later argument failure");
  argument_failure(&target, &earlier_heap_value, 1);
  hey_value_release(earlier_heap_value);
  file_bytes(argv[1], twice, sizeof(twice));
  hey_value_release(mode);
  hey_value_release(target);
  hey_value_release(value);
  hey_runtime_shutdown();
  puts("write effect PASS");
  return 0;
}
