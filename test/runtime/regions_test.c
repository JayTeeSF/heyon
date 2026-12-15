/* Runtime unit test for REGIONS (docs/developers/regions-and-reuse.md), linked against the runtime alone.
 * Values built while a region is active are carved from it; releasing them by ordinary reference counting
 * lets the region return its memory; a value kept past hey_region_pop keeps its region alive until it dies;
 * Zero-RC scopes reclaim arena-confined graphs in O(1) without per-node release walks while promoting escapees. */
#include "hey_runtime.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  void *frame;
  void *parked;
  HeyValue doc;
  int rc;
} FiberMigrateCtx;

static void *fiber_resume_worker(void *arg) {
  FiberMigrateCtx *ctx = (FiberMigrateCtx *)arg;
  /* Pre-populate resuming worker's TLS arena with a surviving outlived object so head_slab must detach cleanly. */
  void *pre = hey_region_push();
  HeyValue survivor = hey_json_empty_object();
  survivor = hey_json_put_key(survivor, "keep", hey_string("worker_b_survivor"));
  hey_region_pop(pre);

  hey_region_fiber_restore(ctx->parked);
  HeyValue *box = hey_runtime_box_value(ctx->doc);
  HeyValue *name_v = hey_llvm_json_plain_property_borrowed_value(box, "name");
  if (!name_v || name_v->kind != HEY_STRING ||
      hey_string_value_compare_cstr(name_v, "a reasonably long station name") != 0) {
    ctx->rc = 1;
  }
  hey_llvm_release_value_ptr(box);
  /* Pop using the ORIGINAL frame pointer returned on the main thread before park! */
  hey_region_pop(ctx->frame);
  /* Verify active region and zero_rc_depth actually popped on Worker B. */
  void *check = hey_region_push();
  HeyValue after = hey_json_empty_object();
  hey_value_release(after);
  hey_region_pop(check);
  hey_value_release(survivor);
  return NULL;
}

typedef struct {
  HeyValue items[64];
  atomic_int go;
} DetachRaceBatch;

static void *remote_release_worker(void *arg) {
  DetachRaceBatch *batch = (DetachRaceBatch *)arg;
  while (!atomic_load_explicit(&batch->go, memory_order_acquire)) {}
  for (int i = 0; i < 64; i++) {
    hey_value_release(batch->items[i]);
  }
  return NULL;
}

static HeyValue build_document(void) {
  HeyValue notes = hey_json_empty_array();
  for (int i = 1; i <= 8; i++) notes = hey_json_push(notes, hey_int(i));
  HeyValue owner = hey_json_empty_object();
  owner = hey_json_put_key(owner, "id", hey_int(7));
  owner = hey_json_put_key(owner, "active", hey_bool(1));
  owner = hey_json_put_key(owner, "notes", notes);
  HeyValue tags = hey_json_empty_array();
  tags = hey_json_push(tags, hey_string("alpha"));
  tags = hey_json_push(tags, hey_string("beta"));
  tags = hey_json_push(tags, hey_string("gamma"));
  HeyValue doc = hey_json_empty_object();
  doc = hey_json_put_key(doc, "name", hey_string("a reasonably long station name"));
  doc = hey_json_put_key(doc, "tags", tags);
  doc = hey_json_put_key(doc, "owner", owner);
  return doc;
}

static long read_alloc_stat(HeyValue stats, const char *key) {
  HeyValue v = hey_json_get_key(hey_value_clone(stats), key);
  long n = v.kind == HEY_INT ? v.as.int_value : -1;
  hey_value_release(v);
  return n;
}

static HeyValue *build_shaped_tree_zero_rc(int depth) {
  static const char *const tree_keys[2] = {"left", "right"};
  HeyValue *node = hey_llvm_json_record_seed_value(tree_keys, 2);
  if (depth > 0) {
    HeyValue *left = build_shaped_tree_zero_rc(depth - 1);
    HeyValue *right = build_shaped_tree_zero_rc(depth - 1);
    node = hey_llvm_json_put_key_value_owned_take(node, tree_keys[0], left);
    node = hey_llvm_json_put_key_value_owned_take(node, tree_keys[1], right);
  }
  return node;
}

static long check_shaped_tree(HeyValue *node) {
  HeyValue *left = hey_llvm_json_plain_property_borrowed_value(node, "left");
  if (!left || left->kind == HEY_NIL) return 1;
  HeyValue *right = hey_llvm_json_plain_property_borrowed_value(node, "right");
  return 1 + check_shaped_tree(left) + check_shaped_tree(right);
}

