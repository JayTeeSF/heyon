/* Runtime unit test for REGIONS (docs/developers/regions-and-reuse.md), linked against the runtime alone.
 * Values built while a region is active are carved from it; releasing them by ordinary reference counting
 * lets the region return its memory; a value kept past jyt_region_pop keeps its region alive until it dies;
 * Zero-RC scopes reclaim arena-confined graphs in O(1) without per-node release walks while promoting escapees. */
#include "jyt_runtime.h"
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  void *frame;
  void *parked;
  JytValue doc;
  int rc;
} FiberMigrateCtx;

static void *fiber_resume_worker(void *arg) {
  FiberMigrateCtx *ctx = (FiberMigrateCtx *)arg;
  /* Pre-populate resuming worker's TLS arena with a surviving outlived object so head_slab must detach cleanly. */
  void *pre = jyt_region_push();
  JytValue survivor = jyt_json_empty_object();
  survivor = jyt_json_put_key(survivor, "keep", jyt_string("worker_b_survivor"));
  jyt_region_pop(pre);

  jyt_region_fiber_restore(ctx->parked);
  JytValue *box = jyt_runtime_box_value(ctx->doc);
  JytValue *name_v = jyt_llvm_json_plain_property_borrowed_value(box, "name");
  if (!name_v || name_v->kind != JYT_STRING ||
      jyt_string_value_compare_cstr(name_v, "a reasonably long station name") != 0) {
    ctx->rc = 1;
  }
  jyt_llvm_release_value_ptr(box);
  /* Pop using the ORIGINAL frame pointer returned on the main thread before park! */
  jyt_region_pop(ctx->frame);
  /* Verify active region and zero_rc_depth actually popped on Worker B. */
  void *check = jyt_region_push();
  JytValue after = jyt_json_empty_object();
  jyt_value_release(after);
  jyt_region_pop(check);
  jyt_value_release(survivor);
  return NULL;
}

typedef struct {
  JytValue items[64];
  atomic_int go;
} DetachRaceBatch;

static void *remote_release_worker(void *arg) {
  DetachRaceBatch *batch = (DetachRaceBatch *)arg;
  while (!atomic_load_explicit(&batch->go, memory_order_acquire)) {}
  for (int i = 0; i < 64; i++) {
    jyt_value_release(batch->items[i]);
  }
  return NULL;
}

static JytValue build_document(void) {
  JytValue notes = jyt_json_empty_array();
  for (int i = 1; i <= 8; i++) notes = jyt_json_push(notes, jyt_int(i));
  JytValue owner = jyt_json_empty_object();
  owner = jyt_json_put_key(owner, "id", jyt_int(7));
  owner = jyt_json_put_key(owner, "active", jyt_bool(1));
  owner = jyt_json_put_key(owner, "notes", notes);
  JytValue tags = jyt_json_empty_array();
  tags = jyt_json_push(tags, jyt_string("alpha"));
  tags = jyt_json_push(tags, jyt_string("beta"));
  tags = jyt_json_push(tags, jyt_string("gamma"));
  JytValue doc = jyt_json_empty_object();
  doc = jyt_json_put_key(doc, "name", jyt_string("a reasonably long station name"));
  doc = jyt_json_put_key(doc, "tags", tags);
  doc = jyt_json_put_key(doc, "owner", owner);
  return doc;
}

static long read_alloc_stat(JytValue stats, const char *key) {
  JytValue v = jyt_json_get_key(jyt_value_clone(stats), key);
  long n = v.kind == JYT_INT ? v.as.int_value : -1;
  jyt_value_release(v);
  return n;
}

static JytValue *build_shaped_tree_zero_rc(int depth) {
  static const char *const tree_keys[2] = {"left", "right"};
  JytValue *node = jyt_llvm_json_record_seed_value(tree_keys, 2);
  if (depth > 0) {
    JytValue *left = build_shaped_tree_zero_rc(depth - 1);
    JytValue *right = build_shaped_tree_zero_rc(depth - 1);
    node = jyt_llvm_json_put_key_value_owned_take(node, tree_keys[0], left);
    node = jyt_llvm_json_put_key_value_owned_take(node, tree_keys[1], right);
  }
  return node;
}

static long check_shaped_tree(JytValue *node) {
  JytValue *left = jyt_llvm_json_plain_property_borrowed_value(node, "left");
  if (!left || left->kind == JYT_NIL) return 1;
  JytValue *right = jyt_llvm_json_plain_property_borrowed_value(node, "right");
  return 1 + check_shaped_tree(left) + check_shaped_tree(right);
}

