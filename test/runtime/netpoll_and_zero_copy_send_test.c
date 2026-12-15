/* Runtime unit test for:
 *   1. Global shared kqueue/epoll netpoll parking for actor socket waits (zero spare OS threads).
 *   2. Zero-copy O(1) sole-owner actor message isolation (dense arrays & shaped records) + COW/region safety.
 *   3. Demand-paged 512 KB default HeyFiber virtual stacks.
 *   4. Vectorized 16-byte SIMD ASCII fast-path + multibyte edge cases in hey_bytes_are_utf8. */
#define HEY_RT_BUNDLE_TU 1
#include "hey_runtime_bundle.c"

#define TEST_ACTORS 128

static _Atomic uintptr_t g_recv_data_ptr = 0;
static _Atomic int64_t g_recv_last_elem = 0;
static _Atomic unsigned int g_inline_max_depth_seen = 0;
static _Atomic int g_inline_final_val = 0;
static _Atomic int g_inline_crash_ran = 0;
static HeyActor *g_chain_actors[8] = {0};
static HeyActor *g_crash_actor = NULL;

static long inline_crash_step(HeyValue *msg) {
  hey_llvm_release_value_ptr(msg);
  atomic_fetch_add(&g_inline_crash_ran, 1);
  hey_runtime_error("intentional inline receiver crash");
  return 0;
}

static long inline_chain_step(HeyValue *msg) {
  long hop = (msg && msg->kind == HEY_INT) ? msg->as.int_value : -1;
  hey_llvm_release_value_ptr(msg);
  unsigned int d = hey_turn.inline_turn_depth;
  unsigned int prev = atomic_load(&g_inline_max_depth_seen);
  while (d > prev && !atomic_compare_exchange_weak(&g_inline_max_depth_seen, &prev, d)) {}
  if (hop == 1 && g_crash_actor) {
    /* Trigger a crashing inline receiver mid-chain; must NOT crash sender or subsequent hops. */
    hey_actor_enqueue_take(g_crash_actor, hey_int(999));
  }
  if (hop >= 0 && hop < 7 && g_chain_actors[hop + 1]) {
    hey_actor_enqueue_take(g_chain_actors[hop + 1], hey_int(hop + 1));
  } else if (hop == 7) {
    atomic_store(&g_inline_final_val, 777);
  }
  return 0;
}

static long zero_copy_receiver_step(HeyValue *msg) {
  if (msg && msg->kind == HEY_ARRAY && msg->as.array_value) {
    HeyJsonArray *a = msg->as.array_value;
    atomic_store(&g_recv_data_ptr, (uintptr_t)a->storage.raw_data);
    if (a->count > 0 && hey_json_array_repr(a) == HEY_ARRAY_REPR_I64) {
      atomic_store(&g_recv_last_elem, a->storage.i64_items[a->count - 1]);
    }
  }
  hey_llvm_release_value_ptr(msg);
  return 0;
}

#if HEY_FIBERS_SUPPORTED
static int g_fds[TEST_ACTORS][2];
static _Atomic int g_ready_count = 0;
static _Atomic int g_done_count = 0;
static _Atomic int g_sum = 0;
static _Atomic int g_timeouts = 0;
static int g_shared_fds[2];
static _Atomic int g_shared_ready = 0;
static _Atomic int g_shared_done = 0;
static int g_cancel_fds[2];
static _Atomic int g_cancel_parked = 0;
static _Atomic int g_cancel_rc = 99;
static _Atomic int g_cancel_err = 0;

static long shared_fd_actor_step(HeyValue *msg) {
  hey_llvm_release_value_ptr(msg);
  atomic_fetch_add(&g_shared_ready, 1);
  if (hey_wait_fd_readable(g_shared_fds[0], 5000) == 1) {
    unsigned char ch = 0;
    if (read(g_shared_fds[0], &ch, 1) == 1) atomic_fetch_add(&g_shared_done, 1);
  }
  return 0;
}

