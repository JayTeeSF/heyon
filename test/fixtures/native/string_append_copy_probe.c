/* Test-only runtime compilation replaces memcpy/memmove/realloc with these
 * wrappers. Count actual explicit copies and reallocations which move a block.
 * The ordinary runtime/native instruction measurements use an unwrapped object. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <malloc/malloc.h>
#define APPEND_USABLE(p) malloc_size(p)
#else
#include <malloc.h>
#define APPEND_USABLE(p) malloc_usable_size(p)
#endif
static unsigned long long explicit_copied_bytes, moving_realloc_capacity_bytes;
static unsigned long long backings_created, backings_retired;
void hey_append_probe_backing_created(const void *backing) { (void)backing; backings_created++; }
void hey_append_probe_backing_retired(const void *backing) { (void)backing; backings_retired++; }
unsigned long long hey_append_probe_backings_created(void) { return backings_created; }
unsigned long long hey_append_probe_backings_retired(void) { return backings_retired; }
long long hey_append_probe_backings_live(void) { return (long long)backings_created - (long long)backings_retired; }
void *hey_append_probe_memcpy(void *to, const void *from, size_t length) {
  explicit_copied_bytes += length;
  return memcpy(to, from, length);
}
void *hey_append_probe_memmove(void *to, const void *from, size_t length) {
  explicit_copied_bytes += length;
  return memmove(to, from, length);
}
void *hey_append_probe_realloc(void *old, size_t length) {
  size_t previous = old ? APPEND_USABLE(old) : 0;
  uintptr_t address = (uintptr_t)old;
  void *result = realloc(old, length);
  if (result && (uintptr_t)result != address)
    moving_realloc_capacity_bytes += previous < length ? previous : length;
  return result;
}
unsigned long long hey_append_probe_copied_bytes(void) { return explicit_copied_bytes + moving_realloc_capacity_bytes; }
unsigned long long hey_append_probe_explicit_bytes(void) { return explicit_copied_bytes; }
unsigned long long hey_append_probe_realloc_capacity_bytes(void) { return moving_realloc_capacity_bytes; }
