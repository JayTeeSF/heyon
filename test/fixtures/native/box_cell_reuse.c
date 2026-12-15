/* A consuming shim hands its argument box's cell back to the box free list.
 *
 * hey_llvm_json_put_key_value_owned_take (and every other _take shim) moves the payload out of the value
 * box it is given. The cell that is left must go onto the thread's free list, so the next box reuses it.
 * Before the fix those shims called free() on the cell, which starved the list: a record literal built
 * once per loop iteration paid malloc and free for every field. Each case below consumes a box and checks
 * that the very next box is the same cell. A same-sized malloc runs between the two, so a cell that went
 * back to malloc is taken by that decoy (the allocator hands back the chunk just freed) and the check fails. */
#include "hey_runtime.h"
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>

extern HeyValue *hey_llvm_int_value(long value);
extern HeyValue *hey_llvm_json_put_key_value_owned_take(HeyValue *object, const char *key, HeyValue *value);
extern HeyValue *hey_llvm_json_put_index_value_take(HeyValue *collection, long index, HeyValue *value);
extern HeyValue *hey_llvm_json_push_value_owned_take(HeyValue *collection, HeyValue *value);
extern void hey_llvm_release_value_ptr(HeyValue *value);
extern long hey_llvm_value_to_i64(HeyValue *value);

static int failures = 0;
static void *decoys[3];
static int decoy_count = 0;

/* Takes the chunk free() would have just received, if the consumed cell had been freed. */
static void decoy(void) { decoys[decoy_count++] = malloc(sizeof(HeyValue)); }

/* A worker thread parks cells on its own list and exits: the thread-exit destructor must drain that list and
 * clear the thread's pointer to it, and the thread's next box after the destructor would start a new list. */
static void *thread_boxes(void *arg) {
  (void)arg;
  for (int i = 0; i < 64; i++) hey_llvm_release_value_ptr(hey_llvm_int_value(i));
  HeyValue *first = hey_llvm_int_value(1);
  hey_llvm_release_value_ptr(first);
  HeyValue *again = hey_llvm_int_value(2);
  int reused = again == first;
  hey_llvm_release_value_ptr(again);
  return reused ? (void *)1 : NULL;
}

static void expect_reused(const char *name, HeyValue *consumed, HeyValue *next) {
  if (consumed != next) {
    fprintf(stderr, "box_cell_not_reused case=%s\n", name);
    failures++;
  } else {
    printf("box_cell_reused case=%s\n", name);
  }
}

int main(void) {
  hey_runtime_init();
  static const char key_a[] = "a";

  HeyValue *record = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"a\":1}"));
  HeyValue *field = hey_llvm_int_value(7);
  record = hey_llvm_json_put_key_value_owned_take(record, key_a, field);
  decoy();
  HeyValue *next = hey_llvm_int_value(8);
  expect_reused("put_key_value_owned_take", field, next);
  hey_llvm_release_value_ptr(next);

  HeyValue *array = hey_llvm_json_parse_cstr(HEY_SDS_ARG("[1,2]"));
  HeyValue *element = hey_llvm_int_value(9);
  HeyValue *array2 = hey_llvm_json_put_index_value_take(array, 0, element);
  /* put_index_value_take retires the element cell and then boxes its result, so the result IS that cell. */
  expect_reused("put_index_value_take", element, array2);
  /* It leaves the emptied collection box for the caller to release. */
  hey_llvm_release_value_ptr(array);

  HeyValue *pushed = hey_llvm_int_value(11);
  array2 = hey_llvm_json_push_value_owned_take(array2, pushed);
  decoy();
  HeyValue *after_push = hey_llvm_int_value(12);
  expect_reused("push_value_owned_take", pushed, after_push);

  /* Releasing a box whose payload owns nothing (an Int) skips hey_value_release and still retires the cell. */
  HeyValue *scalar = hey_llvm_int_value(13);
  hey_llvm_release_value_ptr(scalar);
  decoy();
  HeyValue *after_scalar = hey_llvm_int_value(14);
  expect_reused("release_scalar", scalar, after_scalar);
  hey_llvm_release_value_ptr(after_scalar);

  pthread_t worker;
  void *worker_reused = NULL;
  if (pthread_create(&worker, NULL, thread_boxes, NULL) != 0 || pthread_join(worker, &worker_reused) != 0) {
    fprintf(stderr, "worker_thread_failed\n");
    failures++;
  } else if (worker_reused) {
    printf("box_cell_reused case=worker_thread\n");
  } else {
    fprintf(stderr, "box_cell_not_reused case=worker_thread\n");
    failures++;
  }

  /* The values themselves are intact: the record holds 7, the reused box holds 12. */
  if (hey_llvm_value_to_i64(after_push) != 12) { fprintf(stderr, "reused_box_wrong_value\n"); failures++; }
  hey_llvm_release_value_ptr(after_push);
  hey_llvm_release_value_ptr(record);
  hey_llvm_release_value_ptr(array2);
  for (int i = 0; i < decoy_count; i++) free(decoys[i]);
  hey_runtime_shutdown();
  return failures ? 1 : 0;
}
