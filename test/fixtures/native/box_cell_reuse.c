/* A consuming shim hands its argument box's cell back to the box free list.
 *
 * jyt_llvm_json_put_key_value_owned_take (and every other _take shim) moves the payload out of the value
 * box it is given. The cell that is left must go onto the thread's free list, so the next box reuses it.
 * Before the fix those shims called free() on the cell, which starved the list: a record literal built
 * once per loop iteration paid malloc and free for every field. Each case below consumes a box and checks
 * that the very next box is the same cell. A same-sized malloc runs between the two, so a cell that went
 * back to malloc is taken by that decoy (the allocator hands back the chunk just freed) and the check fails. */
#include "jyt_runtime.h"
#include <stdio.h>
#include <pthread.h>
#include <stdlib.h>

extern JytValue *jyt_llvm_int_value(long value);
extern JytValue *jyt_llvm_json_put_key_value_owned_take(JytValue *object, const char *key, JytValue *value);
extern JytValue *hey_llvm_json_put_index_value_take(JytValue *collection, long index, JytValue *value);
extern JytValue *hey_llvm_json_push_value_owned_take(JytValue *collection, JytValue *value);
extern void jyt_llvm_release_value_ptr(JytValue *value);
extern long jyt_llvm_value_to_i64(JytValue *value);

static int failures = 0;
static void *decoys[3];
static int decoy_count = 0;

/* Takes the chunk free() would have just received, if the consumed cell had been freed. */
static void decoy(void) { decoys[decoy_count++] = malloc(sizeof(JytValue)); }

/* A worker thread parks cells on its own list and exits: the thread-exit destructor must drain that list and
 * clear the thread's pointer to it, and the thread's next box after the destructor would start a new list. */
static void *thread_boxes(void *arg) {
  (void)arg;
  for (int i = 0; i < 64; i++) jyt_llvm_release_value_ptr(jyt_llvm_int_value(i));
  JytValue *first = jyt_llvm_int_value(1);
  jyt_llvm_release_value_ptr(first);
  JytValue *again = jyt_llvm_int_value(2);
  int reused = again == first;
  jyt_llvm_release_value_ptr(again);
  return reused ? (void *)1 : NULL;
}

static void expect_reused(const char *name, JytValue *consumed, JytValue *next) {
  if (consumed != next) {
    fprintf(stderr, "box_cell_not_reused case=%s\n", name);
    failures++;
  } else {
    printf("box_cell_reused case=%s\n", name);
  }
}

int main(void) {
  jyt_runtime_init();
  static const char key_a[] = "a";

  JytValue *record = hey_llvm_json_parse_cstr(HEY_SDS_ARG("{\"a\":1}"));
  JytValue *field = jyt_llvm_int_value(7);
  record = jyt_llvm_json_put_key_value_owned_take(record, key_a, field);
  decoy();
  JytValue *next = jyt_llvm_int_value(8);
  expect_reused("put_key_value_owned_take", field, next);
  jyt_llvm_release_value_ptr(next);

  JytValue *array = hey_llvm_json_parse_cstr(HEY_SDS_ARG("[1,2]"));
  JytValue *element = jyt_llvm_int_value(9);
  JytValue *array2 = hey_llvm_json_put_index_value_take(array, 0, element);
  /* put_index_value_take retires the element cell and then boxes its result, so the result IS that cell. */
  expect_reused("put_index_value_take", element, array2);
  /* It leaves the emptied collection box for the caller to release. */
  jyt_llvm_release_value_ptr(array);

  JytValue *pushed = jyt_llvm_int_value(11);
  array2 = hey_llvm_json_push_value_owned_take(array2, pushed);
  decoy();
  JytValue *after_push = jyt_llvm_int_value(12);
  expect_reused("push_value_owned_take", pushed, after_push);

  /* Releasing a box whose payload owns nothing (an Int) skips jyt_value_release and still retires the cell. */
  JytValue *scalar = jyt_llvm_int_value(13);
  jyt_llvm_release_value_ptr(scalar);
  decoy();
  JytValue *after_scalar = jyt_llvm_int_value(14);
  expect_reused("release_scalar", scalar, after_scalar);
  jyt_llvm_release_value_ptr(after_scalar);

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
  if (jyt_llvm_value_to_i64(after_push) != 12) { fprintf(stderr, "reused_box_wrong_value\n"); failures++; }
  jyt_llvm_release_value_ptr(after_push);
  jyt_llvm_release_value_ptr(record);
  jyt_llvm_release_value_ptr(array2);
  for (int i = 0; i < decoy_count; i++) free(decoys[i]);
  jyt_runtime_shutdown();
  return failures ? 1 : 0;
}
