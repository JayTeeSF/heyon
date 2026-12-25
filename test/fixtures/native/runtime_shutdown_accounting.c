/* Test-only runtime accounting with origin stacks at the shutdown boundary. */
#include <execinfo.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#define SLOT_COUNT (1u << 17)
#define TOMBSTONE ((uintptr_t)1)
typedef struct { uintptr_t address; size_t size; int depth; void *trace[16]; } Allocation;
static Allocation slots[SLOT_COUNT];
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static size_t outstanding, bytes, allocations;
static size_t slot_for(uintptr_t address, int insert) {
  size_t first = (address >> 4) % SLOT_COUNT, index = first, tombstone = SLOT_COUNT;
  do {
    if (slots[index].address == address) return index;
    if (slots[index].address == TOMBSTONE && tombstone == SLOT_COUNT) tombstone = index;
    if (!slots[index].address) return insert && tombstone != SLOT_COUNT ? tombstone : index;
    index = (index + 1) % SLOT_COUNT;
  } while (index != first);
  if (insert && tombstone != SLOT_COUNT) return tombstone;
  abort();
}
static void add(void *pointer, size_t size) {
  if (!pointer) return;
  size_t index = slot_for((uintptr_t)pointer, 1);
  if (slots[index].address == (uintptr_t)pointer) abort();
  slots[index].address = (uintptr_t)pointer;
  slots[index].size = size;
  slots[index].depth = backtrace(slots[index].trace, 16);
  outstanding++; bytes += size; allocations++;
}
static void remove_address(uintptr_t address) {
  if (!address) return;
  size_t index = slot_for(address, 0);
  if (slots[index].address != address) return;
  outstanding--; bytes -= slots[index].size;
  slots[index].address = TOMBSTONE;
  slots[index].size = 0;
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
  uintptr_t address = (uintptr_t)old;
  pthread_mutex_lock(&lock);
  void *pointer = realloc(old, size);
  if (pointer || !size) { remove_address(address); add(pointer, size); }
  pthread_mutex_unlock(&lock);
  return pointer;
}
void hey_test_free(void *pointer) {
  pthread_mutex_lock(&lock); remove_address((uintptr_t)pointer); pthread_mutex_unlock(&lock);
  free(pointer);
}
int hey_test_shutdown_clean(unsigned cycle) {
  pthread_mutex_lock(&lock);
  fprintf(stderr, "SHUTDOWN_ALLOCATIONS %u %zu %zu\n", cycle, outstanding, bytes);
  for (size_t i = 0; outstanding && i < SLOT_COUNT; i++) {
    if (slots[i].address <= TOMBSTONE) continue;
    fprintf(stderr, "SURVIVOR %zu\n", slots[i].size);
    backtrace_symbols_fd(slots[i].trace, slots[i].depth, 2);
  }
  int clean = outstanding == 0 && bytes == 0;
  pthread_mutex_unlock(&lock);
  return clean;
}
static void report(void) { fprintf(stderr, "DIFF_ALLOCATIONS %zu %zu %zu\n", outstanding, bytes, allocations); }
__attribute__((constructor)) static void configure(void) { atexit(report); }