static long cancel_infinite_actor_step(HeyValue *msg) {
  hey_llvm_release_value_ptr(msg);
  atomic_store(&g_cancel_parked, 1);
  errno = 0;
  int rc = hey_wait_fd_readable(g_cancel_fds[0], -1);
  atomic_store(&g_cancel_err, errno);
  atomic_store(&g_cancel_rc, rc);
  return 0;
}

static long netpoll_actor_step(HeyValue *msg) {
  long idx = (msg && msg->kind == HEY_INT) ? msg->as.int_value : -1;
  hey_llvm_release_value_ptr(msg);
  if (idx < 0 || idx >= TEST_ACTORS) return 0;
  int rfd = g_fds[idx][0];
  if (idx == 0) {
    /* Verify timeout expiry removes kqueue/epoll registration cleanly before real wakeup. */
    int tmo = hey_wait_fd_readable(rfd, 15);
    if (tmo == 0) atomic_fetch_add(&g_timeouts, 1);
  }
  atomic_fetch_add(&g_ready_count, 1);
  int ready = hey_wait_fd_readable(rfd, 5000);
  if (ready == 1) {
    unsigned char byte = 0;
    if (read(rfd, &byte, 1) == 1) {
      atomic_fetch_add(&g_sum, (int)byte);
      atomic_fetch_add(&g_done_count, 1);
    }
  }
  return 0;
}
#endif

static int test_simd_utf8(void) {
  unsigned char buf[4128];
  memset(buf, 'A', sizeof(buf));
  for (size_t off = 0; off < 16; off++) {
    if (!hey_bytes_are_utf8(buf + off, 4096)) return 1;
    /* Valid 2-byte, 3-byte, and 4-byte UTF-8 straddling 16-byte lanes */
    unsigned char *p = buf + off + 15;
    p[0] = 0xC3; p[1] = 0xA9;                         /* U+00E9 */
    p[16] = 0xE2; p[17] = 0x82; p[18] = 0xAC;         /* U+20AC */
    p[31] = 0xF0; p[32] = 0x9F; p[33] = 0x9A; p[34] = 0x80; /* U+1F680 */
    if (!hey_bytes_are_utf8(buf + off, 4096)) return 2;
    /* Invalid: lone continuation byte */
    p[64] = 0x80;
    if (hey_bytes_are_utf8(buf + off, 4096)) return 3;
    p[64] = 'A';
    /* Invalid: overlong 2-byte */
    p[64] = 0xC0; p[65] = 0xAF;
    if (hey_bytes_are_utf8(buf + off, 4096)) return 4;
    p[64] = 'A'; p[65] = 'A';
    /* Invalid: UTF-16 surrogate U+D800 */
    p[64] = 0xED; p[65] = 0xA0; p[66] = 0x80;
    if (hey_bytes_are_utf8(buf + off, 4096)) return 5;
    p[64] = 'A'; p[65] = 'A'; p[66] = 'A';
    /* Invalid: > U+10FFFF */
    p[64] = 0xF4; p[65] = 0x90; p[66] = 0x80; p[67] = 0x80;
    if (hey_bytes_are_utf8(buf + off, 4096)) return 6;
    /* Truncated multibyte at end */
    buf[off + 99] = 0xE2; buf[off + 100] = 0x82;
    if (hey_bytes_are_utf8(buf + off, 101)) return 7;
    memset(buf, 'A', sizeof(buf));
  }
  return 0;
}

