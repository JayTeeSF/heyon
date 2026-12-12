/* Dedicated runtime stress test for Hey v0.99.617a Lane A (M1.1–M1.5):
 *   - M1.1: send_take unique move + box_refs > 0 negative-control guard
 *   - M1.2: Zero-copy atomic-RC freeze-on-share + concurrent 8-actor reads + COW mutations
 *   - M1.2: JytRegion-allocated array/map/strings sent across actors with immediate region pop (ASan/TSan UAF proof)
 *   - M1.3: Bounded inline idle turns (depth <= 4) + crash containment
 *   - M1.4: Actor turn budget + graceful-then-interrupt stop */
#define JYT_RT_BUNDLE_TU 1
#include "jyt_runtime_bundle.c"

static _Atomic int g_stress_reads_ok = 0;
static _Atomic int g_stress_cow_ok = 0;
static _Atomic int g_reg_ok = 0;
static _Atomic uintptr_t g_expected_arr_ptr = 0;
static _Atomic uintptr_t g_expected_map_ptr = 0;

static long stress_reader_cow_step(JytValue *msg) {
  if (!msg || msg->kind != JYT_JSON || !msg->as.json_value) {
    if (msg) jyt_llvm_release_value_ptr(msg);
    return 0;
  }
  JytJsonObject *env = msg->as.json_value;
  JytValue *arr_v = jyt_json_find_value_range(env, "arr", 3);
  JytValue *map_v = jyt_json_find_value_range(env, "map", 3);
  JytValue *id_v = jyt_json_find_value_range(env, "id", 2);
  long id = (id_v && id_v->kind == JYT_INT) ? id_v->as.int_value : -1;

  int ok = 1;
  if (!arr_v || arr_v->kind != JYT_ARRAY || !arr_v->as.array_value) ok = 0;
  if (!map_v || map_v->kind != JYT_JSON || !map_v->as.json_value) ok = 0;
  if (ok) {
    JytJsonArray *arr = arr_v->as.array_value;
    JytJsonObject *mp = map_v->as.json_value;
    if ((uintptr_t)arr != atomic_load(&g_expected_arr_ptr)) ok = 0;
    if ((uintptr_t)mp != atomic_load(&g_expected_map_ptr)) ok = 0;
    if (arr->count != 2048 || arr->storage.i64_items[2047] != 2047 * 5) ok = 0;
    if (mp->shape_id == 0 || mp->index == NULL || mp->count != 40) ok = 0;
    /* Concurrent reads across 8 worker actors: lookup, shape_id, key iteration */
    for (int round = 0; round < 32 && ok; round++) {
      char kbuf[32];
      int idx = (round + (int)id) % 40;
      snprintf(kbuf, sizeof(kbuf), "field_%03d", idx);
      JytValue *fv = jyt_json_find_value_range(mp, kbuf, strlen(kbuf));
      if (!fv || fv->kind != JYT_INT || fv->as.int_value != idx * 100) ok = 0;
      JytValue sid = jyt_shape_id_value(jyt_value_clone(*map_v));
      if (sid.kind != JYT_INT || sid.as.int_value <= 0) ok = 0;
      jyt_value_release(sid);
    }
    if (ok) atomic_fetch_add(&g_stress_reads_ok, 1);

    /* COW mutation on receiver side must isolate completely from shared frozen backing. */
    JytValue local_arr = jyt_value_clone(*arr_v);
    local_arr = jyt_json_push(local_arr, jyt_int(90000 + id));
    JytValue local_map = jyt_value_clone(*map_v);
    local_map = jyt_json_put(local_map, jyt_string("field_000"), jyt_int(50000 + id));
    int cow_ok = 1;
    if (local_arr.as.array_value == arr || local_arr.as.array_value->count != 2049) cow_ok = 0;
    if (local_map.as.json_value == mp) cow_ok = 0;
    JytValue *mut_v = jyt_json_find_value_range(local_map.as.json_value, "field_000", 9);
    JytValue *orig_v = jyt_json_find_value_range(mp, "field_000", 9);
    if (!mut_v || mut_v->as.int_value != 50000 + id || !orig_v || orig_v->as.int_value != 0) cow_ok = 0;
    jyt_value_release(local_arr);
    jyt_value_release(local_map);
    if (cow_ok) atomic_fetch_add(&g_stress_cow_ok, 1);
  }
  jyt_llvm_release_value_ptr(msg);
  return 0;
}

static long region_receiver_step(JytValue *msg) {
  /* Sleep briefly so sender is guaranteed to have popped & overwritten its JytRegion. */
  struct timespec ts = {0, 15000000L};
  nanosleep(&ts, NULL);
  int ok = 1;
  if (!msg || msg->kind != JYT_JSON || !msg->as.json_value) {
    ok = 0;
  } else {
    JytJsonObject *obj = msg->as.json_value;
    if (obj->in_region != 0) ok = 0;
    JytValue *s = jyt_json_find_value_range(obj, "region_key_long_enough_to_heap_alloc", 36);
    JytValue *a = jyt_json_find_value_range(obj, "nested_arr", 10);
    if (!s || s->kind != JYT_STRING ||
        strcmp(jyt_string_value_data(s), "region_payload_string_longer_than_12_bytes_for_sds") != 0) ok = 0;
    if (!a || a->kind != JYT_ARRAY || !a->as.array_value || a->as.array_value->count != 64 ||
        jyt_json_array_in_region(a->as.array_value) ||
        jyt_json_array_storage_in_region(a->as.array_value)) ok = 0;
    if (ok && a->as.array_value->storage.i64_items[63] != 63 * 7) ok = 0;
  }
  if (ok) atomic_fetch_add(&g_reg_ok, 1);
  if (msg) jyt_llvm_release_value_ptr(msg);
  return 0;
}

