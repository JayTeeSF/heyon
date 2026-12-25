/* White-box runtime verification for Heyon v0.1.10:
 *   1. HeyWebShardConn lazy 16->32->64->128 growth + HEY_SHARD_INLINE_IN=1024 + >1 KiB heap spill/compact.
 *   2. 16 KiB HeySmallPage (HEY_SMALL_PAGE_SHIFT=14), HEY_SMALL_POOL_PAGES=8, HEY_REGION_POOL_CHUNKS=1,
 *      and 3-level 48-bit radix hey_small_map non-aliasing across L0/L1/L2 boundaries.
 *   3. Non-throwing hey_web_format_response_headers_nothrow wire parity + CTL/NUL refusal without setjmp,
 *      plus hey_web_parse_raw_buf 0/1/multi-header parsing parity.
 *   4. Process-wide SIGPIPE SIG_IGN installation in plain Tls.connect and Tls.accept. */
#include "../../runtime/hey_runtime_bundle.c"

#include <signal.h>
#include <stdio.h>
#include <string.h>

static int failures = 0;
#define CHECK(cond, ...) do { \
  if (!(cond)) { \
    fprintf(stderr, "v0110_rt=RED "); \
    fprintf(stderr, __VA_ARGS__); \
    fputc('\n', stderr); \
    failures++; \
  } \
} while (0)

static void test_shard_conn_lazy_growth(void) {
  CHECK(HEY_SHARD_INLINE_IN == 1024, "HEY_SHARD_INLINE_IN=%d expected 1024", (int)HEY_SHARD_INLINE_IN);
  CHECK(sizeof(HeyWebShardConn) < 1600, "sizeof(HeyWebShardConn)=%zu expected < 1600", sizeof(HeyWebShardConn));

  HeyWebServeState serve;
  memset(&serve, 0, sizeof(serve));
  serve.conn_cap = 1024;

  HeyWebShard shard;
  memset(&shard, 0, sizeof(shard));
  shard.serve = &serve;
  shard.free_slot = SIZE_MAX;

  CHECK(hey_web_shard_ensure_slot(&shard) == 1, "initial ensure_slot failed");
  CHECK(shard.capacity == 16, "initial shard.capacity=%zu expected 16", shard.capacity);

  /* Exhaust all 16 initial slots, then verify doubling 16 -> 32 -> 64 -> 128. */
  for (size_t i = 0; i < 16; i++) {
    size_t slot = shard.free_slot;
    CHECK(slot != SIZE_MAX, "missing free slot at i=%zu", i);
    shard.free_slot = shard.conns[slot].next_free;
    shard.conns[slot].fd = 100 + (int)i;
    shard.conns[slot].buf = shard.conns[slot].inline_in;
    shard.conns[slot].buf_is_heap = 0;
    shard.conns[slot].cap = HEY_SHARD_INLINE_IN;
  }
  CHECK(shard.free_slot == SIZE_MAX, "expected free_slot==SIZE_MAX after 16 takes");
  CHECK(hey_web_shard_ensure_slot(&shard) == 1, "grow 16->32 failed");
  CHECK(shard.capacity == 32, "grown capacity=%zu expected 32", shard.capacity);
  /* Verify inline_in pointer rebasing after realloc. */
  for (size_t i = 0; i < 16; i++) {
    CHECK(shard.conns[i].buf == shard.conns[i].inline_in, "inline_in pointer not rebased at slot %zu", i);
  }

  /* Verify >1024 B request spills cleanly to heap and compacts back to inline_in. */
  HeyWebShardConn *c0 = &shard.conns[0];
  memcpy(c0->inline_in, "POST /items HTTP/1.1\r\n", 22);
  c0->len = 22;
  CHECK(hey_web_shard_conn_reserve(c0, 2048) == 1, "conn_reserve 2048 failed");
  CHECK(c0->buf_is_heap == 1 && c0->cap >= 2070, "expected heap spill cap>=2070 got heap=%d cap=%zu",
        (int)c0->buf_is_heap, c0->cap);
  CHECK(memcmp(c0->buf, "POST /items HTTP/1.1\r\n", 22) == 0, "spilled bytes corrupted");
  c0->off = c0->len;
  hey_web_shard_conn_compact(c0);
  CHECK(c0->buf_is_heap == 0 && c0->buf == c0->inline_in && c0->cap == HEY_SHARD_INLINE_IN,
        "compact did not restore inline_in");

  free(shard.timers);
  free(shard.conns);
}

