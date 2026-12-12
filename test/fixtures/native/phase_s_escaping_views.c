#include "../../../runtime/jyt_runtime_bundle.c"

static void require(int ok, const char *why) {
  if (!ok) { fprintf(stderr, "FAIL escaping String view: %s\n", why); exit(3); }
}

int main(void) {
  /* A returned byte pointer must refer to this caller's stable value. These
   * signatures prevent a later reintroduction of a temporary value copy. */
  int (*const convert)(const JytValue *, uint32_t, HeyNativeValueV1 *, char *, size_t) = jyt_native_value_from_hey;
  const char *(*const add_run)(const JytValue *, char *, char **, size_t *) = jyt_add_text_run;
  const size_t lengths[] = {0, 1, 12, 13, 96};
  char bytes[96]; memset(bytes, 'q', sizeof bytes); bytes[0] = 0; bytes[8] = 0;
  jyt_runtime_init();
  for (size_t i = 0; i < sizeof lengths / sizeof *lengths; i++) {
    size_t length = lengths[i];
    JytValue value = jyt_string_from_range(bytes, length);
    size_t viewed_length = SIZE_MAX;
    const char *host = jyt_host_string_view(&value, &viewed_length);
    require(host == jyt_string_value_data(&value) && viewed_length == length,
            "host view must borrow original owner");
    require(!memcmp(host, bytes, length), "host view preserves NUL bytes");
    char digits[24], *owned = NULL; size_t add_length = SIZE_MAX;
    const char *run = add_run(&value, digits, &owned, &add_length);
    require(!owned && run == jyt_string_value_data(&value) && add_length == length,
            "concat run must borrow original owner");
    JytValue arguments = jyt_json_empty_array();
    arguments = jyt_json_push(arguments, jyt_value_clone(value));
    const JytValue *field = &arguments.as.array_value->values[0];
    HeyNativeValueV1 native; char error[128];
    require(convert(field, HEY_NATIVE_VALUE_UTF8, &native, error, sizeof error), "native conversion rejected counted String");
    require(native.as.utf8.data == jyt_string_value_data(field) && native.as.utf8.length == length,
            "native callback argument must borrow held array element");
    require(!memcmp(native.as.utf8.data, bytes, length), "native conversion preserves NUL bytes");
    JytValue borrow = hey_compiler_node_borrow_handle_create(jyt_value_clone(arguments), field);
    const char *borrowed = jyt_host_string_view(&borrow, &viewed_length);
    require(borrowed == jyt_string_value_data(field) && viewed_length == length,
            "host view must borrow canonical scoped field");
    jyt_value_release(arguments);
    require(!memcmp(borrowed, bytes, length), "borrow scope retains original field owner");
    JytValue stale = borrow;
    jyt_value_release(hey_compiler_node_borrow_handle_end(borrow));
    require(!jyt_host_string_view(&stale, &viewed_length) && viewed_length == 0,
            "stale scoped field must not expose bytes");
    jyt_value_release(value);
  }
  JytValue number = jyt_int(73); char digits[24], *owned = NULL; size_t length;
  require(add_run(&number, digits, &owned, &length) == digits && length == 2 && !memcmp(digits, "73", 2),
          "concat scalar formatting changed");
  JytValue *box = jyt_llvm_string_range_value("boxed", 5);
  require(jyt_host_string_view(box, &length) == jyt_string_value_data(box) && length == 5, "heap box view");
  jyt_llvm_release_value_ptr(box);
  jyt_runtime_shutdown();
  puts("Escaping String views PASS: stable host/native/concat owners, counted bytes and scoped fields");
  return 0;
}
