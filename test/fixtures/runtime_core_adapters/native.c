/* Test-only visibility into the real retained owners. This translation unit
 * replaces the separately compiled runtime object; no production API is added. */
#include "../../../runtime/hey_runtime_bundle.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static void release(HeyValue *value) { hey_llvm_release_value_ptr(value); }
static void equal_text(const HeyValue *value, const char *text) {
  assert(value && value->kind == HEY_STRING);
  assert(hey_string_value_length(value) == strlen(text));
  assert(!memcmp(hey_string_value_data(value), text, strlen(text)));
}

static HeyValue field_get(const HeyValue *object, const char *key) {
  assert(object && object->kind == HEY_JSON);
  return hey_json_get_key(hey_value_clone(*object), key);
}

typedef struct { HeyNativeLoadedExtension *entry; long handle; } ClosedNative;
static ClosedNative closed_native[3];
static size_t closed_native_count;
static int native_entry_closed(HeyNativeLoadedExtension *entry, long handle) {
  if (entry->handle_id != handle || !atomic_load(&entry->closing) || atomic_load(&entry->active_calls) ||
      entry->module || entry->path || entry->descriptor_symbol) return 0;
  for (HeyNativeLoadedExtension *live = atomic_load(&hey_native_registry); live; live = atomic_load(&live->next))
    if (live == entry) return 0;
  return 1;
}
static void remember_closed_native(HeyNativeLoadedExtension *entry, long handle) {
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
  for (HeySmallHeap *heap = hey_small_free_heaps; heap; heap = heap->next_free)
    if (address == (uintptr_t)heap) return size == sizeof(*heap);
  for (size_t i = 0; i < sizeof(hey_small_map) / sizeof(hey_small_map[0]); i++)
    if (address == (uintptr_t)atomic_load(&hey_small_map[i])) return 1;
  if (hey_costs.cache_path && address == (uintptr_t)hey_costs.cache_path)
    return size > strlen(hey_costs.cache_path);
  return 0;
}
void hey_test_report_owned_storage(void) {
  size_t live_blocks = 0;
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++)
    for (HeySmallPage *page = hey_small_abandoned[c]; page; page = page->next) live_blocks += page->used;
  for (HeySmallPage *page = hey_small_pool; page; page = page->next) live_blocks += page->used;
  for (HeySmallHeap *heap = hey_small_free_heaps; heap; heap = heap->next_free)
    for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) {
      assert(heap->current[c] == &hey_small_empty_page && !heap->available[c] && !heap->full[c]);
    }
  fprintf(stderr, "CORE_SMALL_LIVE %zu\nCORE_NATIVE_TOMBSTONES %zu\n", live_blocks, closed_native_count);
}

