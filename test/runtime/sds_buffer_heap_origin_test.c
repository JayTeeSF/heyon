/* Regression for heap-SDS construction retaining stale region metadata.
 * The allocator poisons exactly the next SDS header to model arbitrary malloc
 * contents, then the real buffer initializer/finalizer must establish heap ownership. */
#include <stddef.h>
#include <stdlib.h>
static int poison_next_sds_header;
static void *hey_test_malloc(size_t size);
#define malloc hey_test_malloc
#include "../../runtime/hey_runtime_bundle.c"
#undef malloc

#include <assert.h>

static void *hey_test_malloc(size_t size) {
  void *memory = malloc(size);
  if (poison_next_sds_header && size == sizeof(HeyStringBacking) + 128) {
    HeyStringBacking *backing = (HeyStringBacking *)memory;
    backing->cap_origin = HEY_STRING_REGION_MASK;
    poison_next_sds_header = 0;
  }
  return memory;
}

int main(void) {
  static const char text[] = "canonical cache JSON survives aliases";
  hey_runtime_init();

  for (int i = 0; i < 128; ++i) {
    HeyBuffer buffer;
    poison_next_sds_header = 1;
    hey_buffer_init_sds(&buffer);
    assert(poison_next_sds_header == 0);
    memcpy(buffer.data, text, sizeof(text) - 1);
    buffer.length = sizeof(text) - 1;

    char *sds = hey_buffer_finish_sds(&buffer);
    HeyStringBacking *backing = hey_sds_header(sds);
    assert(backing->base == sds);
    assert(backing->length == sizeof(text) - 1);
    assert(hey_string_backing_capacity(backing) == 127);
    assert(!hey_string_backing_in_region(backing));

    HeyValue first = hey_sds_value(sds);
    HeyValue alias = hey_value_clone(first);
    assert(atomic_load(&backing->refs) == 3);
    hey_value_release(first);
    assert(hey_string_value_compare_cstr(&alias, text) == 0);
    hey_value_release(alias);
    hey_sds_release(sds);
  }

  hey_runtime_shutdown();
  puts("sds_buffer_heap_origin=PASS iterations=128 poisoned-header=cleared aliases=released");
  return 0;
}
