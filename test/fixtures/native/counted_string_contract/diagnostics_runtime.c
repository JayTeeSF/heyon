#include "../../../../runtime/hey_runtime_bundle.c"
/* Test-only delegate uses the actual box allocation owner. */
HeyValue *diagnostic_probe_box(HeyValue value) { return hey_llvm_box_value(value); }
/* Emulate the POSIX detach-before-callback step, then call the actual owner
 * destructor. Deterministically exercises another destructor raising afterward. */
void diagnostic_probe_destructor_then_error(void) {
  hey_runtime_error_range("old",3);
  void *buffer = pthread_getspecific(hey_error_key);
  if (!buffer || pthread_setspecific(hey_error_key,NULL) != 0) abort();
  hey_error_buffer_destroy(buffer);
  hey_runtime_error_range("A\0B",3);
}
/* Exact retained allocator metadata, using the existing allocation ledger's
 * owner callback. Runtime small heaps are never freed; published bitmap slots
 * remain authoritative. Neither policy permits retaining any live payload. */
int hey_test_allocation_has_owner(uintptr_t address, size_t size) {
  for (HeySmallHeap *heap = hey_small_free_heaps; heap; heap = heap->next_free)
    if (address == (uintptr_t)heap) return size == sizeof(*heap);
  for (size_t i = 0; i < sizeof(hey_small_map) / sizeof(hey_small_map[0]); i++)
    if (address == (uintptr_t)atomic_load(&hey_small_map[i])) return size == ((size_t)1 << 13);
  return 0;
}
void hey_test_report_owned_storage(void) {
  size_t live = 0;
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++)
    for (HeySmallPage *page = hey_small_abandoned[c]; page; page = page->next) live += page->used;
  for (HeySmallPage *page = hey_small_pool; page; page = page->next) live += page->used;
  for (HeySmallHeap *heap = hey_small_free_heaps; heap; heap = heap->next_free)
    for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++)
      if (heap->current[c] != &hey_small_empty_page || heap->available[c] || heap->full[c]) abort();
  fprintf(stderr, "DIAGNOSTIC_SMALL_LIVE %zu\n", live);
}
