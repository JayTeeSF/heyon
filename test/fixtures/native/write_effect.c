#include "write_effect_runtime.c"
#include "write_effect_symbols.h"
#include <stdio.h>
#include <string.h>

extern JytValue *WRITE_ONE(JytValue *);
extern JytValue *WRITE_TWO(JytValue *, JytValue *);
extern JytValue *WRITE_THREE(JytValue *, JytValue *, JytValue *);
extern JytValue *WRITE_FAIL_SECOND(JytValue *);
extern JytValue *WRITE_FAIL_THIRD(JytValue *, JytValue *);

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

static void nul_mode(JytValue *target, JytValue *payload) {
  const char bytes[] = "a\0mode-must-not-truncate";
  JytValue mode = jyt_string_from_range(bytes, sizeof(bytes) - 1);
  JytRuntimeRecovery recovery;
  JytFrameCleanup *before = jyt_thread_errors.frames;
  size_t refs = atomic_load(&jyt_str_sds_header_of(jyt_string_value_data(&mode))->refs);
  volatile int returned = 0;
  jyt_runtime_error_silence_push();
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    JytValue *result = WRITE_THREE(target, payload, &mode);
    jyt_llvm_release_value_ptr(result);
    returned = 1;
  }
  jyt_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  require_write(!returned && jyt_thread_errors.count == 1, "requires one managed mode failure");
  require_write(strstr(jyt_runtime_last_error_message(), "embedded NUL") != NULL, "original mode error changed");
  require_write(jyt_thread_errors.frames == before &&
    atomic_load(&jyt_str_sds_header_of(jyt_string_value_data(&mode))->refs) == refs,
    "mode failure lost an owner or recovery frame");
  jyt_runtime_error_silence_pop();
  jyt_runtime_clear_error();
  jyt_value_release(mode);
}

static void argument_failure(JytValue *target, JytValue *value, int third) {
  JytRuntimeRecovery recovery;
  JytFrameCleanup *before = jyt_thread_errors.frames;
  size_t refs = atomic_load(&jyt_str_sds_header_of(jyt_string_value_data(target))->refs);
  size_t value_refs = third ? atomic_load(&jyt_str_sds_header_of(jyt_string_value_data(value))->refs) : 0;
  volatile int returned = 0;
  jyt_runtime_error_silence_push();
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    JytValue *result = third ? WRITE_FAIL_THIRD(target, value) : WRITE_FAIL_SECOND(target);
    jyt_llvm_release_value_ptr(result);
    returned = 1;
  }
  jyt_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  require_write(!returned && jyt_thread_errors.count == 1 &&
    strstr(jyt_runtime_last_error_message(), "later argument") != NULL,
    "requires only the original later-argument error");
  require_write(jyt_thread_errors.frames == before &&
    atomic_load(&jyt_str_sds_header_of(jyt_string_value_data(target))->refs) == refs &&
    (!third || atomic_load(&jyt_str_sds_header_of(jyt_string_value_data(value))->refs) == value_refs),
    "earlier argument owner escaped later failure");
  jyt_runtime_error_silence_pop();
  jyt_runtime_clear_error();
}

int main(int argc, char **argv) {
  require_write(argc == 2, "output path required");
  jyt_runtime_init();
  const char bytes[] = "A\0\xc3\xa9Z";
  JytValue value = jyt_string_from_range(bytes, sizeof(bytes) - 1);
  JytValue target = jyt_string(argv[1]);
  JytValue mode = jyt_string("a");
  JytValue *result = WRITE_ONE(&value);
  require_write(jyt_value_equal_borrowed(*result, value), "one-argument write consumed its input");
  jyt_llvm_release_value_ptr(result);
  result = WRITE_TWO(&target, &value);
  jyt_llvm_release_value_ptr(result);
  file_bytes(argv[1], bytes, sizeof(bytes) - 1);
  result = WRITE_THREE(&target, &value, &mode);
  jyt_llvm_release_value_ptr(result);
  char twice[2 * (sizeof(bytes) - 1)];
  memcpy(twice, bytes, sizeof(bytes) - 1);
  memcpy(twice + sizeof(bytes) - 1, bytes, sizeof(bytes) - 1);
  file_bytes(argv[1], twice, sizeof(twice));
  nul_mode(&target, &value);
  file_bytes(argv[1], twice, sizeof(twice));
  argument_failure(&target, &value, 0);
  JytValue earlier_heap_value = jyt_string("earlier owned payload must survive later argument failure");
  argument_failure(&target, &earlier_heap_value, 1);
  jyt_value_release(earlier_heap_value);
  file_bytes(argv[1], twice, sizeof(twice));
  jyt_value_release(mode);
  jyt_value_release(target);
  jyt_value_release(value);
  jyt_runtime_shutdown();
  puts("write effect PASS");
  return 0;
}
