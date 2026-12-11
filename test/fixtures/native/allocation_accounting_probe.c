/* Exercise the test accounting state directly; there is no production hook. */
#include <assert.h>
#include "allocation_accounting.c"

int main(void) {
  void *first = hey_test_malloc(8);
  assert(first && outstanding == 1 && bytes == 8);
  void *second = hey_test_calloc(3, 4);
  assert(second && outstanding == 2 && bytes == 20);
  first = hey_test_realloc(first, 32);
  assert(first && outstanding == 2 && bytes == 44);
  first = hey_test_realloc(first, 4);
  assert(first && outstanding == 2 && bytes == 16);
  void *failed = hey_test_realloc(first, SIZE_MAX);
  assert(!failed && outstanding == 2 && bytes == 16);
  hey_test_free(first);
  assert(outstanding == 1 && bytes == 12);
  hey_test_free(second);
  assert(outstanding == 0 && bytes == 0);
  void *third = hey_test_realloc(NULL, 7);
  assert(third && outstanding == 1 && bytes == 7);
  hey_test_free(third);
  /* Allocations made by uninstrumented companions are ignored. */
  void *external = malloc(9);
  assert(external);
  hey_test_free(external);
  hey_test_free(NULL);
  assert(outstanding == 0 && bytes == 0 && allocations == 5);
  puts("PASS: exact allocation accounting preserves failed realloc ownership");
  return 0;
}
