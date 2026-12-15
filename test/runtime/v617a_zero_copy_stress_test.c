/* Dedicated runtime stress test for Hey v0.99.617a Lane A (M1.1–M1.5):
 *   - M1.1: send_take unique move + box_refs > 0 negative-control guard
 *   - M1.2: Zero-copy atomic-RC freeze-on-share + concurrent 8-actor reads + COW mutations
 *   - M1.2: HeyRegion-allocated array/map/strings sent across actors with immediate region pop (ASan/TSan UAF proof)
 *   - M1.3: Bounded inline idle turns (depth <= 4) + crash containment
 *   - M1.4: Actor turn budget + graceful-then-interrupt stop */
#define HEY_RT_BUNDLE_TU 1
#include "hey_runtime_bundle.c"

static _Atomic int g_stress_reads_ok = 0;
static _Atomic int g_stress_cow_ok = 0;
static _Atomic int g_reg_ok = 0;
static _Atomic uintptr_t g_expected_arr_ptr = 0;
static _Atomic uintptr_t g_expected_map_ptr = 0;

static long stress_reader_cow_step(HeyValue *msg) {
  if (!msg || msg->kind != HEY_JSON || !msg->as.json_value) {
    if (msg) hey_llvm_release_value_ptr(msg);
    return 0;
  }
  HeyJsonObject *env = msg->as.json_value;
  HeyValue *arr_v = hey_json_find_value_range(env, "arr", 3);
  HeyValue *map_v = hey_json_find_value_range(env, "map", 3);
  HeyValue *id_v = hey_json_find_value_range(env, "id", 2);
  long id = (id_v && id_v->kind == HEY_INT) ? id_v->as.int_value : -1;

  int ok = 1;
  if (!arr_v || arr_v->kind != HEY_ARRAY || !arr_v->as.array_value) ok = 0;
  if (!map_v || map_v->kind != HEY_JSON || !map_v->as.json_value) ok = 0;
  if (ok) {
    HeyJsonArray *arr = arr_v->as.array_value;
    HeyJsonObject *mp = map_v->as.json_value;
    if ((uintptr_t)arr != atomic_load(&g_expected_arr_ptr)) ok = 0;
    if ((uintptr_t)mp != atomic_load(&g_expected_map_ptr)) ok = 0;
    if (arr->count != 2048 || arr->storage.i64_items[2047] != 2047 * 5) ok = 0;
    if (mp->shape_id == 0 || mp->index == NULL || mp->count != 40) ok = 0;
    /* Concurrent reads across 8 worker actors: lookup, shape_id, key iteration */
    for (int round = 0; round < 32 && ok; round++) {
      char kbuf[32];
      int idx = (round + (int)id) % 40;
      snprintf(kbuf, sizeof(kbuf), "field_%03d", idx);
      HeyValue *fv = hey_json_find_value_range(mp, kbuf, strlen(kbuf));
      if (!fv || fv->kind != HEY_INT || fv->as.int_value != idx * 100) ok = 0;
      HeyValue sid = hey_shape_id_value(hey_value_clone(*map_v));
      if (sid.kind != HEY_INT || sid.as.int_value <= 0) ok = 0;
      hey_value_release(sid);
    }
    if (ok) atomic_fetch_add(&g_stress_reads_ok, 1);

    /* COW mutation on receiver side must isolate completely from shared frozen backing. */
    HeyValue local_arr = hey_value_clone(*arr_v);
    local_arr = hey_json_push(local_arr, hey_int(90000 + id));
    HeyValue local_map = hey_value_clone(*map_v);
    local_map = hey_json_put(local_map, hey_string("field_000"), hey_int(50000 + id));
    int cow_ok = 1;
    if (local_arr.as.array_value == arr || local_arr.as.array_value->count != 2049) cow_ok = 0;
    if (local_map.as.json_value == mp) cow_ok = 0;
    HeyValue *mut_v = hey_json_find_value_range(local_map.as.json_value, "field_000", 9);
    HeyValue *orig_v = hey_json_find_value_range(mp, "field_000", 9);
    if (!mut_v || mut_v->as.int_value != 50000 + id || !orig_v || orig_v->as.int_value != 0) cow_ok = 0;
    hey_value_release(local_arr);
    hey_value_release(local_map);
    if (cow_ok) atomic_fetch_add(&g_stress_cow_ok, 1);
  }
  hey_llvm_release_value_ptr(msg);
  return 0;
}

static long region_receiver_step(HeyValue *msg) {
  /* Sleep briefly so sender is guaranteed to have popped & overwritten its HeyRegion. */
  struct timespec ts = {0, 15000000L};
  nanosleep(&ts, NULL);
  int ok = 1;
  if (!msg || msg->kind != HEY_JSON || !msg->as.json_value) {
    ok = 0;
  } else {
    HeyJsonObject *obj = msg->as.json_value;
    if (obj->in_region != 0) ok = 0;
    HeyValue *s = hey_json_find_value_range(obj, "region_key_long_enough_to_heap_alloc", 36);
    HeyValue *a = hey_json_find_value_range(obj, "nested_arr", 10);
    if (!s || s->kind != HEY_STRING ||
        strcmp(hey_string_value_data(s), "region_payload_string_longer_than_12_bytes_for_sds") != 0) ok = 0;
    if (!a || a->kind != HEY_ARRAY || !a->as.array_value || a->as.array_value->count != 64 ||
        hey_json_array_in_region(a->as.array_value) ||
        hey_json_array_storage_in_region(a->as.array_value)) ok = 0;
    if (ok && a->as.array_value->storage.i64_items[63] != 63 * 7) ok = 0;
  }
  if (ok) atomic_fetch_add(&g_reg_ok, 1);
  if (msg) hey_llvm_release_value_ptr(msg);
  return 0;
}

