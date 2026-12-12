/* Regression for per-class accounting when a live block changes class between allocation and release:
 *   1. a shaped record unshaped in place (allocated in its shaped class, released as a general header);
 *   2. an inline String backing grown past its class (moved, never realloc'd, since a page block is not malloc's).
 * The small block pages know each block's class, so after balanced cycles every class must hold the same
 * number of live blocks it started with, and a grown backing keeps its bytes. */
#include "../../runtime/jyt_runtime_bundle.c"

#include <stdio.h>

#define CYCLES 64

static int same_counts(const char *label, const size_t *before) {
  size_t after[JYT_SMALL_CLASSES];
  jyt_small_debug_live(after);
  int ok = 1;
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
    if (after[c] != before[c]) {
      printf("small_cache_accounting=RED case=%s class_bytes=%zu before=%zu after=%zu\n", label,
             jyt_small_class_bytes(c), before[c], after[c]);
      ok = 0;
    }
  }
  return ok;
}

int main(void) {
  static const char *const keys[] = {"word", "freq"};
  size_t before[JYT_SMALL_CLASSES];
  int ok = 1;
  jyt_runtime_init();
  if (!jyt_box_pool_current(1)) { puts("small_cache_accounting=SKIP reason=cache-off"); return 0; }

  JytValue *warm = jyt_llvm_json_record_seed_value(keys, 2);
  jyt_llvm_release_value_ptr(warm);

  jyt_small_debug_live(before);
  for (int i = 0; i < CYCLES; i++) {
    JytValue *record = jyt_llvm_json_record_seed_value(keys, 2);
    jyt_json_object_unshape(record->as.json_value);
    jyt_llvm_release_value_ptr(record);
  }
  ok &= same_counts("record-unshape", before);

  jyt_small_debug_live(before);
  for (int i = 0; i < CYCLES; i++) {
    JytStringBacking *backing = jyt_string_backing_new_owned("abc", 3);
    backing = jyt_string_backing_grow(backing, 100);
    if (memcmp(backing->base, "abc", 4) != 0) { puts("small_cache_accounting=RED case=backing-grow bytes-lost"); ok = 0; }
    jyt_string_backing_release(backing);
  }
  ok &= same_counts("backing-realloc-grow", before);

  jyt_runtime_shutdown();
  if (!ok) return 1;
  puts("small_cache_accounting=PASS cases=2");
  return 0;
}