static int test_zero_copy_isolate(void) {
  /* 1. Sole-owner dense I64 array moves in O(1) with identical header + data pointers. */
  HeyJsonArray *raw = hey_json_array_new();
  for (int64_t i = 0; i < 4096; i++) hey_json_array_append_i64(raw, i * 3);
  void *orig_data = raw->storage.raw_data;
  HeyValue v = hey_json_array_value_take(raw);
  HeyValue iso = hey_value_isolate_owned(v);
  if (iso.as.array_value != raw || iso.as.array_value->storage.raw_data != orig_data) return 10;
  if (iso.as.array_value->count != 4096 || iso.as.array_value->storage.i64_items[4095] != 4095 * 3) return 11;

  /* 2. Shared array (refs == 2) freezes in place (sticky atomic RC) and shares O(1) with zero deep copy,
   *    while mutating either side triggers COW isolation leaving the other untouched. */
  HeyValue alias = hey_value_clone(iso);
  HeyValue iso_shared = hey_value_isolate_owned(iso);
  if (iso_shared.as.array_value != alias.as.array_value) return 12;
  if (iso_shared.as.array_value->storage.raw_data != alias.as.array_value->storage.raw_data) return 13;
  if ((__atomic_load_n(&alias.as.array_value->refs, __ATOMIC_ACQUIRE) & HEY_RC_SHARED_ATOMIC_BIT_SZ) == 0) return 17;
  if (hey_rc_array_is_unique(alias.as.array_value)) return 18;
  /* Mutating receiver must COW-copy; sender alias retains original value. */
  HeyValue mutated = hey_json_push(iso_shared, hey_int(777777));
  if (mutated.as.array_value == alias.as.array_value) return 19;
  if (alias.as.array_value->count != 4096 || mutated.as.array_value->count != 4097) return 20;
  if (mutated.as.array_value->storage.i64_items[4096] != 777777) return 21;
  hey_value_release(mutated);
  /* Even after refcount drops back to 1, sticky shared bit still forces COW on sender mutation. */
  if (hey_rc_array_is_unique(alias.as.array_value)) return 22;
  HeyValue sender_mut = hey_json_push(alias, hey_int(888888));
  if (sender_mut.as.array_value->count != 4097 || sender_mut.as.array_value->storage.i64_items[4096] != 888888) return 23;
  hey_value_release(sender_mut);

  /* 2b. Shared large map (>= 16 keys) freezes O(1) with pre-sealed shape_id & hash index + COW isolation. */
  HeyJsonObject *big_map = hey_json_object_new();
  for (int i = 0; i < 32; i++) {
    char kbuf[32];
    snprintf(kbuf, sizeof(kbuf), "k_%03d", i);
    hey_json_object_set_take(big_map, kbuf, hey_int(i * 10));
  }
  HeyValue mv = hey_json_value_take(big_map);
  HeyValue mv_alias = hey_value_clone(mv);
  HeyValue mv_iso = hey_value_isolate_owned(mv);
  if (mv_iso.as.json_value != mv_alias.as.json_value) return 24;
  if ((__atomic_load_n(&mv_alias.as.json_value->refs, __ATOMIC_ACQUIRE) & HEY_RC_SHARED_ATOMIC_BIT32) == 0) return 25;
  if (mv_alias.as.json_value->shape_id == 0 || mv_alias.as.json_value->index == NULL) return 26;
  HeyValue mv_mut = hey_json_put(mv_iso, hey_string("k_000"), hey_int(9999));
  if (mv_mut.as.json_value == mv_alias.as.json_value) return 27;
  HeyValue *orig_k0 = hey_json_find_value_range(mv_alias.as.json_value, "k_000", 5);
  HeyValue *mut_k0 = hey_json_find_value_range(mv_mut.as.json_value, "k_000", 5);
  if (!orig_k0 || orig_k0->as.int_value != 0 || !mut_k0 || mut_k0->as.int_value != 9999) return 28;
  hey_value_release(mv_mut);
  hey_value_release(mv_alias);

  /* 3. Sole-owner shaped record (Result.ok) stays shaped and allocates zero blocks. */
  HeyValue res = hey_result_ok_take(hey_int(99));
  HeyJsonObject *orig_obj = res.as.json_value;
  if (!hey_json_object_is_shaped(orig_obj)) return 14;
  HeyValue iso_res = hey_value_isolate_owned(res);
  if (iso_res.as.json_value != orig_obj || !hey_json_object_is_shaped(iso_res.as.json_value)) return 15;
  hey_value_release(iso_res);

  /* 4. Region-carved container promotes to heap instead of moving a region slab pointer across actors. */
  void *reg = hey_region_push();
  HeyValue reg_arr = hey_json_empty_array();
  reg_arr = hey_json_push(reg_arr, hey_int(7));
  HeyJsonArray *reg_ptr = reg_arr.as.array_value;
  HeyValue iso_reg = hey_value_isolate_owned(reg_arr);
  hey_region_pop(reg);
  if (iso_reg.as.array_value == reg_ptr || hey_json_array_in_region(iso_reg.as.array_value)) return 16;
  hey_value_release(iso_reg);
  return 0;
}

