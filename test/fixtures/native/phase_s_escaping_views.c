#include "../../../runtime/hey_runtime_bundle.c"

static void require(int ok, const char *why) {
  if (!ok) { fprintf(stderr, "FAIL escaping String view: %s\n", why); exit(3); }
}

int main(void) {
  /* A returned byte pointer must refer to this caller's stable value. These
   * signatures prevent a later reintroduction of a temporary value copy. */
  int (*const convert)(const HeyValue *, uint32_t, HeyNativeValueV1 *, char *, size_t) = hey_native_value_from_hey;
  const char *(*const add_run)(const HeyValue *, char *, char **, size_t *) = hey_add_text_run;
  const size_t lengths[] = {0, 1, 12, 13, 96};
  char bytes[96]; memset(bytes, 'q', sizeof bytes); bytes[0] = 0; bytes[8] = 0;
  hey_runtime_init();
  for (size_t i = 0; i < sizeof lengths / sizeof *lengths; i++) {
    size_t length = lengths[i];
    HeyValue value = hey_string_from_range(bytes, length);
    size_t viewed_length = SIZE_MAX;
    const char *host = hey_host_string_view(&value, &viewed_length);
    require(host == hey_string_value_data(&value) && viewed_length == length,
            "host view must borrow original owner");
    require(!memcmp(host, bytes, length), "host view preserves NUL bytes");
    char digits[24], *owned = NULL; size_t add_length = SIZE_MAX;
    const char *run = add_run(&value, digits, &owned, &add_length);
    require(!owned && run == hey_string_value_data(&value) && add_length == length,
            "concat run must borrow original owner");
    HeyValue arguments = hey_json_empty_array();
    arguments = hey_json_push(arguments, hey_value_clone(value));
    const HeyValue *field = &arguments.as.array_value->values[0];
    HeyNativeValueV1 native; char error[128];
    require(convert(field, HEY_NATIVE_VALUE_UTF8, &native, error, sizeof error), "native conversion rejected counted String");
    require(native.as.utf8.data == hey_string_value_data(field) && native.as.utf8.length == length,
            "native callback argument must borrow held array element");
    require(!memcmp(native.as.utf8.data, bytes, length), "native conversion preserves NUL bytes");
    HeyValue borrow = hey_compiler_node_borrow_handle_create(hey_value_clone(arguments), field);
    const char *borrowed = hey_host_string_view(&borrow, &viewed_length);
    require(borrowed == hey_string_value_data(field) && viewed_length == length,
            "host view must borrow canonical scoped field");
    hey_value_release(arguments);
    require(!memcmp(borrowed, bytes, length), "borrow scope retains original field owner");
    HeyValue stale = borrow;
    hey_value_release(hey_compiler_node_borrow_handle_end(borrow));
    require(!hey_host_string_view(&stale, &viewed_length) && viewed_length == 0,
            "stale scoped field must not expose bytes");
    hey_value_release(value);
  }
  HeyValue number = hey_int(73); char digits[24], *owned = NULL; size_t length;
  require(add_run(&number, digits, &owned, &length) == digits && length == 2 && !memcmp(digits, "73", 2),
          "concat scalar formatting changed");
  HeyValue *box = hey_llvm_string_range_value("boxed", 5);
  require(hey_host_string_view(box, &length) == hey_string_value_data(box) && length == 5, "heap box view");
  hey_llvm_release_value_ptr(box);
  hey_runtime_shutdown();
  puts("Escaping String views PASS: stable host/native/concat owners, counted bytes and scoped fields");
  return 0;
}
