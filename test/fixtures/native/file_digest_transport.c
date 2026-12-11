#include "file_digest_runtime.c"
#include "file_digest_symbol.h"
#include <stdio.h>
#include <string.h>

extern HeyValue *FILE_DIGEST(HeyValue *);

static void require_digest(int condition, const char *message) {
  if (!condition) { fprintf(stderr, "file digest: %s\n", message); exit(91); }
}

static int result_ok(HeyValue *result) {
  HeyValue ok = hey_json_get_key_borrowed(result, "ok");
  int yes = ok.kind == HEY_BOOL && ok.as.bool_value;
  hey_value_release(ok);
  return yes;
}

static size_t path_refs(HeyValue *path) {
  return atomic_load(&hey_str_sds_header_of(hey_string_value_data(path))->refs);
}

int main(int argc, char **argv) {
  require_digest(argc == 3, "input and missing paths required");
  hey_runtime_init();
  HeyValue path = hey_string(argv[1]);
  HeyValue alias = hey_value_clone(path);
  size_t before = path_refs(&path);
  HeyValue *result = FILE_DIGEST(&path);
  require_digest(result_ok(result), "existing file must produce an owned Result");
  require_digest(path_refs(&path) == before, "call consumed or retained its borrowed path");
  HeyValue digest = hey_json_get_key_borrowed(result, "value");
  hey_llvm_release_value_ptr(result);
  require_digest(digest.kind == HEY_STRING && hey_string_value_length(&digest) == 64,
                 "digest alias must survive Result retirement");
  require_digest(!memcmp(hey_string_value_data(&digest),
    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 64), "wrong SHA256");
  hey_value_release(digest);
  hey_value_release(path);
  require_digest(!strcmp(hey_string_value_data(&alias), argv[1]), "path alias died");
  hey_value_release(alias);

  HeyValue missing = hey_string(argv[2]);
  result = FILE_DIGEST(&missing);
  require_digest(!result_ok(result), "missing file must preserve the Error policy");
  require_digest(path_refs(&missing) == 1, "missing path credit escaped");
  hey_llvm_release_value_ptr(result);
  hey_value_release(missing);
  HeyValue wrong = hey_bool(1);
  result = FILE_DIGEST(&wrong);
  require_digest(!result_ok(result), "wrong kind must preserve the Error policy");
  hey_llvm_release_value_ptr(result);

  const char bytes[] = "long counted path\0must not truncate";
  HeyValue bad = hey_string_from_range(bytes, sizeof(bytes) - 1);
  HeyRuntimeRecovery recovery;
  HeyFrameCleanup *frames = hey_thread_errors.frames;
  volatile int returned = 0;
  hey_runtime_error_silence_push();
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    result = FILE_DIGEST(&bad);
    hey_llvm_release_value_ptr(result);
    returned = 1;
  }
  hey_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  require_digest(!returned && hey_thread_errors.count == 1, "requires one managed NUL failure");
  require_digest(strstr(hey_runtime_last_error_message(), "embedded NUL") != NULL,
                 "original NUL diagnostic changed");
  require_digest(hey_thread_errors.frames == frames && path_refs(&bad) == 1,
                 "NUL unwind lost its frame or borrowed path credit");
  hey_runtime_error_silence_pop();
  hey_runtime_clear_error();
  hey_value_release(bad);
  hey_runtime_shutdown();
  puts("file digest transport PASS");
  return 0;
}