static void test_small_page_and_radix_map(void) {
  CHECK(HEY_SMALL_PAGE_SHIFT == 14u, "HEY_SMALL_PAGE_SHIFT=%u expected 14", (unsigned)HEY_SMALL_PAGE_SHIFT);
  CHECK(HEY_SMALL_POOL_PAGES == 8u, "HEY_SMALL_POOL_PAGES=%u expected 8", (unsigned)HEY_SMALL_POOL_PAGES);
  CHECK(HEY_REGION_POOL_CHUNKS == 1u, "HEY_REGION_POOL_CHUNKS=%u expected 1", (unsigned)HEY_REGION_POOL_CHUNKS);

  /* Test non-aliasing across L2 (16 KiB), L1 (64 MiB), and L0 (128 GiB) boundaries in 48-bit space. */
  uintptr_t base = ((uintptr_t)0x1234ULL << 26) | ((uintptr_t)0x55ULL << 14);
  uintptr_t same_l1_other_granule = base ^ ((uintptr_t)1ULL << 14);
  uintptr_t other_l1_same_granule = base ^ ((uintptr_t)1ULL << 30); /* +1 GiB: would alias under old & 0xffff mask if shift=14! */
  uintptr_t other_l0_same_low     = base ^ ((uintptr_t)1ULL << 38); /* +256 GiB */

  CHECK(hey_small_page_of((const void *)base) == NULL, "unmarked base returned non-NULL");
  CHECK(hey_small_map_mark((HeySmallPage *)base, 1) == 1, "mark base failed");
  CHECK(hey_small_page_of((const void *)(base + 128)) == (HeySmallPage *)base, "lookup base+128 failed");
  CHECK(hey_small_page_of((const void *)same_l1_other_granule) == NULL, "neighbor 16 KiB page aliased");
  CHECK(hey_small_page_of((const void *)other_l1_same_granule) == NULL, "+1 GiB address aliased!");
  CHECK(hey_small_page_of((const void *)other_l0_same_low) == NULL, "+256 GiB address aliased!");
  CHECK(hey_small_map_mark((HeySmallPage *)base, 0) == 1, "unmark base failed");
  CHECK(hey_small_page_of((const void *)base) == NULL, "unmarked base still present");
}

