#include "../../../runtime/jyt_runtime_bundle.c"

/* Deliberately models a consumer of the retired ABI, independently of the
 * header which no longer declares it. This build must fail at native linkage. */
#ifdef HEY_TEST_RETIRED_JOB_NAME_ABI
extern const char *hey_llvm_job_name_cstr(JytValue *name);
#endif

static void require(int ok, const char *why) {
  if (!ok) { fprintf(stderr, "FAIL late String reader: %s\n", why); exit(3); }
}

int main(void) {
#ifdef HEY_TEST_RETIRED_JOB_NAME_ABI
  JytValue old_name = jyt_string("abcdefghijkl");
  puts(hey_llvm_job_name_cstr(&old_name));
  jyt_value_release(old_name);
#endif
  jyt_runtime_init();
  const size_t lengths[] = {0, 1, 12, 13, 96};
  char bytes[96]; memset(bytes, 'q', sizeof bytes); bytes[0] = 0; bytes[8] = 0;
  require(sizeof(((JytValue *)0)->as.str) == 16, "canonical boxed payload is not16 bytes");
  for (size_t i = 0; i < sizeof lengths / sizeof *lengths; i++) {
    size_t n = lengths[i];
    JytValue value = jyt_string_from_range(bytes, n);
    JytValue sliced = jyt_slice_builtin(jyt_value_clone(value), jyt_int(0), jyt_int((long)n));
    require(sliced.kind == JYT_STRING && jyt_string_value_length(&sliced) == n &&
            !memcmp(jyt_string_value_data(&sliced), bytes, n), "slice truncates counted bytes");
    char *rendered = hey_llvm_debug_inspect_alloc(&value);
    require(!memcmp(rendered, bytes, n) && rendered[n] == 0, "debug inspection loses counted bytes");
    free(rendered);
    JytValue payload = jyt_json_empty_object();
    payload = jyt_json_put_key_owned_static(payload, "idempotency_key", jyt_value_clone(value));
    JytValue raw = hey_json_get_key_fast(payload, "idempotency_key");
    JytValue key = jyt_string_value_length(&raw) ? hey_concat_builtin(jyt_string("s:"), jyt_value_clone(raw)) : jyt_nil();
    require(n ? key.kind == JYT_STRING && jyt_string_value_length(&key) == n + 2 &&
                !memcmp(jyt_string_value_data(&key), "s:", 2) && !memcmp(jyt_string_value_data(&key) + 2, bytes, n)
              : key.kind == JYT_NIL, "idempotency key truncates counted bytes");
    jyt_value_release(key); jyt_value_release(raw); jyt_value_release(payload); jyt_value_release(sliced); jyt_value_release(value);
  }
  JytValue clipped = jyt_slice_builtin(jyt_string("twelve-bytes"), jyt_int(999), jyt_int(999));
  require(clipped.kind == JYT_STRING && !jyt_string_value_length(&clipped), "slice clipping changed");
  jyt_value_release(clipped);
  JytValue line = hey_syntax_line_kind_builtin(jyt_string("let x = 1"));
  require(line.kind == JYT_STRING && jyt_string_value_length(&line), "syntax boundary rejected ordinary line");
  jyt_value_release(line);
  JytValue links = hey_markdown_links_builtin(jyt_string("[x](target)"));
  require(links.kind == JYT_ARRAY, "Markdown boundary result kind changed");
  jyt_value_release(links);
  JytValue *box = jyt_llvm_box_value(jyt_string("box")); jyt_llvm_release_value_ptr(box);
  jyt_runtime_shutdown();
  puts("Late String readers PASS: canonical16, counted slice/debug/idempotency and C boundaries");
  return 0;
}
