/* Test-only lifecycle delegate appended after the exact Runtime source.
 * It invokes the real pool owner; no pooling switches or allocation exemptions. */
size_t hey_callback_test_pool_count(void) {
  if (!hey_box_pool_ready) { fputs("pool must remain enabled\n", stderr); abort(); }
  HeyBoxPool *pool = hey_box_pool_current(0);
  if (!pool) return 0;
  unsigned int count = 0;
  for (HeyValue *cell = pool->head; cell; cell = (HeyValue *)(void *)cell->as.array_value) {
    if (++count > HEY_BOX_POOL_CAP) { fputs("pool cycle or bound violation\n", stderr); abort(); }
  }
  if (count != pool->count) { fputs("pool owner count mismatch\n", stderr); abort(); }
  return count;
}
size_t hey_callback_test_pool_drain(void) {
  size_t count = hey_callback_test_pool_count();
  hey_box_pool_drain(hey_box_pool_current(0));
  if (hey_callback_test_pool_count()) abort();
  return count;
}
void hey_callback_test_counts(unsigned long long *made, unsigned long long *retired) {
  if (!hey_alloc_stats_enabled) { fputs("real box statistics required\n", stderr); abort(); }
  *made = hey_alloc_shard_total(HEY_SHARD_BOXES_MADE);
  *retired = hey_alloc_shard_total(HEY_SHARD_BOXES_RETIRED);
}

int hey_callback_test_storage_contract(void) {
  const char bytes[3] = {'a', 0, 'b'};
  HeyValue *first = hey_runtime_box_value(hey_string_from_range(bytes, sizeof bytes));
  if (!first || first->box_refs != 0 || first->kind != HEY_STRING || first->as.str.length != sizeof bytes || memcmp(first->as.string_value, bytes, sizeof bytes)) return 0;
  HeyValue *copy = hey_llvm_value_clone_ptr(first);
  if (!copy || copy == first || copy->box_refs != 0 || copy->kind != HEY_STRING || copy->as.str.length != sizeof bytes || memcmp(copy->as.string_value, bytes, sizeof bytes)) return 0;
  hey_llvm_release_value_ptr(copy);
  hey_llvm_release_value_ptr(first);
  HeyValue *reused = hey_runtime_box_value(hey_int(73));
  int okay = reused == first && reused->box_refs == 0 && reused->kind == HEY_INT && reused->as.int_value == 73;
  hey_llvm_release_value_ptr(reused);
  return okay;
}