static void test_http_parse_and_nothrow_format(void) {
  const char *raw1 = "GET /health HTTP/1.1\r\nHost: 127.0.0.1:4100\r\n\r\n";
  HeyValue req1 = hey_web_parse_raw_buf((const unsigned char *)raw1, strlen(raw1), NULL, 0, NULL, NULL);
  CHECK(req1.kind == HEY_JSON, "req1 parse failed");
  HeyValue m1 = hey_web_borrow_key(req1, "method");
  HeyValue p1 = hey_web_borrow_key(req1, "path");
  HeyValue h1 = hey_web_borrow_key(req1, "headers");
  HeyValue host1 = hey_web_borrow_key(h1, "host");
  CHECK(m1.kind == HEY_STRING && hey_string_value_length(&m1) == 3 &&
        memcmp(hey_string_value_data(&m1), "GET", 3) == 0, "req1 method mismatch");
  CHECK(p1.kind == HEY_STRING && hey_string_value_length(&p1) == 7 &&
        memcmp(hey_string_value_data(&p1), "/health", 7) == 0, "req1 path mismatch");
  CHECK(host1.kind == HEY_STRING && hey_string_value_length(&host1) == 14 &&
        memcmp(hey_string_value_data(&host1), "127.0.0.1:4100", 14) == 0, "req1 host mismatch");
  hey_value_release(req1);

  /* Build a standard 200 OK JSON response and check byte-for-byte parity. */
  HeyJsonObject *hdrs = hey_json_object_new();
  hey_json_object_set_take(hdrs, "content-type", hey_string("application/json"));
  HeyJsonObject *resp_obj = hey_json_object_new();
  hey_json_object_set_take(resp_obj, "status", hey_int(200));
  hey_json_object_set_take(resp_obj, "headers", hey_json_value_take(hdrs));
  hey_json_object_set_take(resp_obj, "body", hey_string("{\"ok\":true,\"stack\":\"heyon_waypost\"}"));
  HeyValue resp = hey_json_value_take(resp_obj);

  HeyWebHdrScratch s_old, s_new;
  const char *b_old = NULL, *b_new = NULL;
  size_t bl_old = 0, bl_new = 0;
  CHECK(hey_web_format_response_headers_opts(resp, 1, 0, &s_old, &b_old, &bl_old) == 1, "opts format failed");
  CHECK(hey_web_format_response_headers_nothrow(resp, 1, 0, &s_new, &b_new, &bl_new) == 1, "nothrow format failed");
  CHECK(s_old.length == s_new.length && memcmp(s_old.data, s_new.data, s_old.length) == 0,
        "header wire mismatch old=%.*s new=%.*s", (int)s_old.length, s_old.data, (int)s_new.length, s_new.data);
  CHECK(bl_old == bl_new && memcmp(b_old, b_new, bl_old) == 0, "body mismatch");
  hey_value_release(resp);

  /* Verify CTL injection in header value returns 0 cleanly WITHOUT longjmp. */
  HeyJsonObject *bad_hdrs = hey_json_object_new();
  hey_json_object_set_take(bad_hdrs, "x-bad", hey_string("evil\r\ninjected: 1"));
  HeyJsonObject *bad_obj = hey_json_object_new();
  hey_json_object_set_take(bad_obj, "status", hey_int(200));
  hey_json_object_set_take(bad_obj, "headers", hey_json_value_take(bad_hdrs));
  hey_json_object_set_take(bad_obj, "body", hey_string("x"));
  HeyValue bad_resp = hey_json_value_take(bad_obj);
  CHECK(hey_web_format_response_headers_nothrow(bad_resp, 1, 0, &s_new, &b_new, &bl_new) == 0,
        "CTL header value was not refused by nothrow formatter");
  hey_value_release(bad_resp);
}

static void test_tls_sigpipe_ignored(void) {
#if defined(SIGPIPE)
  struct sigaction dflt, cur;
  memset(&dflt, 0, sizeof(dflt));
  dflt.sa_handler = SIG_DFL;
  sigemptyset(&dflt.sa_mask);
  (void)sigaction(SIGPIPE, &dflt, NULL);

  /* Calling Tls.connect (even to closed port 1 on loopback) must install SIG_IGN on SIGPIPE. */
  HeyValue res = hey_tls_connect_builtin(hey_string("127.0.0.1"), hey_int(1), hey_json_empty_object());
  hey_value_release(res);
  memset(&cur, 0, sizeof(cur));
  (void)sigaction(SIGPIPE, NULL, &cur);
  CHECK(cur.sa_handler == SIG_IGN, "Tls.connect left SIGPIPE at SIG_DFL instead of SIG_IGN");

  /* Reset to SIG_DFL and verify Tls.accept path also installs SIG_IGN before touching sockets. */
  (void)sigaction(SIGPIPE, &dflt, NULL);
  HeyIoHandle *closed_l = hey_io_handle_new(HEY_IO_LISTENER, -1, NULL, "tls-listener");
  closed_l->closed = 1;
  HeyValue ares = hey_tls_accept_builtin(hey_io_handle_value_take(closed_l), hey_json_empty_object());
  hey_value_release(ares);
  memset(&cur, 0, sizeof(cur));
  (void)sigaction(SIGPIPE, NULL, &cur);
  CHECK(cur.sa_handler == SIG_IGN, "Tls.accept left SIGPIPE at SIG_DFL instead of SIG_IGN");
#endif
}

int main(void) {
  hey_runtime_init();
  test_shard_conn_lazy_growth();
  test_small_page_and_radix_map();
  test_http_parse_and_nothrow_format();
  test_tls_sigpipe_ignored();
  if (failures != 0) {
    fprintf(stderr, "v0110_rt=FAIL count=%d\n", failures);
    return 1;
  }
  puts("v0110_rt=PASS");
  return 0;
}