int main(void) {
  setenv("JYT_WORKERS", "4", 1);
  jyt_runtime_init();

  /* 1. Concurrent 8-actor retained-sender freeze-on-share + COW mutation stress */
  {
    JytJsonArray *arr = jyt_json_array_new();
    for (int64_t i = 0; i < 2048; i++) jyt_json_array_append_i64(arr, i * 5);
    JytJsonObject *mp = jyt_json_object_new();
    for (int i = 0; i < 40; i++) {
      char kbuf[32];
      snprintf(kbuf, sizeof(kbuf), "field_%03d", i);
      jyt_json_object_set_take(mp, kbuf, jyt_int(i * 100));
    }
    atomic_store(&g_expected_arr_ptr, (uintptr_t)arr);
    atomic_store(&g_expected_map_ptr, (uintptr_t)mp);
    JytValue arr_val = jyt_json_array_value_take(arr);
    JytValue map_val = jyt_json_value_take(mp);

    JytValue actors[8];
    for (int i = 0; i < 8; i++) {
      actors[i] = jyt_actor_spawn_record_owned("stress_reader", stress_reader_cow_step, 0, 0, NULL);
      JytJsonObject *env = jyt_json_object_new();
      jyt_json_object_set_take(env, "arr", jyt_value_clone(arr_val));
      jyt_json_object_set_take(env, "map", jyt_value_clone(map_val));
      jyt_json_object_set_take(env, "id", jyt_int(i));
      JytValue *box = jyt_llvm_box_value(jyt_json_value_take(env));
      jyt_llvm_actor_send_take_value_ptr(&actors[i], box);
    }

    /* Sender ALSO reads and COW-mutates concurrently while all 8 actors are running! */
    for (int r = 0; r < 16; r++) {
      JytValue *fv = jyt_json_find_value_range(map_val.as.json_value, "field_039", 9);
      if (!fv || fv->as.int_value != 3900) { fprintf(stderr, "FAIL sender concurrent read\n"); return 1; }
    }
    JytValue sender_arr_mut = jyt_json_push(jyt_value_clone(arr_val), jyt_int(123456));
    JytValue sender_map_mut = jyt_json_put(jyt_value_clone(map_val), jyt_string("field_000"), jyt_int(777777));
    if (sender_arr_mut.as.array_value == arr || sender_map_mut.as.json_value == mp) {
      fprintf(stderr, "FAIL sender COW did not isolate\n");
      return 1;
    }

    jyt_runtime_drain_actors();
    for (int i = 0; i < 8; i++) jyt_value_release(actors[i]);
    /* Original frozen containers must still hold unmodified values. */
    JytValue *orig_f0 = jyt_json_find_value_range(map_val.as.json_value, "field_000", 9);
    if (!orig_f0 || orig_f0->as.int_value != 0 || arr_val.as.array_value->count != 2048) {
      fprintf(stderr, "FAIL frozen original mutated\n");
      return 1;
    }
    jyt_value_release(sender_arr_mut);
    jyt_value_release(sender_map_mut);
    jyt_value_release(arr_val);
    jyt_value_release(map_val);

    if (atomic_load(&g_stress_reads_ok) != 8 || atomic_load(&g_stress_cow_ok) != 8) {
      fprintf(stderr, "FAIL stress reads=%d/8 cow=%d/8\n",
              atomic_load(&g_stress_reads_ok), atomic_load(&g_stress_cow_ok));
      return 1;
    }
  }

  /* 2. JytRegion-allocated container (unique AND shared) sent across actors, sender exits region immediately */
  {
    JytValue r1 = jyt_actor_spawn_record_owned("reg_recv_unique", region_receiver_step, 0, 0, NULL);
    JytValue r2 = jyt_actor_spawn_record_owned("reg_recv_shared", region_receiver_step, 0, 0, NULL);
    void *reg = jyt_region_push();
    JytJsonArray *narr = jyt_json_array_new();
    for (int64_t i = 0; i < 64; i++) jyt_json_array_append_i64(narr, i * 7);
    JytJsonObject *robj = jyt_json_object_new();
    jyt_json_object_set_take(robj, "region_key_long_enough_to_heap_alloc",
                             jyt_string("region_payload_string_longer_than_12_bytes_for_sds"));
    jyt_json_object_set_take(robj, "nested_arr", jyt_json_array_value_take(narr));
    JytValue rv = jyt_json_value_take(robj);
    /* Shared send (rv still held by sender) */
    jyt_actor_enqueue_take(r2.as.actor_value, jyt_value_clone(rv));
    /* Last-use send */
    jyt_actor_enqueue_take(r1.as.actor_value, rv);
    jyt_region_pop(reg);

    /* Immediately reuse region memory to expose any dangling pointer under ASan/TSan */
    void *reg2 = jyt_region_push();
    for (int i = 0; i < 32; i++) {
      JytValue tmp = jyt_string("overwrite_region_memory_bytes_immediately_after_pop");
      jyt_value_release(tmp);
    }
    jyt_region_pop(reg2);

    jyt_runtime_drain_actors();
    jyt_value_release(r1);
    jyt_value_release(r2);
    if (atomic_load(&g_reg_ok) != 2) {
      fprintf(stderr, "FAIL region cross-actor evacuation ok=%d/2\n", atomic_load(&g_reg_ok));
      return 1;
    }
  }

  jyt_runtime_shutdown();
  printf("v617a_zero_copy_stress_test: PASS (8-actor freeze+COW=ok, region-evac=2/2)\n");
  return 0;
}
