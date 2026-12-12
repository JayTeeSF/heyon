#include "file_digest_runtime.c"
#include "file_digest_symbol.h"
#include <stdio.h>
#include <string.h>

extern JytValue *FILE_DIGEST(JytValue *);

static void require_digest(int condition, const char *message) {
  if (!condition) { fprintf(stderr, "file digest: %s\n", message); exit(91); }
}

static int result_ok(JytValue *result) {
  JytValue ok = jyt_json_get_key_borrowed(result, "ok");
  int yes = ok.kind == JYT_BOOL && ok.as.bool_value;
  jyt_value_release(ok);
  return yes;
}

static size_t path_refs(JytValue *path) {
  return atomic_load(&jyt_str_sds_header_of(jyt_string_value_data(path))->refs);
}

int main(int argc, char **argv) {
  require_digest(argc == 3, "input and missing paths required");
  jyt_runtime_init();
  JytValue path = jyt_string(argv[1]);
  JytValue alias = jyt_value_clone(path);
  size_t before = path_refs(&path);
  JytValue *result = FILE_DIGEST(&path);
  require_digest(result_ok(result), "existing file must produce an owned Result");
  require_digest(path_refs(&path) == before, "call consumed or retained its borrowed path");
  JytValue digest = jyt_json_get_key_borrowed(result, "value");
  jyt_llvm_release_value_ptr(result);
  require_digest(digest.kind == JYT_STRING && jyt_string_value_length(&digest) == 64,
                 "digest alias must survive Result retirement");
  require_digest(!memcmp(jyt_string_value_data(&digest),
    "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", 64), "wrong SHA256");
  jyt_value_release(digest);
  jyt_value_release(path);
  require_digest(!strcmp(jyt_string_value_data(&alias), argv[1]), "path alias died");
  jyt_value_release(alias);

  JytValue missing = jyt_string(argv[2]);
  result = FILE_DIGEST(&missing);
  require_digest(!result_ok(result), "missing file must preserve the Error policy");
  require_digest(path_refs(&missing) == 1, "missing path credit escaped");
  jyt_llvm_release_value_ptr(result);
  jyt_value_release(missing);
  JytValue wrong = jyt_bool(1);
  result = FILE_DIGEST(&wrong);
  require_digest(!result_ok(result), "wrong kind must preserve the Error policy");
  jyt_llvm_release_value_ptr(result);

  const char bytes[] = "long counted path\0must not truncate";
  JytValue bad = jyt_string_from_range(bytes, sizeof(bytes) - 1);
  JytRuntimeRecovery recovery;
  JytFrameCleanup *frames = jyt_thread_errors.frames;
  volatile int returned = 0;
  jyt_runtime_error_silence_push();
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
    result = FILE_DIGEST(&bad);
    jyt_llvm_release_value_ptr(result);
    returned = 1;
  }
  jyt_runtime_recovery_pop(&recovery, returned ? 0 : 1);
  require_digest(!returned && jyt_thread_errors.count == 1, "requires one managed NUL failure");
  require_digest(strstr(jyt_runtime_last_error_message(), "embedded NUL") != NULL,
                 "original NUL diagnostic changed");
  require_digest(jyt_thread_errors.frames == frames && path_refs(&bad) == 1,
                 "NUL unwind lost its frame or borrowed path credit");
  jyt_runtime_error_silence_pop();
  jyt_runtime_clear_error();
  jyt_value_release(bad);
  jyt_runtime_shutdown();
  puts("file digest transport PASS");
  return 0;
}
