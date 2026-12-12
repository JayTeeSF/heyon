/* Regression for heap-SDS construction retaining stale region metadata.
 * The allocator poisons exactly the next SDS header to model arbitrary malloc
 * contents, then the real buffer initializer/finalizer must establish heap ownership. */
#include <stddef.h>
#include <stdlib.h>
static int poison_next_sds_header;
static void *hey_test_malloc(size_t size);
#define malloc hey_test_malloc
#include "../../runtime/jyt_runtime_bundle.c"
#undef malloc

#include <assert.h>

static void *hey_test_malloc(size_t size) {
  void *memory = malloc(size);
  if (poison_next_sds_header && size == sizeof(JytStringBacking) + 128) {
    JytStringBacking *backing = (JytStringBacking *)memory;
    backing->cap_origin = JYT_STRING_REGION_MASK;
    poison_next_sds_header = 0;
  }
  return memory;
}

int main(void) {
  static const char text[] = "canonical cache JSON survives aliases";
  jyt_runtime_init();

  for (int i = 0; i < 128; ++i) {
    JytBuffer buffer;
    poison_next_sds_header = 1;
    jyt_buffer_init_sds(&buffer);
    assert(poison_next_sds_header == 0);
    memcpy(buffer.data, text, sizeof(text) - 1);
    buffer.length = sizeof(text) - 1;

    char *sds = jyt_buffer_finish_sds(&buffer);
    JytStringBacking *backing = jyt_sds_header(sds);
    assert(backing->base == sds);
    assert(backing->length == sizeof(text) - 1);
    assert(jyt_string_backing_capacity(backing) == 127);
    assert(!jyt_string_backing_in_region(backing));

    JytValue first = jyt_sds_value(sds);
    JytValue alias = jyt_value_clone(first);
    assert(atomic_load(&backing->refs) == 3);
    jyt_value_release(first);
    assert(jyt_string_value_compare_cstr(&alias, text) == 0);
    jyt_value_release(alias);
    jyt_sds_release(sds);
  }

  jyt_runtime_shutdown();
  puts("sds_buffer_heap_origin=PASS iterations=128 poisoned-header=cleared aliases=released");
  return 0;
}