int main(void) {
  setenv("JYT_ALLOC_STATS", "1", 0);
  jyt_runtime_init();

  /* Warm up the thread's TLS bump slab once before measuring steady-state xmalloc_calls. */
  {
    void *warm = jyt_region_push();
    JytValue wdoc = build_document();
    jyt_value_release(wdoc);
    jyt_region_pop(warm);
  }

  /* 1. Build-and-drop inside a region, many times, with ZERO xmalloc calls on the fast path. */
  jyt_allocations_reset();
  long base_xmallocs = 0;
  {
    JytValue base_stats = jyt_allocations_value();
    base_xmallocs = read_alloc_stat(base_stats, "xmalloc_calls");
    jyt_value_release(base_stats);
  }
  jyt_allocations_reset();
  for (int i = 0; i < 2000; i++) {
    void *region = jyt_region_push();
    JytValue value = build_document();
    if (value.kind != JYT_JSON) { fprintf(stderr, "FAIL: build_document did not build a record\n"); return 1; }
    jyt_value_release(value);
    jyt_region_pop(region);
  }
  {
    JytValue stats = jyt_allocations_value();
    long xmallocs = read_alloc_stat(stats, "xmalloc_calls") - base_xmallocs;
    jyt_value_release(stats);
    if (xmallocs != 0) {
      fprintf(stderr, "FAIL: expected 0 xmalloc_calls in steady-state TLS bump region loop, got %ld\n", xmallocs);
      return 2;
    }
  }

  /* 2. A value kept past its region's scope: the region stays alive until the value dies. */
  void *region = jyt_region_push();
  JytValue kept = build_document();
  jyt_region_pop(region);
  JytValue copy = jyt_value_clone(kept);
  jyt_value_release(kept);
  jyt_value_release(copy);

  /* 3. Nested regions: the inner one closes first. */
  void *outer = jyt_region_push();
  void *inner = jyt_region_push();
  JytValue a = build_document();
  jyt_value_release(a);
  jyt_region_pop(inner);
  JytValue b = build_document();
  jyt_value_release(b);
  jyt_region_pop(outer);

  /* 4. Zero-RC arena mode: build 200 depth-6 binary trees (127 nodes each = 25,400 nodes) with ZERO
   *    per-node release calls, ZERO xmalloc_calls, and ZERO live box leaks! */
  jyt_allocations_reset();
  long tree_total = 0;
  for (int i = 0; i < 200; i++) {
    void *zreg = jyt_region_push();
    jyt_region_mark_zero_rc(zreg);
    JytValue *root = build_shaped_tree_zero_rc(6);
    tree_total += check_shaped_tree(root);
    /* Intentionally NO jyt_llvm_release_value_ptr(root): Zero-RC bulk-reclaims in O(1)! */
    jyt_region_pop(zreg);
  }
  if (tree_total != 200 * 127) {
    fprintf(stderr, "FAIL: expected tree_total=%d, got %ld\n", 200 * 127, tree_total);
    return 3;
  }
  {
    JytValue stats = jyt_allocations_value();
    long xmallocs = read_alloc_stat(stats, "xmalloc_calls") - base_xmallocs;
    long boxes_live = read_alloc_stat(stats, "boxes_live");
    jyt_value_release(stats);
    if (xmallocs != 0 || boxes_live != 0) {
      fprintf(stderr, "FAIL: Zero-RC arena expected xmallocs=0 boxes_live=0, got xmallocs=%ld boxes_live=%ld\n",
              xmallocs, boxes_live);
      return 4;
    }
  }

  /* 5. Boundary escape promotion: promote a Zero-RC value + global store + cross-actor isolate BEFORE pop,
   *    clobber the arena slab, and verify zero UAF and exact data integrity. */
  JytValue *promoted_doc = NULL;
  static JytValue *global_slot = NULL;
  {
    void *zreg = jyt_region_push();
    jyt_region_mark_zero_rc(zreg);
    JytValue *raw_box = jyt_runtime_box_value(build_document());
    promoted_doc = jyt_llvm_region_promote_value(raw_box);
    JytValue *g_box = jyt_runtime_box_value(build_document());
    jyt_llvm_global_slot_store(&global_slot, g_box);
    jyt_region_pop(zreg);
  }
  /* Overwrite the TLS arena slab completely to expose any dangling region pointer. */
  for (int i = 0; i < 50; i++) {
    void *clobber = jyt_region_push();
    jyt_region_mark_zero_rc(clobber);
    (void)build_shaped_tree_zero_rc(6);
    jyt_region_pop(clobber);
  }
  {
    JytValue *name_v = jyt_llvm_json_plain_property_borrowed_value(promoted_doc, "name");
    if (!name_v || name_v->kind != JYT_STRING ||
        jyt_string_value_compare_cstr(name_v, "a reasonably long station name") != 0) {
      fprintf(stderr, "FAIL: promoted Zero-RC document corrupted after region reset\n");
      return 5;
    }
    jyt_llvm_release_value_ptr(promoted_doc);

    JytValue *loaded_g = jyt_llvm_global_slot_load(&global_slot);
    JytValue *g_name = jyt_llvm_json_plain_property_borrowed_value(loaded_g, "name");
    if (!g_name || g_name->kind != JYT_STRING ||
        jyt_string_value_compare_cstr(g_name, "a reasonably long station name") != 0) {
      fprintf(stderr, "FAIL: global-stored Zero-RC document corrupted after region reset\n");
      return 6;
    }
    jyt_llvm_release_value_ptr(loaded_g);
    jyt_llvm_global_slot_store(&global_slot, NULL);
  }

  /* 5b. Nested region where an OUTER object dies inside the INNER region while an INNER object outlives:
   *     must NOT prematurely reset saved->used onto the surviving inner object! */
  {
    void *outer = jyt_region_push();
    JytValue outer_temp = build_document();
    void *inner = jyt_region_push();
    jyt_value_release(outer_temp); /* -1 to outer_live */
    JytValue inner_survivor = build_document(); /* +1 to inner_live */
    jyt_region_pop(inner);
    void *inner2 = jyt_region_push();
    JytValue clobber_doc = build_document();
    jyt_value_release(clobber_doc);
    jyt_region_pop(inner2);
    JytValue *surv_box = jyt_runtime_box_value(inner_survivor);
    JytValue *sname = jyt_llvm_json_plain_property_borrowed_value(surv_box, "name");
    if (!sname || sname->kind != JYT_STRING ||
        jyt_string_value_compare_cstr(sname, "a reasonably long station name") != 0) {
      fprintf(stderr, "FAIL: nested outliving object overwritten when outer object died in inner scope\n");
      return 7;
    }
    jyt_llvm_release_value_ptr(surv_box);
    jyt_region_pop(outer);
  }

  /* 5c. Cross-thread fiber migration + concurrent remote object death racing with slab detach. */
  for (int iter = 0; iter < 40; iter++) {
    FiberMigrateCtx mctx;
    memset(&mctx, 0, sizeof(mctx));
    mctx.frame = jyt_region_push();
    jyt_region_mark_zero_rc(mctx.frame);
    (void)build_shaped_tree_zero_rc(4);
    void *inner_rc = jyt_region_push();
    JytValue tmp = build_document();
    jyt_value_release(tmp);
    jyt_region_pop(inner_rc);
    /* Save Zero-RC frame on main thread and resume + pop on a fresh worker thread. */
    JytValue wrap = jyt_json_empty_object();
    wrap = jyt_json_put_key(wrap, "name", jyt_string("a reasonably long station name"));
    JytValue *wbox = jyt_runtime_box_value(wrap);
    JytValue *pbox = jyt_llvm_region_promote_value(wbox);
    mctx.doc = jyt_value_clone(*pbox);
    jyt_llvm_release_value_ptr(pbox);
    mctx.parked = jyt_region_fiber_save();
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
    void *r = jyt_region_push();
    /* Force slab overflow + detach while 64 objects are released concurrently on another thread. */
    for (int i = 0; i < 64; i++) {
      batch.items[i] = build_document();
    }
    JytValue pad = jyt_json_empty_array();
    for (int k = 0; k < 256; k++) pad = jyt_json_push(pad, build_document());
    pthread_t rth;
    pthread_create(&rth, NULL, remote_release_worker, &batch);
    atomic_store_explicit(&batch.go, 1, memory_order_release);
    jyt_value_release(pad);
    jyt_region_pop(r);
    pthread_join(rth, NULL);
  }

  /* 5d. SDS string concatenation inside an active JytRegion must grow in-place on the heap (O(1) backings). */
  {
    void *r = jyt_region_push();
    jyt_allocations_reset();
    JytValue acc = jyt_string("");
    for (int i = 0; i < 4000; i++) {
      JytValue piece = jyt_string("abcdefghij");
      JytValue *lbox = jyt_runtime_box_value(acc);
      JytValue *rbox = jyt_runtime_box_value(piece);
      JytValue *next = jyt_llvm_add_value_take_left(lbox, rbox);
      jyt_llvm_release_value_ptr(rbox);
      acc = jyt_value_clone(*next);
      jyt_llvm_release_value_ptr(next);
    }
    JytValue stats = jyt_allocations_value();
    long backings = read_alloc_stat(stats, "string_backings_made");
    jyt_value_release(stats);
    jyt_value_release(acc);
    jyt_region_pop(r);
    if (backings > 64) {
      fprintf(stderr, "FAIL: string append inside region made %ld backings (expected <= 64 geometric doublings)\n", backings);
      return 9;
    }
  }

  /* 6. Falsification (REGIONS_TEST_USE_AFTER_RETURN=1): touch a record after its region returned its chunk.
   *    Under AddressSanitizer this must be reported; the gate runs it and expects the report. */
  if (getenv("REGIONS_TEST_USE_AFTER_RETURN")) {
    void *scope = jyt_region_push();
    JytValue doomed = build_document();
    volatile const unsigned char *raw = (const unsigned char *)doomed.as.json_value;
    jyt_value_release(doomed);
    jyt_region_pop(scope);
    printf("read after return: %d\n", raw[0]);
  }
  jyt_runtime_shutdown();
  puts("regions_test: done");
  return 0;
}