int main(int argc, char **argv) {
  hey_runtime_init();
  HeyValue wrong = hey_string("1"), divisor_two = hey_int(2);
  if (argc == 2 && !strcmp(argv[1], "--invalid")) {
    /* Outside diagnostic recovery the canonical validator exits 70. */
    release(hey_llvm_div_builtin_value(&wrong, &divisor_two));
    return 2;
  }
  if (argc == 2 && !strcmp(argv[1], "--invalid-whitespace")) {
    /* Spaced input is invalid under the whole-token parse_int contract. */
    HeyValue spaced = hey_string(" 42 ");
    (void)hey_llvm_parse_int_value_i64(&spaced);
    return 2;
  }
  hey_value_release(wrong);

  atomic_store_explicit(&hey_count_errors, 1, memory_order_relaxed);

  /* Embedded-NUL string conversion borrows without corrupting or consuming. */
  const char nul[] = {'A', '\0', 'B'};
  HeyValue *input = hey_llvm_string_range_value(nul, 3);
  HeyValue *converted = hey_llvm_to_s_borrowed_value(input);
  assert(converted != input && converted->kind == HEY_STRING && hey_string_value_length(converted) == 3);
  long nul_errors = hey_runtime_error_count();
  HeyValue *nul_exists = hey_llvm_path_exists_value(input);
  assert(nul_exists->kind == HEY_NIL);
  release(nul_exists);
  assert(hey_runtime_error_count() == nul_errors + 1);
  release(input);
  assert(!memcmp(hey_string_value_data(converted), nul, 3));
  release(converted);

  HeyValue zero = hey_int(0), nil = hey_nil();
  converted = hey_llvm_to_s_borrowed_value(&zero); equal_text(converted, "0"); release(converted);
  converted = hey_llvm_to_s_borrowed_value(&nil); equal_text(converted, "nil"); release(converted);

  /* path_exists: borrows path string and returns owned Bool. */
  HeyValue self = hey_string(argv[0]);
  HeyValue *exists = hey_llvm_path_exists_value(&self);
  assert(exists->kind == HEY_BOOL && exists->as.bool_value);
  equal_text(&self, argv[0]);
  hey_value_release(self);
  assert(exists->kind == HEY_BOOL && exists->as.bool_value);
  release(exists);

  const char *tmp_root = getenv("TMPDIR");
  if (!tmp_root || !tmp_root[0]) tmp_root = "/tmp";
  char probe_file[512];
  snprintf(probe_file, sizeof(probe_file), "%s/hey-core-adapter-exists-XXXXXX", tmp_root);
  int probe_fd = mkstemp(probe_file);
  assert(probe_fd >= 0 && write(probe_fd, "ok\n", 3) == 3 && close(probe_fd) == 0);
  HeyValue probe_path = hey_string(probe_file);
  exists = hey_llvm_path_exists_value(&probe_path);
  assert(exists->kind == HEY_BOOL && exists->as.bool_value);
  release(exists);
  assert(unlink(probe_file) == 0);
  exists = hey_llvm_path_exists_value(&probe_path);
  assert(exists->kind == HEY_BOOL && !exists->as.bool_value);
  release(exists);
  equal_text(&probe_path, probe_file);
  hey_value_release(probe_path);

  /* shape_id (t522314678_a1), shape (t499374374_a1), put, and map_increment:
   * borrow boxed inputs and return owned boxed results backed by small-heap storage. */
  HeyValue *seed = hey_llvm_json_object_literal_seed_value(2);
  HeyValue key_a = hey_string("alpha_key_longer_than_short"), val_a = hey_int(10);
  HeyValue key_b = hey_string("beta_key_longer_than_short"), val_b = hey_int(20);
  HeyValue *rec1 = hey_llvm_json_put_value(seed, &key_a, &val_a);
  release(seed);
  HeyValue *rec2 = hey_llvm_json_put_value(rec1, &key_b, &val_b);
  release(rec1);
  HeyValue delta = hey_int(5);
  HeyValue *rec3 = hey_llvm_map_increment_value(rec2, &key_a, &delta);
  release(rec2);
  HeyValue got_a = field_get(rec3, "alpha_key_longer_than_short");
  assert(got_a.kind == HEY_INT && got_a.as.int_value == 15);
  hey_value_release(got_a);
  equal_text(&key_a, "alpha_key_longer_than_short");
  equal_text(&key_b, "beta_key_longer_than_short");
  hey_value_release(key_a);
  hey_value_release(key_b);

  HeyValue *sid = hey_llvm_shape_id_value(rec3);
  assert(sid->kind == HEY_INT && sid->as.int_value > 0);
  long expected_sid = sid->as.int_value;
  release(sid);

  HeyValue *shape_box = hey_llvm_shape_value(rec3);
  assert(shape_box->kind == HEY_JSON);
  release(rec3);
  HeyValue shape_id_field = field_get(shape_box, "id");
  HeyValue shape_arity_field = field_get(shape_box, "arity");
  HeyValue shape_kind_field = field_get(shape_box, "kind");
  assert(shape_id_field.kind == HEY_INT && shape_id_field.as.int_value == expected_sid);
  assert(shape_arity_field.kind == HEY_INT && shape_arity_field.as.int_value == 2);
  equal_text(&shape_kind_field, "map");
  hey_value_release(shape_id_field);
  hey_value_release(shape_arity_field);
  hey_value_release(shape_kind_field);
  release(shape_box);

  /* Owned result box + small-allocator string backing negative-control probe. */
  const char *digest_hex = "76fe3925c7167317f2df68454339f5ec3650e4062178b4f2be219b105a507907";
  HeyValue *source_box = hey_llvm_string_range_value(digest_hex, 64);
  HeyValue *owned_str_box = hey_llvm_to_s_borrowed_value(source_box);
  release(source_box);
  equal_text(owned_str_box, digest_hex);
  if (getenv("HEY_CORE_TEST_LEAK_PAYLOAD")) (void)hey_value_clone(*owned_str_box);
  if (!getenv("HEY_CORE_TEST_LEAK_RESULT")) release(owned_str_box);

  /* process_tree: zero-arg adapter returns owned runtime snapshot. */
  HeyValue *ptree = hey_llvm_process_tree_value();
  assert(ptree->kind == HEY_JSON);
  HeyValue sched = field_get(ptree, "scheduler");
  assert(sched.kind == HEY_JSON);
  hey_value_release(sched);
  release(ptree);

  /* parse_int structured ABI borrows input string cleanly. */
  HeyValue digits = hey_string("42");
  assert(hey_llvm_parse_int_value_i64(&digits) == 42);
  equal_text(&digits, "42");
  hey_value_release(digits);

  /* div: whole-number division truncating toward zero; canonical
   * core reports a zero divisor or non-integer operand and yields 0. */
  HeyValue dividend = hey_int(-7), divisor = hey_int(2), zero_divisor = hey_int(0), text_operand = hey_string("7");
  HeyValue *quotient = hey_llvm_div_builtin_value(&dividend, &divisor);
  assert(quotient->kind == HEY_INT && quotient->as.int_value == -3);
  release(quotient);
  long div_errors = hey_runtime_error_count();
  quotient = hey_llvm_div_builtin_value(&dividend, &zero_divisor);
  assert(quotient->kind == HEY_INT && quotient->as.int_value == 0);
  release(quotient);
  quotient = hey_llvm_div_builtin_value(&text_operand, &divisor);
  assert(quotient->kind == HEY_INT && quotient->as.int_value == 0);
  release(quotient);
  assert(hey_runtime_error_count() == div_errors + 2);
  assert(dividend.kind == HEY_INT && dividend.as.int_value == -7 && divisor.as.int_value == 2);
  equal_text(&text_operand, "7");
  hey_value_release(text_operand);

  /* Native facade: open, nonblocking call, blocking call and close of a real
   * extension library, plus refusal results and tombstone owner verification. */
  const char *extension_path = getenv("HEY_CORE_ADAPTER_EXTENSION");
  assert(extension_path && extension_path[0]);
  HeyValue library = hey_string(extension_path), descriptor = hey_string("hey_core_adapter_extension");
  HeyValue loaded = hey_native_open_builtin(hey_value_clone(library), hey_value_clone(descriptor));
  HeyValue loaded_ok = field_get(&loaded, "ok");
  assert(loaded_ok.kind == HEY_BOOL && loaded_ok.as.bool_value);
  hey_value_release(loaded_ok);
  HeyValue native_status = field_get(&loaded, "value");
  HeyValue native_handle = field_get(&native_status, "handle");
  assert(native_handle.kind == HEY_INT && native_handle.as.int_value > 0);
  hey_value_release(native_status);
  hey_value_release(loaded);

  HeyValue add_name = hey_string("add"), wait_name = hey_string("wait_add");
  HeyJsonArray *ops_arr = hey_json_array_new();
  hey_json_array_append_take(ops_arr, hey_int(2));
  hey_json_array_append_take(ops_arr, hey_int(3));
  HeyValue operands = hey_json_array_value_take(ops_arr);

  HeyValue added = hey_native_call_builtin(native_handle, hey_value_clone(add_name), hey_value_clone(operands), hey_bool(0));
  HeyValue added_value = field_get(&added, "value");
  assert(added_value.kind == HEY_INT && added_value.as.int_value == 5);
  hey_value_release(added_value);
  hey_value_release(added);

  HeyValue refused = hey_native_call_builtin(native_handle, hey_value_clone(wait_name), hey_value_clone(operands), hey_bool(0));
  HeyValue refused_code = field_get(&refused, "code");
  equal_text(&refused_code, "native_call_blocking");
  hey_value_release(refused_code);
  hey_value_release(refused);

  HeyValue waited = hey_native_call_builtin(native_handle, hey_value_clone(wait_name), hey_value_clone(operands), hey_bool(1));
  HeyValue waited_value = field_get(&waited, "value");
  assert(waited_value.kind == HEY_INT && waited_value.as.int_value == 105);
  hey_value_release(waited_value);
  hey_value_release(waited);

  equal_text(&add_name, "add");
  equal_text(&wait_name, "wait_add");
  HeyNativeLoadedExtension *native_entry = hey_native_find(native_handle.as.int_value);
  HeyValue unloaded = hey_native_close_builtin(native_handle);
  HeyValue unloaded_ok = field_get(&unloaded, "ok");
  assert(unloaded_ok.kind == HEY_BOOL && unloaded_ok.as.bool_value);
  hey_value_release(unloaded_ok);
  hey_value_release(unloaded);
  remember_closed_native(native_entry, native_handle.as.int_value);

  HeyValue reclosed = hey_native_close_builtin(native_handle);
  HeyValue reclosed_code = field_get(&reclosed, "code");
  equal_text(&reclosed_code, "native_handle_closed");
  hey_value_release(reclosed_code);
  hey_value_release(reclosed);

  HeyValue stale = hey_native_call_builtin(native_handle, hey_value_clone(add_name), hey_value_clone(operands), hey_bool(1));
  HeyValue stale_code = field_get(&stale, "code");
  equal_text(&stale_code, "native_handle_closed");
  hey_value_release(stale_code);
  hey_value_release(stale);

  HeyValue missing_library = hey_string("/nonexistent/hey-core-adapter-missing.so");
  HeyValue missing = hey_native_open_builtin(hey_value_clone(missing_library), hey_value_clone(descriptor));
  HeyValue missing_code = field_get(&missing, "code");
  equal_text(&missing_code, "native_open_failed");
  hey_value_release(missing_code);
  hey_value_release(missing);
  equal_text(&library, extension_path);
  equal_text(&descriptor, "hey_core_adapter_extension");

  /* Repeated opens/closes must retire every payload and retain only each actual
   * closed entry required by the lock-free reader lifetime policy. */
  for (int i = 0; i < 2; i++) {
    HeyValue again = hey_native_open_builtin(hey_value_clone(library), hey_value_clone(descriptor));
    HeyValue status = field_get(&again, "value");
    HeyValue handle = field_get(&status, "handle");
    assert(handle.kind == HEY_INT);
    HeyNativeLoadedExtension *entry = hey_native_find(handle.as.int_value);
    HeyValue closed = hey_native_close_builtin(handle);
    HeyValue ok = field_get(&closed, "ok");
    assert(ok.kind == HEY_BOOL && ok.as.bool_value);
    remember_closed_native(entry, handle.as.int_value);
    hey_value_release(ok);
    hey_value_release(closed);
    hey_value_release(status);
    hey_value_release(again);
  }
  hey_value_release(library);
  hey_value_release(descriptor);
  hey_value_release(missing_library);
  hey_value_release(add_name);
  hey_value_release(wait_name);
  hey_value_release(operands);
  hey_runtime_clear_error();
  hey_runtime_shutdown();
  puts("PASS: numeric runtime core adapters preserve canonical semantics and borrowing");
  return 0;
}
