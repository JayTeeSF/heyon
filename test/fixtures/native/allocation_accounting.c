/* Test-only exact accounting for allocations made by hey_runtime.c.
 * Compile that translation unit with malloc/calloc/realloc/free redirected
 * here; link this translation unit without those defines. No production hook.
 */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <pthread.h>

#define SLOT_COUNT (1u << 20)
#define TOMBSTONE ((uintptr_t)1)
/* Keep address identities as integers. realloc ends the old allocation's
 * lifetime even when the returned address is unchanged. */
typedef struct { uintptr_t address; size_t size; } Allocation;
static Allocation slots[SLOT_COUNT];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static size_t outstanding, bytes, allocations;
#ifdef HEY_TEST_ALLOCATION_OWNER
/* Optional test-only callback: a fixture must prove the exact retained pointer
 * through its real runtime owner. Default ledger users retain total-live accounting. */
extern int hey_test_allocation_has_owner(uintptr_t address, size_t size);
extern void hey_test_report_owned_storage(void);
#endif

static size_t slot_for(uintptr_t address, int insert) {
  size_t index = (address >> 4) % SLOT_COUNT, first = index;
  size_t tombstone = SLOT_COUNT;
  do {
    if (slots[index].address == address) return index;
    if (slots[index].address == TOMBSTONE && tombstone == SLOT_COUNT) tombstone = index;
    if (!slots[index].address) return insert && tombstone != SLOT_COUNT ? tombstone : index;
    index = (index + 1) % SLOT_COUNT;
  } while (index != first);
  if (insert && tombstone != SLOT_COUNT) return tombstone;
  fputs("allocation accounting table exhausted\n", stderr);
  abort();
}
static void add(void *pointer, size_t size) {
  if (!pointer) return;
  uintptr_t address = (uintptr_t)pointer;
  size_t index = slot_for(address, 1);
  if (slots[index].address == address) {
    fputs("allocation accounting duplicate live pointer\n", stderr);
    abort();
  }
  slots[index] = (Allocation){address, size};
  outstanding++; bytes += size; allocations++;
}
static void remove_address(uintptr_t address) {
  if (!address) return;
  size_t index = slot_for(address, 0);
  /* Uninstrumented companion objects/libc may provide an allocation. */
  if (slots[index].address != address) return;
  outstanding--; bytes -= slots[index].size;
  slots[index] = (Allocation){TOMBSTONE, 0};
}
void *hey_test_malloc(size_t size) {
  void *pointer = malloc(size);
  pthread_mutex_lock(&lock); add(pointer, size); pthread_mutex_unlock(&lock);
  return pointer;
}
void *hey_test_calloc(size_t count, size_t size) {
  void *pointer = calloc(count, size);
  pthread_mutex_lock(&lock); add(pointer, count * size); pthread_mutex_unlock(&lock);
  return pointer;
}
void *hey_test_realloc(void *old, size_t size) {
  uintptr_t old_address = (uintptr_t)old;
  pthread_mutex_lock(&lock);
  void *pointer = realloc(old, size);
  if (pointer || !size) { remove_address(old_address); add(pointer, size); }
  pthread_mutex_unlock(&lock);
  return pointer;
}
void hey_test_free(void *pointer) {
  pthread_mutex_lock(&lock); remove_address((uintptr_t)pointer); pthread_mutex_unlock(&lock);
  free(pointer);
}
static void report(void) {
  size_t unowned = outstanding, unowned_bytes = bytes;
#ifdef HEY_TEST_ALLOCATION_OWNER
  size_t retained = 0, retained_bytes = 0;
  for (size_t i = 0; i < SLOT_COUNT; i++) {
    if (slots[i].address > TOMBSTONE && hey_test_allocation_has_owner(slots[i].address, slots[i].size)) {
      retained++; retained_bytes += slots[i].size;
    }
  }
  unowned -= retained; unowned_bytes -= retained_bytes;
  hey_test_report_owned_storage();
  fprintf(stderr, "RETAINED_OWNER_ALLOCATIONS %zu %zu\n", retained, retained_bytes);
#endif
  fprintf(stderr, "DIFF_ALLOCATIONS %zu %zu %zu\n", unowned, unowned_bytes, allocations);
}
__attribute__((constructor)) static void install_report(void) { atexit(report); }