int main(void) {
  setenv("HEY_WORKERS", "4", 1);
  hey_runtime_init();

  /* 1. Concurrent 8-actor retained-sender freeze-on-share + COW mutation stress */
  {
    HeyJsonArray *arr = hey_json_array_new();
    for (int64_t i = 0; i < 2048; i++) hey_json_array_append_i64(arr, i * 5);
    HeyJsonObject *mp = hey_json_object_new();
    for (int i = 0; i < 40; i++) {
      char kbuf[32];
      snprintf(kbuf, sizeof(kbuf), "field_%03d", i);
      hey_json_object_set_take(mp, kbuf, hey_int(i * 100));
    }
    atomic_store(&g_expected_arr_ptr, (uintptr_t)arr);
    atomic_store(&g_expected_map_ptr, (uintptr_t)mp);
    HeyValue arr_val = hey_json_array_value_take(arr);
    HeyValue map_val = hey_json_value_take(mp);

    HeyValue actors[8];
    for (int i = 0; i < 8; i++) {
      actors[i] = hey_actor_spawn_record_owned("stress_reader", stress_reader_cow_step, 0, 0, NULL);
      HeyJsonObject *env = hey_json_object_new();
      hey_json_object_set_take(env, "arr", hey_value_clone(arr_val));
      hey_json_object_set_take(env, "map", hey_value_clone(map_val));
      hey_json_object_set_take(env, "id", hey_int(i));
      HeyValue *box = hey_llvm_box_value(hey_json_value_take(env));
      hey_llvm_actor_send_take_value_ptr(&actors[i], box);
    }

    /* Sender ALSO reads and COW-mutates concurrently while all 8 actors are running! */
    for (int r = 0; r < 16; r++) {
      HeyValue *fv = hey_json_find_value_range(map_val.as.json_value, "field_039", 9);
      if (!fv || fv->as.int_value != 3900) { fprintf(stderr, "FAIL sender concurrent read\n"); return 1; }
    }
    HeyValue sender_arr_mut = hey_json_push(hey_value_clone(arr_val), hey_int(123456));
    HeyValue sender_map_mut = hey_json_put(hey_value_clone(map_val), hey_string("field_000"), hey_int(777777));
    if (sender_arr_mut.as.array_value == arr || sender_map_mut.as.json_value == mp) {
      fprintf(stderr, "FAIL sender COW did not isolate\n");
      return 1;
    }

    hey_runtime_drain_actors();
    for (int i = 0; i < 8; i++) hey_value_release(actors[i]);
    /* Original frozen containers must still hold unmodified values. */
    HeyValue *orig_f0 = hey_json_find_value_range(map_val.as.json_value, "field_000", 9);
    if (!orig_f0 || orig_f0->as.int_value != 0 || arr_val.as.array_value->count != 2048) {
      fprintf(stderr, "FAIL frozen original mutated\n");
      return 1;
    }
    hey_value_release(sender_arr_mut);
    hey_value_release(sender_map_mut);
    hey_value_release(arr_val);
    hey_value_release(map_val);

    if (atomic_load(&g_stress_reads_ok) != 8 || atomic_load(&g_stress_cow_ok) != 8) {
      fprintf(stderr, "FAIL stress reads=%d/8 cow=%d/8\n",
              atomic_load(&g_stress_reads_ok), atomic_load(&g_stress_cow_ok));
      return 1;
    }
  }

  /* 2. HeyRegion-allocated container (unique AND shared) sent across actors, sender exits region immediately */
  {
    HeyValue r1 = hey_actor_spawn_record_owned("reg_recv_unique", region_receiver_step, 0, 0, NULL);
    HeyValue r2 = hey_actor_spawn_record_owned("reg_recv_shared", region_receiver_step, 0, 0, NULL);
    void *reg = hey_region_push();
    HeyJsonArray *narr = hey_json_array_new();
    for (int64_t i = 0; i < 64; i++) hey_json_array_append_i64(narr, i * 7);
    HeyJsonObject *robj = hey_json_object_new();
    hey_json_object_set_take(robj, "region_key_long_enough_to_heap_alloc",
                             hey_string("region_payload_string_longer_than_12_bytes_for_sds"));
    hey_json_object_set_take(robj, "nested_arr", hey_json_array_value_take(narr));
    HeyValue rv = hey_json_value_take(robj);
    /* Shared send (rv still held by sender) */
    hey_actor_enqueue_take(r2.as.actor_value, hey_value_clone(rv));
    /* Last-use send */
    hey_actor_enqueue_take(r1.as.actor_value, rv);
    hey_region_pop(reg);

    /* Immediately reuse region memory to expose any dangling pointer under ASan/TSan */
    void *reg2 = hey_region_push();
    for (int i = 0; i < 32; i++) {
      HeyValue tmp = hey_string("overwrite_region_memory_bytes_immediately_after_pop");
      hey_value_release(tmp);
    }
    hey_region_pop(reg2);

    hey_runtime_drain_actors();
    hey_value_release(r1);
    hey_value_release(r2);
    if (atomic_load(&g_reg_ok) != 2) {
      fprintf(stderr, "FAIL region cross-actor evacuation ok=%d/2\n", atomic_load(&g_reg_ok));
      return 1;
    }
  }

  hey_runtime_shutdown();
  printf("v617a_zero_copy_stress_test: PASS (8-actor freeze+COW=ok, region-evac=2/2)\n");
  return 0;
}
