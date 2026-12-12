/* Test-only visibility into the real retained owners. This translation unit
 * replaces the separately compiled runtime object; no production API is added. */
#include "../../../runtime/jyt_runtime_bundle.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void release(JytValue *value) { jyt_llvm_release_value_ptr(value); }
static void equal_text(const JytValue *value, const char *text) {
  assert(value && value->kind == JYT_STRING);
  assert(jyt_string_value_length(value) == strlen(text));
  assert(!memcmp(jyt_string_value_data(value), text, strlen(text)));
}

static JytValue field_get(const JytValue *object, const char *key) {
  assert(object && object->kind == JYT_JSON);
  return jyt_json_get_key(jyt_value_clone(*object), key);
}

typedef struct { JytNativeLoadedExtension *entry; long handle; } ClosedNative;
static ClosedNative closed_native[3];
static size_t closed_native_count;
static int native_entry_closed(JytNativeLoadedExtension *entry, long handle) {
  if (entry->handle_id != handle || !atomic_load(&entry->closing) || atomic_load(&entry->active_calls) ||
      entry->module || entry->path || entry->descriptor_symbol) return 0;
  for (JytNativeLoadedExtension *live = atomic_load(&jyt_native_registry); live; live = atomic_load(&live->next))
    if (live == entry) return 0;
  return 1;
}
static void remember_closed_native(JytNativeLoadedExtension *entry, long handle) {
  assert(entry && native_entry_closed(entry, handle));
  assert(closed_native_count < sizeof(closed_native) / sizeof(closed_native[0]));
  closed_native[closed_native_count++] = (ClosedNative){entry, handle};
}

/* No allocation-site exemptions or count allowances. Each surviving malloc
 * pointer must be the actual object held by one of these canonical owners. */
int hey_test_allocation_has_owner(uintptr_t address, size_t size) {
  for (size_t i = 0; i < closed_native_count; i++) {
    ClosedNative closed = closed_native[i];
    if (address == (uintptr_t)closed.entry)
      return size == sizeof(*closed.entry) && native_entry_closed(closed.entry, closed.handle);
  }
  for (JytSmallHeap *heap = jyt_small_free_heaps; heap; heap = heap->next_free)
    if (address == (uintptr_t)heap) return size == sizeof(*heap);
  for (size_t i = 0; i < sizeof(jyt_small_map) / sizeof(jyt_small_map[0]); i++)
    if (address == (uintptr_t)atomic_load(&jyt_small_map[i])) return 1;
  if (jyt_costs.cache_path && address == (uintptr_t)jyt_costs.cache_path)
    return size > strlen(jyt_costs.cache_path);
  return 0;
}
void hey_test_report_owned_storage(void) {
  size_t live_blocks = 0;
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++)
    for (JytSmallPage *page = jyt_small_abandoned[c]; page; page = page->next) live_blocks += page->used;
  for (JytSmallPage *page = jyt_small_pool; page; page = page->next) live_blocks += page->used;
  for (JytSmallHeap *heap = jyt_small_free_heaps; heap; heap = heap->next_free)
    for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
      assert(heap->current[c] == &jyt_small_empty_page && !heap->available[c] && !heap->full[c]);
    }
  fprintf(stderr, "CORE_SMALL_LIVE %zu\nCORE_NATIVE_TOMBSTONES %zu\n", live_blocks, closed_native_count);
}

