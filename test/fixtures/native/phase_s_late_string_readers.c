#include "../../../runtime/hey_runtime_bundle.c"

/* Deliberately models a consumer of the retired ABI, independently of the
 * header which no longer declares it. This build must fail at native linkage. */
#ifdef HEY_TEST_RETIRED_JOB_NAME_ABI
extern const char *hey_llvm_job_name_cstr(HeyValue *name);
#endif

static void require(int ok, const char *why) {
  if (!ok) { fprintf(stderr, "FAIL late String reader: %s\n", why); exit(3); }
}

int main(void) {
#ifdef HEY_TEST_RETIRED_JOB_NAME_ABI
  HeyValue old_name = hey_string("abcdefghijkl");
  puts(hey_llvm_job_name_cstr(&old_name));
  hey_value_release(old_name);
#endif
  hey_runtime_init();
  const size_t lengths[] = {0, 1, 12, 13, 96};
  char bytes[96]; memset(bytes, 'q', sizeof bytes); bytes[0] = 0; bytes[8] = 0;
  require(sizeof(((HeyValue *)0)->as.str) == 16, "canonical boxed payload is not16 bytes");
  for (size_t i = 0; i < sizeof lengths / sizeof *lengths; i++) {
    size_t n = lengths[i];
    HeyValue value = hey_string_from_range(bytes, n);
    HeyValue sliced = hey_slice_builtin(hey_value_clone(value), hey_int(0), hey_int((long)n));
    require(sliced.kind == HEY_STRING && hey_string_value_length(&sliced) == n &&
            !memcmp(hey_string_value_data(&sliced), bytes, n), "slice truncates counted bytes");
    char *rendered = hey_llvm_debug_inspect_alloc(&value);
    require(!memcmp(rendered, bytes, n) && rendered[n] == 0, "debug inspection loses counted bytes");
    free(rendered);
    HeyValue payload = hey_json_empty_object();
    payload = hey_json_put_key_owned_static(payload, "idempotency_key", hey_value_clone(value));
    HeyValue raw = hey_json_get_key_fast(payload, "idempotency_key");
    HeyValue key = hey_string_value_length(&raw) ? hey_concat_builtin(hey_string("s:"), hey_value_clone(raw)) : hey_nil();
    require(n ? key.kind == HEY_STRING && hey_string_value_length(&key) == n + 2 &&
                !memcmp(hey_string_value_data(&key), "s:", 2) && !memcmp(hey_string_value_data(&key) + 2, bytes, n)
              : key.kind == HEY_NIL, "idempotency key truncates counted bytes");
    hey_value_release(key); hey_value_release(raw); hey_value_release(payload); hey_value_release(sliced); hey_value_release(value);
  }
  HeyValue clipped = hey_slice_builtin(hey_string("twelve-bytes"), hey_int(999), hey_int(999));
  require(clipped.kind == HEY_STRING && !hey_string_value_length(&clipped), "slice clipping changed");
  hey_value_release(clipped);
  HeyValue line = hey_syntax_line_kind_builtin(hey_string("let x = 1"));
  require(line.kind == HEY_STRING && hey_string_value_length(&line), "syntax boundary rejected ordinary line");
  hey_value_release(line);
  HeyValue links = hey_markdown_links_builtin(hey_string("[x](target)"));
  require(links.kind == HEY_ARRAY, "Markdown boundary result kind changed");
  hey_value_release(links);
  HeyValue *box = hey_llvm_box_value(hey_string("box")); hey_llvm_release_value_ptr(box);
  hey_runtime_shutdown();
  puts("Late String readers PASS: canonical16, counted slice/debug/idempotency and C boundaries");
  return 0;
}
