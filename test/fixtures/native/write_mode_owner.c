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
static size_t string_refs(JytValue *value) {
  return value->kind == JYT_STRING && jyt_str_class(&value->as.str) == JYT_STR_OWNED ?
    atomic_load(&jyt_str_sds_header_of(jyt_string_value_data(value))->refs) : 0;
}
static int fail_case(const char *scenario) {
  JytValue path = jyt_string("/dev/null/child-that-cannot-exist-inside-a-regular-file");
  JytValue file_mode = jyt_string("ab"), mode = jyt_nil(), payload = jyt_int(42), target = jyt_nil();
  JytValue borrowed_owner = jyt_nil();
  unsigned acquired = 3;
  const char *diagnostic = "write/log";
  if (!strcmp(scenario, "invalid-mode")) { mode = jyt_float(2.5); acquired = 1; diagnostic = "I/O mode must be a string"; }
  if (!strcmp(scenario, "nul-path") || !strcmp(scenario, "file-nul-path")) {
    jyt_value_release(path); path = jyt_string_from_range("/dev/null\0/ignored", 18); acquired = 0; diagnostic = "embedded NUL";
  }
  if (!strcmp(scenario, "nul-mode")) { mode = jyt_string_from_range("wb\0ab", 5); acquired = 0; diagnostic = "embedded NUL"; }
  if (!strcmp(scenario, "file-nul-mode")) { jyt_value_release(file_mode); file_mode = jyt_string_from_range("wb\0ab", 5); acquired = 0; diagnostic = "embedded NUL"; }
  if (!strcmp(scenario, "borrow-payload")) {
    borrowed_owner = jyt_string("live compiler borrow payload ownership");
    payload = hey_compiler_node_borrow_handle_create(jyt_value_clone(borrowed_owner), &borrowed_owner);
    acquired = 0; diagnostic = "compiler-node borrow cannot be rendered";
  }
  int file = !strncmp(scenario, "file", 4);
  target = file ? jyt_file_value(path, file_mode) : jyt_value_clone(path);
  if (!strcmp(scenario, "file")) acquired = 15;
  size_t path_refs = string_refs(&path), mode_refs = string_refs(&mode);
  HeyCompilerNodeBorrowHandleSlot *borrow = payload.kind == HEY_COMPILER_NODE_BORROW ? hey_compiler_node_borrow_handle_slot(&payload) : NULL;
  size_t borrow_refs = borrow ? borrow->refs : 0;
  JytRuntimeRecovery recovery; JytFrameCleanup *before = jyt_thread_errors.frames; volatile int returned = 0;
  reset_observations(); jyt_runtime_error_silence_push(); jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) { jyt_write_mode(target, payload, mode); returned = 1; }
  jyt_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  int first = !returned && jyt_thread_errors.count == 1 && strstr(jyt_runtime_last_error_message(), diagnostic) != NULL;
  int inputs = string_refs(&path) == path_refs && string_refs(&mode) == mode_refs && (!borrow || borrow->refs == borrow_refs);
  int ok = owners(scenario, first, jyt_thread_errors.frames == before, inputs, acquired);
  jyt_runtime_error_silence_pop(); jyt_runtime_clear_error();
  jyt_value_release(target); jyt_value_release(path); jyt_value_release(file_mode); jyt_value_release(mode);
  jyt_value_release(payload); jyt_value_release(borrowed_owner);
  return ok;
}
static int normal_case(void) {
  char directory[] = "/tmp/hey-write-owner-XXXXXX", filename[256];
  if (!mkdtemp(directory)) return 0;
  snprintf(filename, sizeof(filename), "%s/counted-output", directory);
  JytValue path = jyt_string(filename), append = jyt_string("ab"), target = jyt_file_value(path, append);
  JytValue alias = jyt_value_clone(target); size_t refs = string_refs(&path); int ok = 1;
  JytFrameCleanup *before = jyt_thread_errors.frames;
  for (int i = 0; i < 2; i++) {
    reset_observations(); jyt_write_mode(target, jyt_int(42), jyt_nil());
    ok &= owners("normal-append", !jyt_thread_errors.count, jyt_thread_errors.frames == before, string_refs(&path) == refs, 15);
  }
  FILE *stream = fopen(filename, "rb"); char bytes[8] = {0}; size_t count = stream ? fread(bytes, 1, sizeof(bytes), stream) : 0;
  if (stream) fclose(stream);
  ok &= count == 4 && memcmp(bytes, "4242", 4) == 0;
  JytValue data = jyt_string_from_range("A\0B", 3), overwrite = jyt_string("wb");
  jyt_value_release(target); target = jyt_nil();
  reset_observations(); jyt_write_mode(alias, data, overwrite);
  ok &= owners("normal-override", !jyt_thread_errors.count, jyt_thread_errors.frames == before, string_refs(&path) == refs, 14);
  stream = fopen(filename, "rb"); count = stream ? fread(bytes, 1, sizeof(bytes), stream) : 0;
  if (stream) fclose(stream);
  ok &= count == 3 && memcmp(bytes, "A\0B", 3) == 0 && jyt_string_value_length(&data) == 3;
  jyt_value_release(alias); jyt_value_release(path); jyt_value_release(append); jyt_value_release(data); jyt_value_release(overwrite);
  ok &= unlink(filename) == 0 && rmdir(directory) == 0;
  return ok;
}
int main(int argc, char **argv) {
  jyt_runtime_init(); int ok = 1;
  if (argc == 2) ok = fail_case(argv[1]);
  else {
    const char *cases[] = {"direct", "file", "invalid-mode", "nul-path", "nul-mode", "file-nul-path", "file-nul-mode", "borrow-payload"};
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) ok &= fail_case(cases[i]);
    ok &= normal_case();
  }
  jyt_runtime_shutdown(); return ok ? 0 : 91;
}