int main(void) {
  setenv("HEY_WORKERS", "4", 1);
  setenv("HEY_MAX_BLOCKING_THREADS", "0", 1);
  hey_runtime_init();

  int utf8_rc = test_simd_utf8();
  if (utf8_rc != 0) { fprintf(stderr, "FAIL utf8 rc=%d\n", utf8_rc); return 1; }

  int iso_rc = test_zero_copy_isolate();
  if (iso_rc != 0) { fprintf(stderr, "FAIL zero_copy_isolate rc=%d\n", iso_rc); return 1; }

  {
    HeyJsonArray *sent_arr = hey_json_array_new();
    for (int64_t i = 0; i < 1024; i++) hey_json_array_append_i64(sent_arr, i + 100);
    uintptr_t orig_raw = (uintptr_t)sent_arr->storage.raw_data;
    HeyValue recv_actor = hey_actor_spawn_record_owned("zc_recv", zero_copy_receiver_step, 0, 0, NULL);
    HeyValue *msg_box = hey_llvm_box_value(hey_json_array_value_take(sent_arr));
    /* L-ACT-36 Gap A: unique-owner send_take steals *msg_box with zero copy (refs stays 1). */
    hey_llvm_actor_send_take_value_ptr(&recv_actor, msg_box);
    hey_runtime_drain_actors();
    if (atomic_load(&g_recv_data_ptr) != orig_raw || atomic_load(&g_recv_last_elem) != 1123) {
      fprintf(stderr, "FAIL cross-thread zero-copy send_take ptr=%lx/%lx elem=%lld\n",
              (unsigned long)atomic_load(&g_recv_data_ptr), (unsigned long)orig_raw,
              (long long)atomic_load(&g_recv_last_elem));
      return 1;
    }
    /* Soundness Invariant #1: shared box (box_refs > 0) must NOT be stolen or mutated by send_take. */
    HeyValue recv_actor2 = hey_actor_spawn_record_owned("zc_recv2", zero_copy_receiver_step, 0, 0, NULL);
    HeyJsonArray *shared_arr = hey_json_array_new();
    for (int64_t i = 0; i < 512; i++) hey_json_array_append_i64(shared_arr, i + 200);
    uintptr_t shared_raw = (uintptr_t)shared_arr->storage.raw_data;
    HeyValue *shared_box = hey_llvm_box_value(hey_json_array_value_take(shared_arr));
    hey_llvm_box_retain(shared_box); /* box_refs == 1 */
    atomic_store(&g_recv_data_ptr, 0);
    atomic_store(&g_recv_last_elem, 0);
    hey_llvm_actor_send_take_value_ptr(&recv_actor2, shared_box);
    hey_runtime_drain_actors();
    if (shared_box->kind != HEY_ARRAY || shared_box->as.array_value != shared_arr ||
        atomic_load(&g_recv_data_ptr) != shared_raw || atomic_load(&g_recv_last_elem) != 711) {
      fprintf(stderr, "FAIL send_take box_refs guard kind=%d ptr=%lx/%lx elem=%lld\n",
              (int)shared_box->kind, (unsigned long)atomic_load(&g_recv_data_ptr),
              (unsigned long)shared_raw, (long long)atomic_load(&g_recv_last_elem));
      return 1;
    }
    hey_llvm_release_value_ptr(shared_box);
    hey_value_release(recv_actor2);
    hey_value_release(recv_actor);
  }

  /* M1.3: Bounded inline idle turns (depth <= 4) + crash containment. */
  {
    atomic_store(&g_inline_max_depth_seen, 0);
    atomic_store(&g_inline_final_val, 0);
    atomic_store(&g_inline_crash_ran, 0);
    HeyValue chain_vals[8];
    for (int i = 0; i < 8; i++) {
      chain_vals[i] = hey_actor_spawn_record_owned("inline_hop", inline_chain_step, 0, 0, NULL);
      g_chain_actors[i] = chain_vals[i].as.actor_value;
    }
    HeyValue crash_val = hey_actor_spawn_record_owned("inline_crash", inline_crash_step, 0, 0, NULL);
    g_crash_actor = crash_val.as.actor_value;
    hey_runtime_error_silence_push();
    hey_actor_enqueue_take(g_chain_actors[0], hey_int(0));
    hey_runtime_drain_actors();
    hey_runtime_error_silence_pop();
    g_crash_actor = NULL;
    for (int i = 0; i < 8; i++) {
      g_chain_actors[i] = NULL;
      hey_value_release(chain_vals[i]);
    }
    hey_value_release(crash_val);
    unsigned int max_d = atomic_load(&g_inline_max_depth_seen);
    unsigned long long inline_cnt = atomic_load(&hey_worker_pool.inline_turns);
    if (atomic_load(&g_inline_final_val) != 777 || atomic_load(&g_inline_crash_ran) != 1 ||
        inline_cnt == 0 || max_d == 0 || max_d > HEY_INLINE_TURN_MAX_DEPTH) {
      fprintf(stderr, "FAIL M1.3 inline turns final=%d crash=%d inline_cnt=%llu max_depth=%u\n",
              atomic_load(&g_inline_final_val), atomic_load(&g_inline_crash_ran),
              inline_cnt, max_d);
      return 1;
    }
  }

#if HEY_FIBERS_SUPPORTED
  (void)hey_fibers_enabled();
#if HEY_FIBER_TSAN
  size_t expected_stack = (size_t)1 << 20;
#else
  size_t expected_stack = (size_t)512 << 10;
#endif
  if (hey_fiber_stack_bytes != expected_stack) {
    fprintf(stderr, "FAIL fiber_stack_bytes=%zu expected=%zu\n", hey_fiber_stack_bytes, expected_stack);
    return 1;
  }

  for (int i = 0; i < TEST_ACTORS; i++) {
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_fds[i]) != 0) {
      perror("socketpair");
      return 1;
    }
  }
  HeyValue actors[TEST_ACTORS];
  for (int i = 0; i < TEST_ACTORS; i++) {
    actors[i] = hey_actor_spawn_record_owned("netpoll_waiter", netpoll_actor_step, 0, 0, NULL);
    hey_actor_enqueue_take(actors[i].as.actor_value, hey_int(i));
  }
  /* Wait briefly so actors park on kqueue/epoll (on 4 workers with 0 spare threads, all 128 park via fibers!). */
  for (int spin = 0; spin < 500 && atomic_load(&g_ready_count) < TEST_ACTORS; spin++) {
    struct timespec ts = {0, 2000000L};
    nanosleep(&ts, NULL);
  }
  if (atomic_load(&g_ready_count) != TEST_ACTORS) {
    fprintf(stderr, "FAIL only %d/%d actors reached wait_fd on 4 workers (0 spare threads)\n",
            atomic_load(&g_ready_count), TEST_ACTORS);
    return 1;
  }
  if (atomic_load(&g_timeouts) != 1) {
    fprintf(stderr, "FAIL expected 1 timeout test wakeup, got %d\n", atomic_load(&g_timeouts));
    return 1;
  }
  /* Wake in reverse order so out-of-order readiness exercises kqueue/epoll + timer heap removal. */
  int expected_sum = 0;
  for (int i = TEST_ACTORS - 1; i >= 0; i--) {
    unsigned char b = (unsigned char)((i % 100) + 1);
    expected_sum += (int)b;
    if (write(g_fds[i][1], &b, 1) != 1) { perror("write"); return 1; }
  }
  hey_runtime_drain_actors();
  for (int i = 0; i < TEST_ACTORS; i++) {
    hey_value_release(actors[i]);
    close(g_fds[i][0]);
    close(g_fds[i][1]);
  }
  if (atomic_load(&g_done_count) != TEST_ACTORS || atomic_load(&g_sum) != expected_sum) {
    fprintf(stderr, "FAIL done=%d/%d sum=%d/%d\n",
            atomic_load(&g_done_count), TEST_ACTORS, atomic_load(&g_sum), expected_sum);
    return 1;
  }
  if (atomic_load(&hey_worker_pool.handoffs) != 0) {
    fprintf(stderr, "FAIL expected 0 OS thread handoffs under fiber netpoll, got %llu\n",
            (unsigned long long)atomic_load(&hey_worker_pool.handoffs));
    return 1;
  }

  /* Shared-fd test: 8 actors waiting on the SAME socketpair fd on 4 workers never overwrite udata/epoll slot. */
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_shared_fds) != 0) return 1;
  HeyValue shared_actors[8];
  for (int i = 0; i < 8; i++) {
    shared_actors[i] = hey_actor_spawn_record_owned("shared_fd_waiter", shared_fd_actor_step, 0, 0, NULL);
    hey_actor_enqueue_take(shared_actors[i].as.actor_value, hey_int(i));
  }
  for (int spin = 0; spin < 200 && atomic_load(&g_shared_ready) < 8; spin++) {
    struct timespec ts = {0, 2000000L};
    nanosleep(&ts, NULL);
  }
  if (write(g_shared_fds[1], "12345678", 8) != 8) return 1;
  hey_runtime_drain_actors();
  for (int i = 0; i < 8; i++) hey_value_release(shared_actors[i]);
  close(g_shared_fds[0]);
  close(g_shared_fds[1]);
  if (atomic_load(&g_shared_done) != 8) {
    fprintf(stderr, "FAIL shared_fd done=%d/8\n", atomic_load(&g_shared_done));
    return 1;
  }

  /* Infinite-wait shutdown cancellation test: hey_worker_pool_shutdown cancels infinite netpoll wait with ECANCELED. */
  if (socketpair(AF_UNIX, SOCK_STREAM, 0, g_cancel_fds) != 0) return 1;
  HeyValue cancel_actor = hey_actor_spawn_record_owned("cancel_waiter", cancel_infinite_actor_step, 0, 0, NULL);
  hey_actor_enqueue_take(cancel_actor.as.actor_value, hey_int(0));
  for (int spin = 0; spin < 200 && atomic_load(&g_cancel_parked) == 0; spin++) {
    struct timespec ts = {0, 2000000L};
    nanosleep(&ts, NULL);
  }
  struct timespec settle = {0, 10000000L};
  nanosleep(&settle, NULL);
  hey_worker_pool_shutdown();
  hey_value_release(cancel_actor);
  close(g_cancel_fds[0]);
  close(g_cancel_fds[1]);
  if (atomic_load(&g_cancel_rc) != -1 || atomic_load(&g_cancel_err) != ECANCELED) {
    fprintf(stderr, "FAIL shutdown cancel rc=%d err=%d\n",
            atomic_load(&g_cancel_rc), atomic_load(&g_cancel_err));
    return 1;
  }
#endif

  hey_runtime_shutdown();
  printf("netpoll_and_zero_copy_send_test: PASS (utf8=ok, zero_copy=ok, stack=512KB, netpoll=%d actors on 4 threads / 0 handoffs)\n",
         TEST_ACTORS);
  return 0;
}
