#include <stdint.h>
#include "allocation_accounting.c"
static uintptr_t observed_write_text, observed_write_mode, observed_write_path, observed_write_target_mode;
#define malloc hey_test_malloc
#define calloc hey_test_calloc
#define realloc hey_test_realloc
#define free hey_test_free
#include "write_mode_runtime.c"
#undef malloc
#undef calloc
#undef realloc
#undef free

static int allocation_live(uintptr_t address) {
  return address && slots[slot_for(address, 0)].address == address;
}
static void reset_observations(void) {
  observed_write_text = observed_write_mode = observed_write_path = observed_write_target_mode = 0;
}
static int owners(const char *scenario, int first, int frames, int inputs, unsigned acquired) {
  unsigned actual = (observed_write_text ? 1 : 0) | (observed_write_mode ? 2 : 0) |
                    (observed_write_path ? 4 : 0) | (observed_write_target_mode ? 8 : 0);
  int text = allocation_live(observed_write_text), mode = allocation_live(observed_write_mode);
  int path = allocation_live(observed_write_path), target_mode = allocation_live(observed_write_target_mode);
  fprintf(stderr, "WRITE_OWNERS case=%s first=%d frames=%d input=%d acquired=%u text_live=%d mode_live=%d path_live=%d target_mode_live=%d\n",
          scenario, first, frames, inputs, actual, text, mode, path, target_mode);
  return first && frames && inputs && actual == acquired && !text && !mode && !path && !target_mode;
}
static size_t string_refs(HeyValue *value) {
  return value->kind == HEY_STRING && hey_str_class(&value->as.str) == HEY_STR_OWNED ?
    atomic_load(&hey_str_sds_header_of(hey_string_value_data(value))->refs) : 0;
}
static int fail_case(const char *scenario) {
  HeyValue path = hey_string("/dev/null/child-that-cannot-exist-inside-a-regular-file");
  HeyValue file_mode = hey_string("ab"), mode = hey_nil(), payload = hey_int(42), target = hey_nil();
  HeyValue borrowed_owner = hey_nil();
  unsigned acquired = 3;
  const char *diagnostic = "write/log";
  if (!strcmp(scenario, "invalid-mode")) { mode = hey_float(2.5); acquired = 1; diagnostic = "I/O mode must be a string"; }
  if (!strcmp(scenario, "nul-path") || !strcmp(scenario, "file-nul-path")) {
    hey_value_release(path); path = hey_string_from_range("/dev/null\0/ignored", 18); acquired = 0; diagnostic = "embedded NUL";
  }
  if (!strcmp(scenario, "nul-mode")) { mode = hey_string_from_range("wb\0ab", 5); acquired = 0; diagnostic = "embedded NUL"; }
  if (!strcmp(scenario, "file-nul-mode")) { hey_value_release(file_mode); file_mode = hey_string_from_range("wb\0ab", 5); acquired = 0; diagnostic = "embedded NUL"; }
  if (!strcmp(scenario, "borrow-payload")) {
    borrowed_owner = hey_string("live compiler borrow payload ownership");
    payload = hey_compiler_node_borrow_handle_create(hey_value_clone(borrowed_owner), &borrowed_owner);
    acquired = 0; diagnostic = "compiler-node borrow cannot be rendered";
  }
  int file = !strncmp(scenario, "file", 4);
  target = file ? hey_file_value(path, file_mode) : hey_value_clone(path);
  if (!strcmp(scenario, "file")) acquired = 15;
  size_t path_refs = string_refs(&path), mode_refs = string_refs(&mode);
  HeyCompilerNodeBorrowHandleSlot *borrow = payload.kind == HEY_COMPILER_NODE_BORROW ? hey_compiler_node_borrow_handle_slot(&payload) : NULL;
  size_t borrow_refs = borrow ? borrow->refs : 0;
  HeyRuntimeRecovery recovery; HeyFrameCleanup *before = hey_thread_errors.frames; volatile int returned = 0;
  reset_observations(); hey_runtime_error_silence_push(); hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) { hey_write_mode(target, payload, mode); returned = 1; }
  hey_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  int first = !returned && hey_thread_errors.count == 1 && strstr(hey_runtime_last_error_message(), diagnostic) != NULL;
  int inputs = string_refs(&path) == path_refs && string_refs(&mode) == mode_refs && (!borrow || borrow->refs == borrow_refs);
  int ok = owners(scenario, first, hey_thread_errors.frames == before, inputs, acquired);
  hey_runtime_error_silence_pop(); hey_runtime_clear_error();
  hey_value_release(target); hey_value_release(path); hey_value_release(file_mode); hey_value_release(mode);
  hey_value_release(payload); hey_value_release(borrowed_owner);
  return ok;
}
static int normal_case(void) {
  char directory[] = "/tmp/hey-write-owner-XXXXXX", filename[256];
  if (!mkdtemp(directory)) return 0;
  snprintf(filename, sizeof(filename), "%s/counted-output", directory);
  HeyValue path = hey_string(filename), append = hey_string("ab"), target = hey_file_value(path, append);
  HeyValue alias = hey_value_clone(target); size_t refs = string_refs(&path); int ok = 1;
  HeyFrameCleanup *before = hey_thread_errors.frames;
  for (int i = 0; i < 2; i++) {
    reset_observations(); hey_write_mode(target, hey_int(42), hey_nil());
    ok &= owners("normal-append", !hey_thread_errors.count, hey_thread_errors.frames == before, string_refs(&path) == refs, 15);
  }
  FILE *stream = fopen(filename, "rb"); char bytes[8] = {0}; size_t count = stream ? fread(bytes, 1, sizeof(bytes), stream) : 0;
  if (stream) fclose(stream);
  ok &= count == 4 && memcmp(bytes, "4242", 4) == 0;
  HeyValue data = hey_string_from_range("A\0B", 3), overwrite = hey_string("wb");
  hey_value_release(target); target = hey_nil();
  reset_observations(); hey_write_mode(alias, data, overwrite);
  ok &= owners("normal-override", !hey_thread_errors.count, hey_thread_errors.frames == before, string_refs(&path) == refs, 14);
  stream = fopen(filename, "rb"); count = stream ? fread(bytes, 1, sizeof(bytes), stream) : 0;
  if (stream) fclose(stream);
  ok &= count == 3 && memcmp(bytes, "A\0B", 3) == 0 && hey_string_value_length(&data) == 3;
  hey_value_release(alias); hey_value_release(path); hey_value_release(append); hey_value_release(data); hey_value_release(overwrite);
  ok &= unlink(filename) == 0 && rmdir(directory) == 0;
  return ok;
}
int main(int argc, char **argv) {
  hey_runtime_init(); int ok = 1;
  if (argc == 2) ok = fail_case(argv[1]);
  else {
    const char *cases[] = {"direct", "file", "invalid-mode", "nul-path", "nul-mode", "file-nul-path", "file-nul-mode", "borrow-payload"};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) ok &= fail_case(cases[i]);
    ok &= normal_case();
  }
  hey_runtime_shutdown(); return ok ? 0 : 91;
}