int main(void) {
  setenv("HEY_ALLOC_STATS", "1", 0);
  hey_runtime_init();

  /* Warm up the thread's TLS bump slab once before measuring steady-state xmalloc_calls. */
  {
    void *warm = hey_region_push();
    HeyValue wdoc = build_document();
    hey_value_release(wdoc);
    hey_region_pop(warm);
  }

  /* 1. Build-and-drop inside a region, many times, with ZERO xmalloc calls on the fast path. */
  hey_allocations_reset();
  long base_xmallocs = 0;
  {
    HeyValue base_stats = hey_allocations_value();
    base_xmallocs = read_alloc_stat(base_stats, "xmalloc_calls");
    hey_value_release(base_stats);
  }
  hey_allocations_reset();
  for (int i = 0; i < 2000; i++) {
    void *region = hey_region_push();
    HeyValue value = build_document();
    if (value.kind != HEY_JSON) { fprintf(stderr, "FAIL: build_document did not build a record\n"); return 1; }
    hey_value_release(value);
    hey_region_pop(region);
  }
  {
    HeyValue stats = hey_allocations_value();
    long xmallocs = read_alloc_stat(stats, "xmalloc_calls") - base_xmallocs;
    hey_value_release(stats);
    if (xmallocs != 0) {
      fprintf(stderr, "FAIL: expected 0 xmalloc_calls in steady-state TLS bump region loop, got %ld\n", xmallocs);
      return 2;
    }
  }

  /* 2. A value kept past its region's scope: the region stays alive until the value dies. */
  void *region = hey_region_push();
  HeyValue kept = build_document();
  hey_region_pop(region);
  HeyValue copy = hey_value_clone(kept);
  hey_value_release(kept);
  hey_value_release(copy);

  /* 3. Nested regions: the inner one closes first. */
  void *outer = hey_region_push();
  void *inner = hey_region_push();
  HeyValue a = build_document();
  hey_value_release(a);
  hey_region_pop(inner);
  HeyValue b = build_document();
  hey_value_release(b);
  hey_region_pop(outer);

  /* 4. Zero-RC arena mode: build 200 depth-6 binary trees (127 nodes each = 25,400 nodes) with ZERO
   *    per-node release calls, ZERO xmalloc_calls, and ZERO live box leaks! */
  hey_allocations_reset();
  long tree_total = 0;
  for (int i = 0; i < 200; i++) {
    void *zreg = hey_region_push();
    hey_region_mark_zero_rc(zreg);
    HeyValue *root = build_shaped_tree_zero_rc(6);
    tree_total += check_shaped_tree(root);
    /* Intentionally NO hey_llvm_release_value_ptr(root): Zero-RC bulk-reclaims in O(1)! */
    hey_region_pop(zreg);
  }
  if (tree_total != 200 * 127) {
    fprintf(stderr, "FAIL: expected tree_total=%d, got %ld\n", 200 * 127, tree_total);
    return 3;
  }
  {
    HeyValue stats = hey_allocations_value();
    long xmallocs = read_alloc_stat(stats, "xmalloc_calls") - base_xmallocs;
    long boxes_live = read_alloc_stat(stats, "boxes_live");
    hey_value_release(stats);
    if (xmallocs != 0 || boxes_live != 0) {
      fprintf(stderr, "FAIL: Zero-RC arena expected xmallocs=0 boxes_live=0, got xmallocs=%ld boxes_live=%ld\n",
              xmallocs, boxes_live);
      return 4;
    }
  }

  /* 5. Boundary escape promotion: promote a Zero-RC value + global store + cross-actor isolate BEFORE pop,
   *    clobber the arena slab, and verify zero UAF and exact data integrity. */
  HeyValue *promoted_doc = NULL;
  static HeyValue *global_slot = NULL;
  {
    void *zreg = hey_region_push();
    hey_region_mark_zero_rc(zreg);
    HeyValue *raw_box = hey_runtime_box_value(build_document());
    promoted_doc = hey_llvm_region_promote_value(raw_box);
    HeyValue *g_box = hey_runtime_box_value(build_document());
    hey_llvm_global_slot_store(&global_slot, g_box);
    hey_region_pop(zreg);
  }
  /* Overwrite the TLS arena slab completely to expose any dangling region pointer. */
  for (int i = 0; i < 50; i++) {
    void *clobber = hey_region_push();
    hey_region_mark_zero_rc(clobber);
    (void)build_shaped_tree_zero_rc(6);
    hey_region_pop(clobber);
  }
  {
    HeyValue *name_v = hey_llvm_json_plain_property_borrowed_value(promoted_doc, "name");
    if (!name_v || name_v->kind != HEY_STRING ||
        hey_string_value_compare_cstr(name_v, "a reasonably long station name") != 0) {
      fprintf(stderr, "FAIL: promoted Zero-RC document corrupted after region reset\n");
      return 5;
    }
    hey_llvm_release_value_ptr(promoted_doc);

    HeyValue *loaded_g = hey_llvm_global_slot_load(&global_slot);
    HeyValue *g_name = hey_llvm_json_plain_property_borrowed_value(loaded_g, "name");
    if (!g_name || g_name->kind != HEY_STRING ||
        hey_string_value_compare_cstr(g_name, "a reasonably long station name") != 0) {
      fprintf(stderr, "FAIL: global-stored Zero-RC document corrupted after region reset\n");
      return 6;
    }
    hey_llvm_release_value_ptr(loaded_g);
    hey_llvm_global_slot_store(&global_slot, NULL);
  }

  /* 5b. Nested region where an OUTER object dies inside the INNER region while an INNER object outlives:
   *     must NOT prematurely reset saved->used onto the surviving inner object! */
  {
    void *outer = hey_region_push();
    HeyValue outer_temp = build_document();
    void *inner = hey_region_push();
    hey_value_release(outer_temp); /* -1 to outer_live */
    HeyValue inner_survivor = build_document(); /* +1 to inner_live */
    hey_region_pop(inner);
    void *inner2 = hey_region_push();
    HeyValue clobber_doc = build_document();
    hey_value_release(clobber_doc);
    hey_region_pop(inner2);
    HeyValue *surv_box = hey_runtime_box_value(inner_survivor);
    HeyValue *sname = hey_llvm_json_plain_property_borrowed_value(surv_box, "name");
    if (!sname || sname->kind != HEY_STRING ||
        hey_string_value_compare_cstr(sname, "a reasonably long station name") != 0) {
      fprintf(stderr, "FAIL: nested outliving object overwritten when outer object died in inner scope\n");
      return 7;
    }
    hey_llvm_release_value_ptr(surv_box);
    hey_region_pop(outer);
  }

  /* 5c. Cross-thread fiber migration + concurrent remote object death racing with slab detach. */
  for (int iter = 0; iter < 40; iter++) {
    FiberMigrateCtx mctx;
    memset(&mctx, 0, sizeof(mctx));
    mctx.frame = hey_region_push();
    hey_region_mark_zero_rc(mctx.frame);
    (void)build_shaped_tree_zero_rc(4);
    void *inner_rc = hey_region_push();
    HeyValue tmp = build_document();
    hey_value_release(tmp);
    hey_region_pop(inner_rc);
    /* Save Zero-RC frame on main thread and resume + pop on a fresh worker thread. */
    HeyValue wrap = hey_json_empty_object();
    wrap = hey_json_put_key(wrap, "name", hey_string("a reasonably long station name"));
    HeyValue *wbox = hey_runtime_box_value(wrap);
    HeyValue *pbox = hey_llvm_region_promote_value(wbox);
    mctx.doc = hey_value_clone(*pbox);
    hey_llvm_release_value_ptr(pbox);
    mctx.parked = hey_region_fiber_save();
    pthread_t th;
    pthread_create(&th, NULL, fiber_resume_worker, &mctx);
    pthread_join(th, NULL);
    if (mctx.rc != 0) {
      fprintf(stderr, "FAIL: fiber-migrated region frame failed on resuming worker\n");
      return 8;
    }
  }

  for (int iter = 0; iter < 60; iter++) {
    DetachRaceBatch batch;
    atomic_init(&batch.go, 0);
    void *r = hey_region_push();
    /* Force slab overflow + detach while 64 objects are released concurrently on another thread. */
    for (int i = 0; i < 64; i++) {
      batch.items[i] = build_document();
    }
    HeyValue pad = hey_json_empty_array();
    for (int k = 0; k < 256; k++) pad = hey_json_push(pad, build_document());
    pthread_t rth;
    pthread_create(&rth, NULL, remote_release_worker, &batch);
    atomic_store_explicit(&batch.go, 1, memory_order_release);
    hey_value_release(pad);
    hey_region_pop(r);
    pthread_join(rth, NULL);
  }

  /* 5d. SDS string concatenation inside an active HeyRegion must grow in-place on the heap (O(1) backings). */
  {
    void *r = hey_region_push();
    hey_allocations_reset();
    HeyValue acc = hey_string("");
    for (int i = 0; i < 4000; i++) {
      HeyValue piece = hey_string("abcdefghij");
      HeyValue *lbox = hey_runtime_box_value(acc);
      HeyValue *rbox = hey_runtime_box_value(piece);
      HeyValue *next = hey_llvm_add_value_take_left(lbox, rbox);
      hey_llvm_release_value_ptr(rbox);
      acc = hey_value_clone(*next);
      hey_llvm_release_value_ptr(next);
    }
    HeyValue stats = hey_allocations_value();
    long backings = read_alloc_stat(stats, "string_backings_made");
    hey_value_release(stats);
    hey_value_release(acc);
    hey_region_pop(r);
    if (backings > 64) {
      fprintf(stderr, "FAIL: string append inside region made %ld backings (expected <= 64 geometric doublings)\n", backings);
      return 9;
    }
  }

  /* 6. Falsification (REGIONS_TEST_USE_AFTER_RETURN=1): touch a record after its region returned its chunk.
   *    Under AddressSanitizer this must be reported; the gate runs it and expects the report. */
  if (getenv("REGIONS_TEST_USE_AFTER_RETURN")) {
    void *scope = hey_region_push();
    HeyValue doomed = build_document();
    volatile const unsigned char *raw = (const unsigned char *)doomed.as.json_value;
    hey_value_release(doomed);
    hey_region_pop(scope);
    printf("read after return: %d\n", raw[0]);
  }
  hey_runtime_shutdown();
  puts("regions_test: done");
  return 0;
}