int main(int argc, char **argv) {
  jyt_runtime_init();
  JytValue wrong = jyt_string("1"), divisor_two = jyt_int(2);
  if (argc == 2 && !strcmp(argv[1], "--invalid")) {
    /* Outside diagnostic recovery the canonical validator exits 70. */
    release(jyt_llvm_div_builtin_value(&wrong, &divisor_two));
    return 2;
  }
  if (argc == 2 && !strcmp(argv[1], "--invalid-whitespace")) {
    /* Spaced input is invalid under the whole-token parse_int contract. */
    JytValue spaced = jyt_string(" 42 ");
    (void)jyt_llvm_parse_int_value_i64(&spaced);
    return 2;
  }
  jyt_value_release(wrong);

  atomic_store_explicit(&jyt_count_errors, 1, memory_order_relaxed);

  /* Embedded-NUL string conversion borrows without corrupting or consuming. */
  const char nul[] = {'A', '\0', 'B'};
  JytValue *input = jyt_llvm_string_range_value(nul, 3);
  JytValue *converted = jyt_llvm_to_s_borrowed_value(input);
  assert(converted != input && converted->kind == JYT_STRING && jyt_string_value_length(converted) == 3);
  long nul_errors = jyt_runtime_error_count();
  JytValue *nul_exists = jyt_llvm_path_exists_value(input);
  assert(nul_exists->kind == JYT_NIL);
  release(nul_exists);
  assert(jyt_runtime_error_count() == nul_errors + 1);
  release(input);
  assert(!memcmp(jyt_string_value_data(converted), nul, 3));
  release(converted);

  JytValue zero = jyt_int(0), nil = jyt_nil();
  converted = jyt_llvm_to_s_borrowed_value(&zero); equal_text(converted, "0"); release(converted);
  converted = jyt_llvm_to_s_borrowed_value(&nil); equal_text(converted, "nil"); release(converted);

  /* path_exists: borrows path string and returns owned Bool. */
  JytValue self = jyt_string(argv[0]);
  JytValue *exists = jyt_llvm_path_exists_value(&self);
  assert(exists->kind == JYT_BOOL && exists->as.bool_value);
  equal_text(&self, argv[0]);
  jyt_value_release(self);
  assert(exists->kind == JYT_BOOL && exists->as.bool_value);
  release(exists);

  const char *tmp_root = getenv("TMPDIR");
  if (!tmp_root || !tmp_root[0]) tmp_root = "/tmp";
  char probe_file[512];
  snprintf(probe_file, sizeof(probe_file), "%s/hey-core-adapter-exists-XXXXXX", tmp_root);
  int probe_fd = mkstemp(probe_file);
  assert(probe_fd >= 0 && write(probe_fd, "ok\n", 3) == 3 && close(probe_fd) == 0);
  JytValue probe_path = jyt_string(probe_file);
  exists = jyt_llvm_path_exists_value(&probe_path);
  assert(exists->kind == JYT_BOOL && exists->as.bool_value);
  release(exists);
  assert(unlink(probe_file) == 0);
  exists = jyt_llvm_path_exists_value(&probe_path);
  assert(exists->kind == JYT_BOOL && !exists->as.bool_value);
  release(exists);
  equal_text(&probe_path, probe_file);
  jyt_value_release(probe_path);

  /* shape_id (t522314678_a1), shape (t499374374_a1), put, and map_increment:
   * borrow boxed inputs and return owned boxed results backed by small-heap storage. */
  JytValue *seed = jyt_llvm_json_object_literal_seed_value(2);
  JytValue key_a = jyt_string("alpha_key_longer_than_short"), val_a = jyt_int(10);
  JytValue key_b = jyt_string("beta_key_longer_than_short"), val_b = jyt_int(20);
  JytValue *rec1 = jyt_llvm_json_put_value(seed, &key_a, &val_a);
  release(seed);
  JytValue *rec2 = jyt_llvm_json_put_value(rec1, &key_b, &val_b);
  release(rec1);
  JytValue delta = jyt_int(5);
  JytValue *rec3 = jyt_llvm_map_increment_value(rec2, &key_a, &delta);
  release(rec2);
  JytValue got_a = field_get(rec3, "alpha_key_longer_than_short");
  assert(got_a.kind == JYT_INT && got_a.as.int_value == 15);
  jyt_value_release(got_a);
  equal_text(&key_a, "alpha_key_longer_than_short");
  equal_text(&key_b, "beta_key_longer_than_short");
  jyt_value_release(key_a);
  jyt_value_release(key_b);

  JytValue *sid = jyt_llvm_shape_id_value(rec3);
  assert(sid->kind == JYT_INT && sid->as.int_value > 0);
  long expected_sid = sid->as.int_value;
  release(sid);

  JytValue *shape_box = jyt_llvm_shape_value(rec3);
  assert(shape_box->kind == JYT_JSON);
  release(rec3);
  JytValue shape_id_field = field_get(shape_box, "id");
  JytValue shape_arity_field = field_get(shape_box, "arity");
  JytValue shape_kind_field = field_get(shape_box, "kind");
  assert(shape_id_field.kind == JYT_INT && shape_id_field.as.int_value == expected_sid);
  assert(shape_arity_field.kind == JYT_INT && shape_arity_field.as.int_value == 2);
  equal_text(&shape_kind_field, "map");
  jyt_value_release(shape_id_field);
  jyt_value_release(shape_arity_field);
  jyt_value_release(shape_kind_field);
  release(shape_box);

  /* Owned result box + small-allocator string backing negative-control probe. */
  const char *digest_hex = "76fe3925c7167317f2df68454339f5ec3650e4062178b4f2be219b105a507907";
  JytValue *source_box = jyt_llvm_string_range_value(digest_hex, 64);
  JytValue *owned_str_box = jyt_llvm_to_s_borrowed_value(source_box);
  release(source_box);
  equal_text(owned_str_box, digest_hex);
  if (getenv("HEY_CORE_TEST_LEAK_PAYLOAD")) (void)jyt_value_clone(*owned_str_box);
  if (!getenv("HEY_CORE_TEST_LEAK_RESULT")) release(owned_str_box);

  /* process_tree: zero-arg adapter returns owned runtime snapshot. */
  JytValue *ptree = jyt_llvm_process_tree_value();
  assert(ptree->kind == JYT_JSON);
  JytValue sched = field_get(ptree, "scheduler");
  assert(sched.kind == JYT_JSON);
  jyt_value_release(sched);
  release(ptree);

  /* parse_int structured ABI borrows input string cleanly. */
  JytValue digits = jyt_string("42");
  assert(jyt_llvm_parse_int_value_i64(&digits) == 42);
  equal_text(&digits, "42");
  jyt_value_release(digits);

  /* div: whole-number division truncating toward zero; canonical
   * core reports a zero divisor or non-integer operand and yields 0. */
  JytValue dividend = jyt_int(-7), divisor = jyt_int(2), zero_divisor = jyt_int(0), text_operand = jyt_string("7");
  JytValue *quotient = jyt_llvm_div_builtin_value(&dividend, &divisor);
  assert(quotient->kind == JYT_INT && quotient->as.int_value == -3);
  release(quotient);
  long div_errors = jyt_runtime_error_count();
  quotient = jyt_llvm_div_builtin_value(&dividend, &zero_divisor);
  assert(quotient->kind == JYT_INT && quotient->as.int_value == 0);
  release(quotient);
  quotient = jyt_llvm_div_builtin_value(&text_operand, &divisor);
  assert(quotient->kind == JYT_INT && quotient->as.int_value == 0);
  release(quotient);
  assert(jyt_runtime_error_count() == div_errors + 2);
  assert(dividend.kind == JYT_INT && dividend.as.int_value == -7 && divisor.as.int_value == 2);
  equal_text(&text_operand, "7");
  jyt_value_release(text_operand);

  /* Native facade: open, nonblocking call, blocking call and close of a real
   * extension library, plus refusal results and tombstone owner verification. */
  const char *extension_path = getenv("HEY_CORE_ADAPTER_EXTENSION");
  assert(extension_path && extension_path[0]);
  JytValue library = jyt_string(extension_path), descriptor = jyt_string("hey_core_adapter_extension");
  JytValue loaded = jyt_native_open_builtin(jyt_value_clone(library), jyt_value_clone(descriptor));
  JytValue loaded_ok = field_get(&loaded, "ok");
  assert(loaded_ok.kind == JYT_BOOL && loaded_ok.as.bool_value);
  jyt_value_release(loaded_ok);
  JytValue native_status = field_get(&loaded, "value");
  JytValue native_handle = field_get(&native_status, "handle");
  assert(native_handle.kind == JYT_INT && native_handle.as.int_value > 0);
  jyt_value_release(native_status);
  jyt_value_release(loaded);

  JytValue add_name = jyt_string("add"), wait_name = jyt_string("wait_add");
  JytJsonArray *ops_arr = jyt_json_array_new();
  jyt_json_array_append_take(ops_arr, jyt_int(2));
  jyt_json_array_append_take(ops_arr, jyt_int(3));
  JytValue operands = jyt_json_array_value_take(ops_arr);

  JytValue added = jyt_native_call_builtin(native_handle, jyt_value_clone(add_name), jyt_value_clone(operands), jyt_bool(0));
  JytValue added_value = field_get(&added, "value");
  assert(added_value.kind == JYT_INT && added_value.as.int_value == 5);
  jyt_value_release(added_value);
  jyt_value_release(added);

  JytValue refused = jyt_native_call_builtin(native_handle, jyt_value_clone(wait_name), jyt_value_clone(operands), jyt_bool(0));
  JytValue refused_code = field_get(&refused, "code");
  equal_text(&refused_code, "native_call_blocking");
  jyt_value_release(refused_code);
  jyt_value_release(refused);

  JytValue waited = jyt_native_call_builtin(native_handle, jyt_value_clone(wait_name), jyt_value_clone(operands), jyt_bool(1));
  JytValue waited_value = field_get(&waited, "value");
  assert(waited_value.kind == JYT_INT && waited_value.as.int_value == 105);
  jyt_value_release(waited_value);
  jyt_value_release(waited);

  equal_text(&add_name, "add");
  equal_text(&wait_name, "wait_add");
  JytNativeLoadedExtension *native_entry = hey_native_find(native_handle.as.int_value);
  JytValue unloaded = jyt_native_close_builtin(native_handle);
  JytValue unloaded_ok = field_get(&unloaded, "ok");
  assert(unloaded_ok.kind == JYT_BOOL && unloaded_ok.as.bool_value);
  jyt_value_release(unloaded_ok);
  jyt_value_release(unloaded);
  remember_closed_native(native_entry, native_handle.as.int_value);

  JytValue reclosed = jyt_native_close_builtin(native_handle);
  JytValue reclosed_code = field_get(&reclosed, "code");
  equal_text(&reclosed_code, "native_handle_closed");
  jyt_value_release(reclosed_code);
  jyt_value_release(reclosed);

  JytValue stale = jyt_native_call_builtin(native_handle, jyt_value_clone(add_name), jyt_value_clone(operands), jyt_bool(1));
  JytValue stale_code = field_get(&stale, "code");
  equal_text(&stale_code, "native_handle_closed");
  jyt_value_release(stale_code);
  jyt_value_release(stale);

  JytValue missing_library = jyt_string("/nonexistent/hey-core-adapter-missing.so");
  JytValue missing = jyt_native_open_builtin(jyt_value_clone(missing_library), jyt_value_clone(descriptor));
  JytValue missing_code = field_get(&missing, "code");
  equal_text(&missing_code, "native_open_failed");
  jyt_value_release(missing_code);
  jyt_value_release(missing);
  equal_text(&library, extension_path);
  equal_text(&descriptor, "hey_core_adapter_extension");

  /* Repeated opens/closes must retire every payload and retain only each actual
   * closed entry required by the lock-free reader lifetime policy. */
  for (int i = 0; i < 2; i++) {
    JytValue again = jyt_native_open_builtin(jyt_value_clone(library), jyt_value_clone(descriptor));
    JytValue status = field_get(&again, "value");
    JytValue handle = field_get(&status, "handle");
    assert(handle.kind == JYT_INT);
    JytNativeLoadedExtension *entry = hey_native_find(handle.as.int_value);
    JytValue closed = jyt_native_close_builtin(handle);
    JytValue ok = field_get(&closed, "ok");
    assert(ok.kind == JYT_BOOL && ok.as.bool_value);
    remember_closed_native(entry, handle.as.int_value);
    jyt_value_release(ok);
    jyt_value_release(closed);
    jyt_value_release(status);
    jyt_value_release(again);
  }
  jyt_value_release(library);
  jyt_value_release(descriptor);
  jyt_value_release(missing_library);
  jyt_value_release(add_name);
  jyt_value_release(wait_name);
  jyt_value_release(operands);
  jyt_runtime_clear_error();
  jyt_runtime_shutdown();
  puts("PASS: numeric runtime core adapters preserve canonical semantics and borrowing");
  return 0;
}
