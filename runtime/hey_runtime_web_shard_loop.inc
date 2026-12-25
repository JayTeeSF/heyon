// SPDX-License-Identifier: Apache-2.0
/* Thread-per-core shared-nothing kqueue/epoll HTTP/1.1 event loop for Web.serve.
 *
 * Each worker shard owns its own kqueue/epoll descriptor, connection slab,
 * min-heap deadline timer, isolated `armed` routes copy, and TLS allocator
 * turn scope. No central mutex, condvar, or wake-pipe sits on the request path.
 *
 * - Linux (`per_worker_listeners` via SO_REUSEPORT): every shard accepts
 *   directly from its own listener fd with zero cross-thread handoff.
 * - Single worker or finite `max_requests >= 0`: one shard owns `listen_fd`
 *   directly with zero handoff.
 * - Multi-worker shared listener (macOS/BSD default, explicit `listener:`,
 *   or ephemeral `port: 0`): one lightweight acceptor distributes accepted fds
 *   round-robin into per-shard lock-free SPSC rings and wakes shards via
 *   EVFILT_USER (kqueue) or eventfd (Linux). Keep-alive requests never cross
 *   threads.
 */

#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#define HEY_WEB_SHARD_SUPPORTED 1
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
#define HEY_WEB_SHARD_KQUEUE 1
#else
#define HEY_WEB_SHARD_EPOLL 1
#include <sys/eventfd.h>
#endif
#endif

#if defined(HEY_WEB_SHARD_SUPPORTED)

enum {
  HEY_SHARD_SLOT_BITS = 17,
  HEY_SHARD_EVENT_BATCH = 128,
  HEY_SHARD_KQ_CHANGES = 64,
  HEY_SHARD_INLINE_IN = 1024,
  HEY_SHARD_READ_HINT_MAX = 65536,
  HEY_SHARD_RING_CAP_MAX = 4096,
  HEY_SHARD_RING_CAP_MIN = 128,
  HEY_SHARD_WAKE_IDENT = 0x57414b45u,
  HEY_SHARD_IDLE_COLLECT_MS = 50,
  HEY_SHARD_COUNT_FLUSH_BATCH = 64
};
#define HEY_SHARD_SLOT_MASK ((((uintptr_t)1) << HEY_SHARD_SLOT_BITS) - 1)

typedef struct {
  char *buf;               /* points to inline_in or heap allocation */
  size_t off;              /* unread cursor inside buf[off .. len) */
  size_t len;
  size_t cap;
  char *out;               /* only allocated on partial write / EAGAIN */
  size_t out_len;
  size_t out_off;
  const char *static_out;  /* non-owned refusal bytes if out == NULL */
  uintptr_t token;
  size_t next_free;
  size_t timer_index;
  unsigned long long deadline;
  int fd;
  uint8_t buf_is_heap;
  uint8_t write_armed;
  uint8_t keep_alive;
  uint8_t read_closed;
  uint8_t peer_len;
  uint16_t count_completed;
  char peer[128];
  char inline_in[HEY_SHARD_INLINE_IN + 1];
} HeyWebShardConn;
_Static_assert(sizeof(((HeyWebShardConn *)0)->peer) <= 256u, "peer_len uint8_t must hold strlen(peer)");

typedef struct HeyWebShard {
  HeyWebServeState *serve;
  HeyValue armed;
  HeyValue shared_armed;   /* optional process-lifetime immortal armed routes for max_requests < 0 */
  HeyValue worker_resource;/* per-shard resource when dispatch_takes_parsed avoids mutating armed */
  HeyValue *armed_box;     /* pre-boxed isolated armed routes for O(1) retain per request */
  int armed_is_shared_immortal;
  int worker_resource_on_shard;
  HeyWebWorkerHooks hooks;
  int resource_opened;
  int queue;
  int listen_fd;           /* >= 0 if this shard accepts directly */
  int direct_accept;
  int listening;
  int wake_fd;             /* eventfd on Linux when !direct_accept */
  int inherit_checked;
  int set_per_socket;
  HeyWebShardConn *conns;
  uint32_t *timers;
  size_t capacity;
  size_t free_slot;
  size_t active;
  size_t timer_count;
  unsigned long long batch_now_ns;
  unsigned long long last_active_ns;
  long pending_completed;
  long pending_failed;
  int idle_collected;
#if defined(HEY_WEB_SHARD_KQUEUE)
  struct kevent changes[HEY_SHARD_KQ_CHANGES];
  int changes_len;
#endif
  /* Lock-free SPSC ring (acceptor -> shard) used only when !direct_accept. */
  _Atomic uint32_t ring_head;
  _Atomic uint32_t ring_tail;
  _Atomic int wake_armed;
  _Atomic int stop_requested;
  uint32_t ring_mask;
  int *ring_fds;
  pthread_t thread;
} HeyWebShard;

typedef struct {
  HeyWebServeState *serve;
  HeyWebShard *shards;
  long shard_count;
  int listen_fd;
  int inherit_checked;
  int set_per_socket;
} HeyWebAcceptorArg;

/* Atomic admission against state->conn_cap; keeps conns_live and conn_threads_peak exact. */
static inline int hey_web_shard_try_admit(HeyWebServeState *serve) {
  long cap = serve->conn_cap;
  long cur = atomic_load_explicit(&serve->conns_live, memory_order_relaxed);
  for (;;) {
    if (cur >= cap) return 0;
    if (atomic_compare_exchange_weak_explicit(&serve->conns_live, &cur, cur + 1,
                                              memory_order_relaxed, memory_order_relaxed)) {
      long next = cur + 1;
      long peak = atomic_load_explicit(&serve->conn_threads_peak, memory_order_relaxed);
      while (next > peak &&
             !atomic_compare_exchange_weak_explicit(&serve->conn_threads_peak, &peak, next,
                                                    memory_order_relaxed, memory_order_relaxed)) {}
      return 1;
    }
  }
}

static inline void hey_web_shard_release_admit(HeyWebServeState *serve) {
  atomic_fetch_sub_explicit(&serve->conns_live, 1, memory_order_relaxed);
}

static int hey_web_shard_set_nonblocking(int fd) {
  int flags = fcntl(fd, F_GETFL, 0);
  if (flags < 0) return 0;
  if (flags & O_NONBLOCK) return 1;
  return fcntl(fd, F_SETFL, flags | O_NONBLOCK) == 0;
}

static void hey_web_shard_prepare_listener(int fd, int is_unix) {
  (void)hey_web_shard_set_nonblocking(fd);
  hey_web_socket_suppress_sigpipe(fd);
  if (!is_unix) {
    int one = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  }
}

static inline void hey_web_shard_flush_counts(HeyWebShard *s) {
  if (s->pending_completed > 0) {
    atomic_fetch_add_explicit(&s->serve->completed, s->pending_completed, memory_order_relaxed);
    s->pending_completed = 0;
  }
  if (s->pending_failed > 0) {
    atomic_fetch_add_explicit(&s->serve->failed, s->pending_failed, memory_order_relaxed);
    s->pending_failed = 0;
  }
}

static inline void hey_web_shard_flush_counts_batched(HeyWebShard *s, int force) {
  if (force || s->serve->max_requests >= 0 || s->pending_failed > 0 ||
      s->pending_completed >= HEY_SHARD_COUNT_FLUSH_BATCH) {
    hey_web_shard_flush_counts(s);
  }
}

static void hey_web_shard_wake(HeyWebShard *s) {
  if (atomic_exchange_explicit(&s->wake_armed, 1, memory_order_acq_rel) != 0) return;
#if defined(HEY_WEB_SHARD_KQUEUE)
  struct kevent trig;
  EV_SET(&trig, HEY_SHARD_WAKE_IDENT, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
  (void)kevent(s->queue, &trig, 1, NULL, 0, NULL);
#elif defined(HEY_WEB_SHARD_EPOLL)
  if (s->wake_fd >= 0) {
    uint64_t one = 1;
    ssize_t r;
    do { r = write(s->wake_fd, &one, sizeof(one)); } while (r < 0 && errno == EINTR);
  }
#endif
}

static int hey_web_shard_ring_push(HeyWebShard *s, int fd) {
  uint32_t tail = atomic_load_explicit(&s->ring_tail, memory_order_relaxed);
  uint32_t next = (tail + 1u) & s->ring_mask;
  uint32_t head = atomic_load_explicit(&s->ring_head, memory_order_acquire);
  if (next == head) return 0;
  s->ring_fds[tail] = fd;
  atomic_store_explicit(&s->ring_tail, next, memory_order_release);
  hey_web_shard_wake(s);
  return 1;
}

static int hey_web_shard_ring_pop(HeyWebShard *s, int *fd_out) {
  uint32_t head = atomic_load_explicit(&s->ring_head, memory_order_relaxed);
  uint32_t tail = atomic_load_explicit(&s->ring_tail, memory_order_acquire);
  if (head == tail) return 0;
  *fd_out = s->ring_fds[head];
  atomic_store_explicit(&s->ring_head, (head + 1u) & s->ring_mask, memory_order_release);
  return 1;
}

/* ---- min-heap timers ---- */

static inline void hey_web_shard_timer_place(HeyWebShard *s, size_t index, uint32_t slot) {
  s->timers[index] = slot;
  s->conns[slot].timer_index = index;
}

static void hey_web_shard_timer_reorder(HeyWebShard *s, size_t index) {
  uint32_t slot = s->timers[index];
  unsigned long long deadline = s->conns[slot].deadline;
  while (index > 0) {
    size_t parent = (index - 1) / 2;
    if (s->conns[s->timers[parent]].deadline <= deadline) break;
    hey_web_shard_timer_place(s, index, s->timers[parent]);
    index = parent;
  }
  for (;;) {
    size_t child = index * 2 + 1;
    if (child >= s->timer_count) break;
    if (child + 1 < s->timer_count &&
        s->conns[s->timers[child + 1]].deadline < s->conns[s->timers[child]].deadline) child++;
    if (deadline <= s->conns[s->timers[child]].deadline) break;
    hey_web_shard_timer_place(s, index, s->timers[child]);
    index = child;
  }
  hey_web_shard_timer_place(s, index, slot);
}

static void hey_web_shard_timer_remove(HeyWebShard *s, HeyWebShardConn *c) {
  size_t index = c->timer_index;
  if (index == SIZE_MAX) return;
  c->timer_index = SIZE_MAX;
  s->timer_count--;
  if (index == s->timer_count) return;
  hey_web_shard_timer_place(s, index, s->timers[s->timer_count]);
  hey_web_shard_timer_reorder(s, index);
}

static void hey_web_shard_timer_arm(HeyWebShard *s, HeyWebShardConn *c, long timeout_ms) {
  unsigned long long now = s->batch_now_ns;
  unsigned long long ms = timeout_ms > 0 ? (unsigned long long)timeout_ms : 5000;
  unsigned long long next_deadline = ms <= (ULLONG_MAX - now) / 1000000ULL ? now + ms * 1000000ULL : ULLONG_MAX;
  if (c->timer_index != SIZE_MAX && next_deadline >= c->deadline) {
    unsigned long long slack = (ms * 1000000ULL) / 8ULL;
    if (next_deadline - c->deadline < slack) return;
  }
  c->deadline = next_deadline;
  if (c->timer_index == SIZE_MAX) {
    uint32_t slot = (uint32_t)(c - s->conns);
    hey_web_shard_timer_place(s, s->timer_count++, slot);
  }
  hey_web_shard_timer_reorder(s, c->timer_index);
}

/* ---- kqueue batched changelist / epoll ctl ---- */

static void hey_web_shard_conn_reset_out(HeyWebShardConn *c);
static void hey_web_shard_drop(HeyWebShard *s, HeyWebShardConn *c);

#if defined(HEY_WEB_SHARD_KQUEUE)
static void hey_web_shard_kq_flush_changes(HeyWebShard *s) {
  int n = s->changes_len;
  if (n == 0) return;
  struct kevent receipts[HEY_SHARD_KQ_CHANGES];
  for (int i = 0; i < n; i++) s->changes[i].flags |= EV_RECEIPT;
  struct timespec zero = {0, 0};
  int got;
  do { got = kevent(s->queue, s->changes, n, receipts, n, &zero); } while (got < 0 && errno == EINTR);
  s->changes_len = 0;
  for (int i = 0; i < got; i++) {
    if ((receipts[i].flags & EV_ERROR) && receipts[i].data != 0) {
      uintptr_t tok = (uintptr_t)receipts[i].udata;
      size_t slot = (size_t)(tok & HEY_SHARD_SLOT_MASK) - 2;
      if (tok >= 2 && slot < s->capacity && s->conns[slot].fd >= 0 && s->conns[slot].token == tok) {
        hey_web_shard_drop(s, &s->conns[slot]);
      }
    }
  }
}

static void hey_web_shard_kq_change(HeyWebShard *s, int fd, int16_t filter, uint16_t flags, uintptr_t token) {
  if (s->changes_len == HEY_SHARD_KQ_CHANGES) hey_web_shard_kq_flush_changes(s);
  __typeof__(s->changes[0].udata) udata = (__typeof__(s->changes[0].udata))token;
  EV_SET(&s->changes[s->changes_len], (uintptr_t)fd, filter, flags, 0, 0, udata);
  s->changes_len++;
}

static void hey_web_shard_kq_forget(HeyWebShard *s, int fd) {
  int kept = 0;
  for (int i = 0; i < s->changes_len; i++) {
    if (s->changes[i].filter != EVFILT_USER && (int)s->changes[i].ident == fd) continue;
    if (kept != i) s->changes[kept] = s->changes[i];
    kept++;
  }
  s->changes_len = kept;
}
#endif

static int hey_web_shard_arm_write(HeyWebShard *s, HeyWebShardConn *c) {
  if (c->write_armed) return 1;
  c->write_armed = 1;
#if defined(HEY_WEB_SHARD_KQUEUE)
  hey_web_shard_kq_change(s, c->fd, EVFILT_WRITE, EV_ADD | EV_ONESHOT, c->token);
  return 1;
#elif defined(HEY_WEB_SHARD_EPOLL)
  struct epoll_event ev;
  ev.events = EPOLLIN | EPOLLRDHUP | EPOLLOUT | EPOLLET;
  ev.data.u64 = (uint64_t)c->token;
  return epoll_ctl(s->queue, EPOLL_CTL_MOD, c->fd, &ev) == 0;
#endif
}

static void hey_web_shard_disarm_write(HeyWebShard *s, HeyWebShardConn *c) {
  if (!c->write_armed) return;
  c->write_armed = 0;
#if defined(HEY_WEB_SHARD_EPOLL)
  struct epoll_event ev;
  ev.events = EPOLLIN | EPOLLRDHUP | EPOLLET;
  ev.data.u64 = (uint64_t)c->token;
  (void)epoll_ctl(s->queue, EPOLL_CTL_MOD, c->fd, &ev);
#else
  (void)s;
#endif
}

/* ---- connection lifecycle ---- */

static void hey_web_shard_conn_reset_out(HeyWebShardConn *c) {
  if (c->out) { free(c->out); c->out = NULL; }
  c->static_out = NULL;
  c->out_len = 0;
  c->out_off = 0;
}

static void hey_web_shard_drop(HeyWebShard *s, HeyWebShardConn *c) {
  if (c->fd < 0) return;
  int fd = c->fd;
#if defined(HEY_WEB_SHARD_KQUEUE)
  hey_web_shard_kq_forget(s, fd);
#endif
  hey_web_shard_timer_remove(s, c);
  close(fd);
  c->fd = -1;
  if (c->buf_is_heap && c->buf) free(c->buf);
  c->buf = NULL;
  c->buf_is_heap = 0;
  c->off = 0;
  c->len = 0;
  c->cap = 0;
  hey_web_shard_conn_reset_out(c);
  c->write_armed = 0;
  c->next_free = s->free_slot;
  s->free_slot = (size_t)(c - s->conns);
  s->active--;
  hey_web_shard_release_admit(s->serve);
}

static int hey_web_shard_conn_reserve(HeyWebShardConn *c, size_t need_more) {
  if (!c->buf) {
    c->buf = c->inline_in;
    c->buf_is_heap = 0;
    c->cap = HEY_SHARD_INLINE_IN;
    c->off = 0;
    c->len = 0;
    c->inline_in[0] = '\0';
  }
  if (c->cap - c->len >= need_more) return 1;
  size_t next = c->cap * 2u;
  while (next - c->len < need_more) next *= 2u;
  char *grown;
  if (!c->buf_is_heap) {
    grown = (char *)malloc(next + 1u);
    if (!grown) return 0;
    if (c->len > 0) memcpy(grown, c->inline_in, c->len);
    grown[c->len] = '\0';
  } else {
    grown = (char *)realloc(c->buf, next + 1u);
    if (!grown) return 0;
  }
  c->buf = grown;
  c->buf_is_heap = 1;
  c->cap = next;
  return 1;
}

static void hey_web_shard_conn_compact(HeyWebShardConn *c) {
  if (c->off == 0u) return;
  if (c->off >= c->len) {
    if (c->buf_is_heap) {
      free(c->buf);
      c->buf = c->inline_in;
      c->buf_is_heap = 0;
      c->cap = HEY_SHARD_INLINE_IN;
    }
    c->off = 0u;
    c->len = 0u;
    c->inline_in[0] = '\0';
    return;
  }
  size_t rem = c->len - c->off;
  if (c->buf_is_heap && rem <= HEY_SHARD_INLINE_IN) {
    memcpy(c->inline_in, c->buf + c->off, rem);
    free(c->buf);
    c->buf = c->inline_in;
    c->buf_is_heap = 0;
    c->cap = HEY_SHARD_INLINE_IN;
  } else {
    memmove(c->buf, c->buf + c->off, rem);
  }
  c->off = 0u;
  c->len = rem;
  c->buf[rem] = '\0';
}

/* ---- output / zero-copy writev fast path ---- */

static int hey_web_shard_process_buffered(HeyWebShard *s, HeyWebShardConn *c);

static void hey_web_shard_queue_tail(HeyWebShard *s, HeyWebShardConn *c,
                                     const char *part1, size_t len1,
                                     const char *part2, size_t len2,
                                     size_t already_sent,
                                     int keep_alive, int count_completed) {
  size_t total = len1 + len2;
  size_t remain = total - already_sent;
  char *buf = (char *)malloc(remain);
  if (!buf) {
    s->pending_failed += 1;
    hey_web_shard_drop(s, c);
    return;
  }
  if (already_sent < len1) {
    size_t r1 = len1 - already_sent;
    memcpy(buf, part1 + already_sent, r1);
    if (len2 > 0) memcpy(buf + r1, part2, len2);
  } else {
    memcpy(buf, part2 + (already_sent - len1), remain);
  }
  c->out = buf;
  c->static_out = NULL;
  c->out_len = remain;
  c->out_off = 0;
  c->keep_alive = (uint8_t)keep_alive;
  c->count_completed = (uint16_t)count_completed;
  hey_web_shard_conn_compact(c);
  hey_web_shard_timer_arm(s, c, s->serve->read_timeout_ms);
  if (!hey_web_shard_arm_write(s, c)) {
    s->pending_failed += 1;
    hey_web_shard_drop(s, c);
  }
}

static int hey_web_shard_send_static(HeyWebShard *s, HeyWebShardConn *c,
                                     const char *data, size_t len) {
  ssize_t n = hey_web_send_socket(c->fd, data, len);
  if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    hey_web_shard_drop(s, c);
    return 0;
  }
  size_t wrote = n > 0 ? (size_t)n : 0;
  if (wrote >= len) {
    hey_web_shard_drop(s, c);
    return 0;
  }
  c->out = NULL;
  c->static_out = data + wrote;
  c->out_len = len - wrote;
  c->out_off = 0;
  c->keep_alive = 0;
  c->count_completed = 0;
  hey_web_shard_timer_arm(s, c, s->serve->read_timeout_ms);
  if (!hey_web_shard_arm_write(s, c)) hey_web_shard_drop(s, c);
  return 0;
}

static void hey_web_shard_flush_out(HeyWebShard *s, HeyWebShardConn *c) {
#if defined(HEY_WEB_SHARD_KQUEUE)
  c->write_armed = 0; /* EV_ONESHOT fired */
#endif
  const char *base = c->out ? c->out : c->static_out;
  if (!base) return;
  while (c->out_off < c->out_len) {
    ssize_t n = hey_web_send_socket(c->fd, base + c->out_off, c->out_len - c->out_off);
    if (n > 0) {
      c->out_off += (size_t)n;
      continue;
    }
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      hey_web_shard_timer_arm(s, c, s->serve->read_timeout_ms);
      if (!hey_web_shard_arm_write(s, c)) {
        s->pending_failed += 1;
        hey_web_shard_drop(s, c);
      }
      return;
    }
    s->pending_failed += 1;
    hey_web_shard_drop(s, c);
    return;
  }
  hey_web_shard_disarm_write(s, c);
  int keep = c->keep_alive;
  int count_done = (int)c->count_completed;
  hey_web_shard_conn_reset_out(c);
  if (count_done > 0) s->pending_completed += (long)count_done;
  if (!keep) {
    hey_web_shard_drop(s, c);
    return;
  }
  if (c->len > c->off) {
    (void)hey_web_shard_process_buffered(s, c);
  } else if (c->read_closed) {
    hey_web_shard_drop(s, c);
  } else {
    hey_web_shard_timer_arm(s, c, s->serve->keepalive_idle_ms);
  }
}

#define HEY_SHARD_BATCH_OUT 4096u

static int hey_web_shard_flush_batch(HeyWebShard *s, HeyWebShardConn *c,
                                     char *batch_out, size_t *batch_len, size_t *batch_reqs,
                                     int keep_after) {
  size_t blen = *batch_len;
  size_t breqs = *batch_reqs;
  if (blen == 0u) return 1;
  *batch_len = 0u;
  *batch_reqs = 0u;
  ssize_t n = hey_web_send_socket(c->fd, batch_out, blen);
  if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    s->pending_failed += (long)breqs;
    hey_web_shard_drop(s, c);
    return 0;
  }
  size_t wrote = n > 0 ? (size_t)n : 0u;
  if (wrote < blen) {
    hey_web_shard_queue_tail(s, c, batch_out, blen, NULL, 0, wrote, keep_after, (int)breqs);
    return 0;
  }
  s->pending_completed += (long)breqs;
  if (!keep_after) {
    hey_web_shard_drop(s, c);
    return 0;
  }
  return 1;
}

/* Executes one framed request inline on the shard thread inside a turn region.
 * Coalesces pipelined keep-alive responses into batch_out so bursts emit in 1 send() syscall.
 * Returns 1 if connection stays open & ready for further pipelined requests, 0 otherwise. */
static int hey_web_shard_dispatch_one(HeyWebShard *s, HeyWebShardConn *c,
                                      size_t req_len, int client_keepalive,
                                      char *batch_out, size_t *batch_len, size_t *batch_reqs) {
  HeyWebServeState *serve = s->serve;
  if (serve->resource_open && !s->resource_opened) {
    if (s->worker_resource_on_shard) {
      HeyValue resource = hey_nil();
      if (!hey_web_call_resource_hook(s->hooks.open, NULL, &resource)) {
        fprintf(stderr, "hey: Web.serve worker resource open failed; answering 503\n");
        atomic_fetch_add_explicit(&serve->failed, 1, memory_order_relaxed);
        if (!hey_web_shard_flush_batch(s, c, batch_out, batch_len, batch_reqs, 1)) return 0;
        c->off += req_len;
        hey_web_shard_conn_compact(c);
        return hey_web_shard_send_static(s, c, hey_web_connection_busy, sizeof(hey_web_connection_busy) - 1);
      }
      s->worker_resource = resource;
      s->resource_opened = 1;
    } else {
      if (!hey_web_worker_resource_open(serve, &s->hooks, &s->armed)) {
        if (!hey_web_shard_flush_batch(s, c, batch_out, batch_len, batch_reqs, 1)) return 0;
        c->off += req_len;
        hey_web_shard_conn_compact(c);
        return hey_web_shard_send_static(s, c, hey_web_connection_busy, sizeof(hey_web_connection_busy) - 1);
      }
      s->resource_opened = 1;
      if (s->armed_box) hey_llvm_release_value_ptr(s->armed_box);
      s->armed_box = hey_llvm_box_value(hey_value_clone(s->armed));
    }
  }
  int keep = serve->max_requests < 0 && serve->keepalive_enabled && client_keepalive;

  void *req_region = hey_region_push_turn();
  HeyValue response = hey_nil();
  const char *req_ptr = c->buf + c->off;
  if (serve->dispatch_takes_parsed && serve->invoker == hey_web_compiled_serve_invoker && s->armed_box &&
      serve->dispatch_fn.kind == HEY_CALLABLE && serve->dispatch_fn.as.callable_value &&
      serve->dispatch_fn.as.callable_value->entry) {
    const HeyValue *worker_res = s->resource_opened
        ? (s->worker_resource_on_shard ? &s->worker_resource : hey_web_borrow_key_ref(s->armed, "worker_resource"))
        : NULL;
    size_t peer_len = (size_t)c->peer_len;
    HeyValue parsed_req = hey_web_parse_raw_buf((const unsigned char *)req_ptr, req_len,
                                                peer_len ? c->peer : NULL, peer_len, worker_res, NULL);
    c->off += req_len;
    if (parsed_req.kind != HEY_NIL) {
      HeyValue *armed_arg = (s->armed_is_shared_immortal &&
                             (!serve->resource_open || s->worker_resource_on_shard))
          ? s->armed_box
          : hey_llvm_box_retain(s->armed_box);
      HeyValue *argv[] = {
        armed_arg,
        hey_llvm_box_value(parsed_req),
      };
      HeyValue *boxed = hey_rt_callable_invoke_owned_argv(&serve->dispatch_fn, argv, 2);
      response = hey_runtime_take_boxed_value(boxed, hey_nil());
    }
  } else {
    HeyValue raw = hey_string_from_range(req_ptr, req_len);
    HeyValue peer = c->peer_len ? hey_string_from_range(c->peer, (size_t)c->peer_len) : hey_nil();
    c->off += req_len;
    if (serve->invoker == hey_web_compiled_serve_invoker && s->armed_box &&
        serve->dispatch_fn.kind == HEY_CALLABLE && serve->dispatch_fn.as.callable_value &&
        serve->dispatch_fn.as.callable_value->entry) {
      HeyValue *argv[] = {
        hey_llvm_box_retain(s->armed_box),
        hey_llvm_box_value(raw),
        hey_llvm_box_value(peer),
      };
      raw = hey_nil();
      peer = hey_nil();
      HeyValue *boxed = hey_rt_callable_invoke_owned_argv(&serve->dispatch_fn, argv, 3);
      response = hey_runtime_take_boxed_value(boxed, hey_nil());
    } else {
      response = serve->invoker(serve->dispatch_fn, &s->armed, &raw, &peer);
      hey_value_release(raw);
      hey_value_release(peer);
    }
  }

  if (response.kind == HEY_NIL) {
    hey_region_pop_turn(req_region);
    if (!hey_web_shard_flush_batch(s, c, batch_out, batch_len, batch_reqs, 1)) return 0;
    s->pending_failed += 1;
    hey_web_shard_conn_compact(c);
    return hey_web_shard_send_static(s, c, hey_web_reply_bad_request, sizeof(hey_web_reply_bad_request) - 1);
  }

  /* Format headers without per-response setjmp overhead; invalid header names or CTL/NUL bytes refuse cleanly. */
  HeyWebHdrScratch hdr;
  const char *body = NULL;
  size_t body_len = 0;
  int fmt_ok = hey_web_format_response_headers_nothrow(response, keep, serve->date_header, &hdr, &body, &body_len);
  if (!fmt_ok) {
    hey_value_release(response);
    hey_region_pop_turn(req_region);
    (void)hey_web_shard_flush_batch(s, c, batch_out, batch_len, batch_reqs, 0);
    s->pending_failed += 1;
    if (c->fd >= 0) hey_web_shard_drop(s, c);
    return 0;
  }

  size_t total = hdr.length + body_len;
  int merged_inline = (hdr.data == hdr.inline_buf && total <= sizeof(hdr.inline_buf));

  /* Pipeline coalescing: if more requests are already buffered on this connection (or we already
   * started a batch) and this response fits into batch_out, append instead of issuing per-request send().
   * Also coalesces a final Connection: close response onto an open batch so the burst emits in 1 send(). */
  if (total <= HEY_SHARD_BATCH_OUT &&
      ((keep && (c->len > c->off || *batch_len > 0u)) || (!keep && *batch_len > 0u))) {
    if (*batch_len + total > HEY_SHARD_BATCH_OUT || *batch_reqs >= 65535u) {
      if (!hey_web_shard_flush_batch(s, c, batch_out, batch_len, batch_reqs, 1)) {
        if (hdr.data != hdr.inline_buf) free(hdr.data);
        hey_value_release(response);
        hey_region_pop_turn(req_region);
        return 0;
      }
    }
    memcpy(batch_out + *batch_len, hdr.data, hdr.length);
    if (body_len > 0u) memcpy(batch_out + *batch_len + hdr.length, body, body_len);
    *batch_len += total;
    *batch_reqs += 1u;
    if (hdr.data != hdr.inline_buf) free(hdr.data);
    hey_value_release(response);
    hey_region_pop_turn(req_region);
    if (!keep) {
      (void)hey_web_shard_flush_batch(s, c, batch_out, batch_len, batch_reqs, 0);
      return 0;
    }
    return 1;
  }

  if (*batch_len > 0u) {
    if (!hey_web_shard_flush_batch(s, c, batch_out, batch_len, batch_reqs, 1)) {
      if (hdr.data != hdr.inline_buf) free(hdr.data);
      hey_value_release(response);
      hey_region_pop_turn(req_region);
      return 0;
    }
  }

  /* Non-blocking single-shot send / writev directly from stack hdr + borrowed body. */
  ssize_t n;
  if (merged_inline) {
    if (body_len > 0) memcpy(hdr.inline_buf + hdr.length, body, body_len);
    n = hey_web_send_socket(c->fd, hdr.inline_buf, total);
  } else {
    struct iovec iov[2];
    iov[0].iov_base = hdr.data;
    iov[0].iov_len = hdr.length;
    iov[1].iov_base = (void *)body;
    iov[1].iov_len = body_len;
#if defined(MSG_NOSIGNAL)
    struct msghdr msg;
    memset(&msg, 0, sizeof(msg));
    msg.msg_iov = iov;
    msg.msg_iovlen = body_len > 0 ? 2 : 1;
    do { n = sendmsg(c->fd, &msg, MSG_NOSIGNAL); } while (n < 0 && errno == EINTR);
#else
    do { n = writev(c->fd, iov, body_len > 0 ? 2 : 1); } while (n < 0 && errno == EINTR);
#endif
  }

  int keep_next = 0;
  if (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
    s->pending_failed += 1;
    if (hdr.data != hdr.inline_buf) free(hdr.data);
    hey_value_release(response);
    hey_region_pop_turn(req_region);
    hey_web_shard_drop(s, c);
    return 0;
  }

  size_t wrote = n > 0 ? (size_t)n : 0;
  if (wrote < total) {
    /* Short write or EAGAIN: spill only the remaining unsent bytes into c->out. */
    if (merged_inline) {
      hey_web_shard_queue_tail(s, c, hdr.inline_buf, total, NULL, 0, wrote, keep, 1);
    } else {
      hey_web_shard_queue_tail(s, c, hdr.data, hdr.length, body, body_len, wrote, keep, 1);
    }
  } else {
    s->pending_completed += 1;
    keep_next = keep;
  }

  if (hdr.data != hdr.inline_buf) free(hdr.data);
  hey_value_release(response);
  hey_region_pop_turn(req_region);

  if (wrote >= total && !keep_next) {
    hey_web_shard_drop(s, c);
    return 0;
  }
  return keep_next;
}

static int hey_web_shard_process_buffered(HeyWebShard *s, HeyWebShardConn *c) {
  size_t max_req = HEY_WEB_SERVE_MAX_REQUEST_BYTES(s->serve);
  char batch_out[HEY_SHARD_BATCH_OUT];
  size_t batch_len = 0u;
  size_t batch_reqs = 0u;
  for (;;) {
    if (c->out || c->static_out) return 0; /* waiting on write readiness */
    size_t avail = c->len - c->off;
    if (avail == 0u) {
      hey_web_shard_conn_compact(c);
      if (batch_len > 0u && !hey_web_shard_flush_batch(s, c, batch_out, &batch_len, &batch_reqs, !c->read_closed)) return 0;
      if (c->read_closed) { hey_web_shard_drop(s, c); return 0; }
      hey_web_shard_timer_arm(s, c, s->serve->keepalive_idle_ms);
      return 1;
    }
    size_t req_len = 0;
    int client_ka = 0;
    HeyWebFrame frame = hey_web_conn_frame_limit_ka(c->buf + c->off, avail, max_req, &req_len, &client_ka);
    if (frame == HEY_WEB_FRAME_COMPLETE) {
      if (c->read_closed && req_len == avail) client_ka = 0;
      if (!hey_web_shard_dispatch_one(s, c, req_len, client_ka, batch_out, &batch_len, &batch_reqs)) return 0;
      continue;
    }
    if (batch_len > 0u && !hey_web_shard_flush_batch(s, c, batch_out, &batch_len, &batch_reqs, 1)) return 0;
    hey_web_shard_conn_compact(c);
    if (frame != HEY_WEB_FRAME_INCOMPLETE || c->len > max_req) {
      size_t refusal_len = 0;
      const char *refusal = hey_web_frame_refusal(frame != HEY_WEB_FRAME_INCOMPLETE ? frame : HEY_WEB_FRAME_BAD,
                                                  &refusal_len, NULL);
      s->pending_failed += 1;
      return hey_web_shard_send_static(s, c, refusal, refusal_len);
    }
    if (c->read_closed) {
      hey_web_shard_drop(s, c);
      return 0;
    }
    hey_web_shard_timer_arm(s, c, s->serve->read_timeout_ms);
    return 1;
  }
}

static void hey_web_shard_read(HeyWebShard *s, HeyWebShardConn *c, int force_drain, size_t read_hint) {
  if (c->out || c->static_out) return; /* backpressure while response drains */
  hey_web_shard_conn_compact(c);
  size_t max_req = HEY_WEB_SERVE_MAX_REQUEST_BYTES(s->serve);
  size_t hint = read_hint;
  for (;;) {
    size_t min_space = c->len == 0 ? HEY_SHARD_INLINE_IN : 2048u;
    if (hint > min_space) {
      min_space = hint <= HEY_SHARD_READ_HINT_MAX ? hint : HEY_SHARD_READ_HINT_MAX;
    }
    hint = 0u;
    if (!hey_web_shard_conn_reserve(c, min_space)) {
      s->pending_failed += 1;
      hey_web_shard_drop(s, c);
      return;
    }
    size_t ask = c->cap - c->len;
    ssize_t n;
    do { n = read(c->fd, c->buf + c->len, ask); } while (n < 0 && errno == EINTR);
    if (n > 0) {
      c->len += (size_t)n;
      c->buf[c->len] = '\0';
      if (c->len > max_req) break;
      /* Short read drained the kernel buffer under EV_CLEAR / EPOLLET: skip extra EAGAIN syscall. */
      if (!force_drain && (size_t)n < ask) break;
      continue;
    }
    if (n == 0) {
      c->read_closed = 1;
      break;
    }
    if (errno == EAGAIN || errno == EWOULDBLOCK) break;
    hey_web_shard_drop(s, c);
    return;
  }
  (void)hey_web_shard_process_buffered(s, c);
}

static int hey_web_shard_ensure_slot(HeyWebShard *s) {
  if (s->free_slot != SIZE_MAX) return 1;
  size_t next = s->capacity ? s->capacity * 2u : 16u;
  size_t max_slots = (size_t)s->serve->conn_cap;
  if (max_slots < 16u) max_slots = 16u;
  if (next > max_slots) next = max_slots;
  if (next <= s->capacity) return 0;
  HeyWebShardConn *grown = (HeyWebShardConn *)realloc(s->conns, next * sizeof(*grown));
  if (!grown) return 0;
  s->conns = grown;
  for (size_t i = 0; i < s->capacity; i++) {
    if (grown[i].fd >= 0 && !grown[i].buf_is_heap) {
      grown[i].buf = grown[i].inline_in;
    }
  }
  uint32_t *grown_timers = (uint32_t *)realloc(s->timers, next * sizeof(*grown_timers));
  if (!grown_timers) return 0;
  s->timers = grown_timers;
  memset(grown + s->capacity, 0, (next - s->capacity) * sizeof(*grown));
  for (size_t i = s->capacity; i < next; i++) {
    grown[i].fd = -1;
    grown[i].timer_index = SIZE_MAX;
    grown[i].next_free = (i + 1u < next) ? (i + 1u) : SIZE_MAX;
  }
  s->free_slot = s->capacity;
  s->capacity = next;
  return 1;
}

static void hey_web_shard_attach_fd(HeyWebShard *s, int fd) {
  if (!hey_web_shard_ensure_slot(s)) {
    hey_web_refuse_connection(fd);
    hey_web_shard_release_admit(s->serve);
    atomic_fetch_add_explicit(&s->serve->conn_rejected, 1, memory_order_relaxed);
    return;
  }
  size_t slot = s->free_slot;
  HeyWebShardConn *c = &s->conns[slot];
  s->free_slot = c->next_free;
  uintptr_t gen = (c->token & ~HEY_SHARD_SLOT_MASK) + (HEY_SHARD_SLOT_MASK + 1);
  c->fd = fd;
  c->token = gen | (slot + 2);
  c->buf = c->inline_in;
  c->buf_is_heap = 0;
  c->off = 0;
  c->len = 0;
  c->cap = HEY_SHARD_INLINE_IN;
  c->inline_in[0] = '\0';
  c->out = NULL;
  c->static_out = NULL;
  c->out_len = 0;
  c->out_off = 0;
  c->timer_index = SIZE_MAX;
  c->write_armed = 0;
  c->keep_alive = 0;
  c->read_closed = 0;
  c->count_completed = 0;
  c->peer[0] = '\0';
  c->peer_len = 0;
  if (s->serve->capture_peer) {
    (void)hey_web_peer_address(fd, c->peer, sizeof(c->peer));
    c->peer_len = (uint8_t)strlen(c->peer);
  }
  s->active++;
  s->last_active_ns = s->batch_now_ns;
  s->idle_collected = 0;

#if defined(HEY_WEB_SHARD_KQUEUE)
  /* Register EVFILT_READ in the batched changelist; kqueue evaluates the filter
   * when attached, so already-buffered bytes wake immediately on the next kevent()
   * without blocking the accept drain loop. */
  hey_web_shard_timer_arm(s, c, s->serve->keepalive_idle_ms);
  hey_web_shard_kq_change(s, c->fd, EVFILT_READ, EV_ADD | EV_CLEAR, c->token);
#elif defined(HEY_WEB_SHARD_EPOLL)
  struct epoll_event ev;
  ev.events = EPOLLIN | EPOLLRDHUP | EPOLLET;
  ev.data.u64 = (uint64_t)c->token;
  if (epoll_ctl(s->queue, EPOLL_CTL_ADD, fd, &ev) != 0) {
    atomic_fetch_add_explicit(&s->serve->failed, 1, memory_order_relaxed);
    hey_web_shard_drop(s, c);
    return;
  }
  hey_web_shard_timer_arm(s, c, s->serve->keepalive_idle_ms);
#endif
}

static void hey_web_shard_stop_listening(HeyWebShard *s) {
  if (!s->listening) return;
  s->listening = 0;
  if (s->listen_fd >= 0) {
#if defined(HEY_WEB_SHARD_KQUEUE)
    hey_web_shard_kq_forget(s, s->listen_fd);
    struct kevent ev;
    EV_SET(&ev, (uintptr_t)s->listen_fd, EVFILT_READ, EV_DELETE, 0, 0, NULL);
    (void)kevent(s->queue, &ev, 1, NULL, 0, NULL);
#elif defined(HEY_WEB_SHARD_EPOLL)
    (void)epoll_ctl(s->queue, EPOLL_CTL_DEL, s->listen_fd, NULL);
#endif
  }
}

static void hey_web_shard_accept_direct(HeyWebShard *s, intptr_t budget) {
  HeyWebServeState *serve = s->serve;
  for (intptr_t taken = 0; s->listening && (budget <= 0 || taken < budget); taken++) {
    int fd;
    do { fd = hey_accept_cloexec(s->listen_fd, NULL, NULL); } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
      if (errno != EAGAIN && errno != EWOULDBLOCK)
        atomic_fetch_add_explicit(&serve->failed, 1, memory_order_relaxed);
      return;
    }
    if (!s->inherit_checked) {
      s->inherit_checked = 1;
      int fl = fcntl(fd, F_GETFL, 0);
      if (fl < 0 || !(fl & O_NONBLOCK)) s->set_per_socket = 1;
    }
    if (s->set_per_socket) {
      if (!hey_web_shard_set_nonblocking(fd)) {
        close(fd);
        atomic_fetch_add_explicit(&serve->failed, 1, memory_order_relaxed);
        continue;
      }
    }
    if (!serve->is_unix) {
      int nodelay = 1;
      (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
    }
    hey_web_socket_suppress_sigpipe(fd);
    if (atomic_load_explicit(&hey_web_shed_active, memory_order_relaxed)) {
      hey_web_refuse_connection(fd);
      atomic_fetch_add_explicit(&serve->shed_rejected, 1, memory_order_relaxed);
      continue;
    }
    long accepted = atomic_fetch_add_explicit(&serve->accepted, 1, memory_order_relaxed) + 1;
    if (serve->max_requests >= 0 && accepted > serve->max_requests) {
      atomic_fetch_sub_explicit(&serve->accepted, 1, memory_order_relaxed);
      close(fd);
      hey_web_shard_stop_listening(s);
      return;
    }
    if (serve->max_requests >= 0 && accepted == serve->max_requests) {
      hey_web_shard_stop_listening(s);
    }
    if (!hey_web_shard_try_admit(serve)) {
      hey_web_refuse_connection(fd);
      atomic_fetch_add_explicit(&serve->conn_rejected, 1, memory_order_relaxed);
      continue;
    }
    hey_web_shard_attach_fd(s, fd);
  }
}

static void hey_web_shard_drain_ring(HeyWebShard *s) {
#if defined(HEY_WEB_SHARD_EPOLL)
  if (s->wake_fd >= 0) {
    uint64_t val = 0;
    ssize_t r;
    do { r = read(s->wake_fd, &val, sizeof(val)); } while (r < 0 && errno == EINTR);
  }
#endif
  atomic_store_explicit(&s->wake_armed, 0, memory_order_release);
  int fd;
  while (hey_web_shard_ring_pop(s, &fd)) {
    hey_web_shard_attach_fd(s, fd);
  }
}

static int hey_web_shard_wait_ms(const HeyWebShard *s) {
  int ms = -1;
  if (s->timer_count > 0) {
    unsigned long long deadline = s->conns[s->timers[0]].deadline;
    unsigned long long now = s->batch_now_ns;
    if (deadline <= now) return 0;
    unsigned long long ns = deadline - now;
    unsigned long long dms = ns / 1000000ULL + (ns % 1000000ULL != 0);
    ms = dms <= (unsigned long long)INT_MAX ? (int)dms : INT_MAX;
  }
  if (!s->idle_collected && s->active == 0) {
    if (ms < 0 || ms > HEY_SHARD_IDLE_COLLECT_MS) ms = HEY_SHARD_IDLE_COLLECT_MS;
  }
  return ms;
}

static void hey_web_shard_expire_timers(HeyWebShard *s) {
  if (!s->timer_count) return;
  unsigned long long now = s->batch_now_ns;
  while (s->timer_count && s->conns[s->timers[0]].deadline <= now) {
    HeyWebShardConn *c = &s->conns[s->timers[0]];
    if (c->out || c->static_out) s->pending_failed += 1;
    hey_web_shard_drop(s, c);
  }
}

static void *hey_web_shard_main(void *arg) {
  hey_safepoint_thread_start();
  hey_alloc_shard_bind_thread();
  HeyWebShard *s = (HeyWebShard *)arg;
  HeyWebServeState *serve = s->serve;
  s->worker_resource = hey_nil();
  s->worker_resource_on_shard = (serve->resource_open != NULL) && serve->dispatch_takes_parsed &&
                                (serve->invoker == hey_web_compiled_serve_invoker) &&
                                serve->dispatch_fn.kind == HEY_CALLABLE &&
                                serve->dispatch_fn.as.callable_value &&
                                serve->dispatch_fn.as.callable_value->entry != NULL;
  if (s->armed_is_shared_immortal) {
    if (serve->resource_open && !s->worker_resource_on_shard &&
        s->shared_armed.kind == HEY_JSON && s->shared_armed.as.json_value) {
      /* Shallow top-level object clone only when non-parsed dispatch needs worker_resource inside armed. */
      s->armed = hey_json_value_take(hey_json_object_clone(s->shared_armed.as.json_value));
    } else {
      s->armed = s->shared_armed;
    }
  } else {
    s->armed = hey_value_copy_isolated(serve->armed);
  }
  s->hooks = hey_web_worker_hooks_take(serve);
  s->resource_opened = 0;
  int keep_armed_unmutated = (!serve->resource_open) || s->worker_resource_on_shard;
  s->armed_box = keep_armed_unmutated ? hey_llvm_box_value(hey_value_clone(s->armed)) : NULL;
  if (s->armed_box && s->armed_is_shared_immortal && keep_armed_unmutated) {
    __atomic_store_n(&s->armed_box->box_refs, HEY_IMMORTAL_REFS32, __ATOMIC_RELAXED);
  }
  long prev_budget_ms = hey_web_current_request_budget_ms;
  hey_web_current_request_budget_ms = serve->request_timeout_ms;
  atomic_fetch_add_explicit(&serve->workers_live, 1, memory_order_relaxed);

  s->batch_now_ns = hey_now_ns();
  hey_web_batch_now_ns = s->batch_now_ns;
  s->last_active_ns = s->batch_now_ns;
  s->idle_collected = 1;

  for (;;) {
    if (s->direct_accept) {
      if (!s->listening && s->active == 0) break;
    } else {
      if (atomic_load_explicit(&s->stop_requested, memory_order_acquire) &&
          atomic_load_explicit(&s->ring_head, memory_order_acquire) ==
          atomic_load_explicit(&s->ring_tail, memory_order_acquire) &&
          s->active == 0) break;
    }

    int timeout_ms = hey_web_shard_wait_ms(s);
    hey_web_batch_now_ns = 0;
#if defined(HEY_WEB_SHARD_KQUEUE)
    struct kevent events[HEY_SHARD_EVENT_BATCH];
    struct timespec ts;
    struct timespec *ts_ptr = NULL;
    if (timeout_ms >= 0) {
      ts.tv_sec = timeout_ms / 1000;
      ts.tv_nsec = (timeout_ms % 1000) * 1000000L;
      ts_ptr = &ts;
    }
    int nchanges = s->changes_len;
    s->changes_len = 0;
    int ready = kevent(s->queue, nchanges ? s->changes : NULL, nchanges,
                       events, HEY_SHARD_EVENT_BATCH, ts_ptr);
    if (ready < 0) {
      if (errno == EINTR) continue;
      break;
    }
    s->batch_now_ns = hey_now_ns();
    hey_web_batch_now_ns = s->batch_now_ns;
    if (ready > 0) {
      s->last_active_ns = s->batch_now_ns;
      s->idle_collected = 0;
    }
    for (int i = 0; i < ready; i++) {
      if (events[i].filter == EVFILT_USER) {
        hey_web_shard_drain_ring(s);
        continue;
      }
      uintptr_t tok = (uintptr_t)events[i].udata;
      if (tok == 1) {
        hey_web_shard_accept_direct(s, events[i].data > 0 ? events[i].data : HEY_SHARD_EVENT_BATCH);
        continue;
      }
      if (tok < 2) continue;
      size_t slot = (size_t)(tok & HEY_SHARD_SLOT_MASK) - 2;
      if (slot >= s->capacity) continue;
      HeyWebShardConn *c = &s->conns[slot];
      if (c->fd < 0 || c->token != tok) continue;
      if (events[i].flags & EV_ERROR) {
        if (c->out || c->static_out) s->pending_failed += 1;
        hey_web_shard_drop(s, c);
      } else if (events[i].filter == EVFILT_WRITE) {
        if ((events[i].flags & EV_EOF) && events[i].fflags != 0) {
          s->pending_failed += 1;
          hey_web_shard_drop(s, c);
        } else {
          hey_web_shard_flush_out(s, c);
        }
      } else if (events[i].filter == EVFILT_READ) {
        int eof = (events[i].flags & EV_EOF) != 0;
        if (eof && events[i].fflags != 0) {
          if (c->out || c->static_out) s->pending_failed += 1;
          hey_web_shard_drop(s, c);
        } else {
          size_t avail_hint = events[i].data > 0 ? (size_t)events[i].data : 0u;
          hey_web_shard_read(s, c, eof, avail_hint);
        }
      }
    }
#elif defined(HEY_WEB_SHARD_EPOLL)
    struct epoll_event events[HEY_SHARD_EVENT_BATCH];
    int ready = epoll_wait(s->queue, events, HEY_SHARD_EVENT_BATCH, timeout_ms);
    if (ready < 0) {
      if (errno == EINTR) continue;
      break;
    }
    s->batch_now_ns = hey_now_ns();
    hey_web_batch_now_ns = s->batch_now_ns;
    if (ready > 0) {
      s->last_active_ns = s->batch_now_ns;
      s->idle_collected = 0;
    }
    for (int i = 0; i < ready; i++) {
      uintptr_t tok = (uintptr_t)events[i].data.u64;
      uint32_t evf = events[i].events;
      if (tok == 0) {
        hey_web_shard_drain_ring(s);
        continue;
      }
      if (tok == 1) {
        hey_web_shard_accept_direct(s, HEY_SHARD_EVENT_BATCH);
        continue;
      }
      if (tok < 2) continue;
      size_t slot = (size_t)(tok & HEY_SHARD_SLOT_MASK) - 2;
      if (slot >= s->capacity) continue;
      HeyWebShardConn *c = &s->conns[slot];
      if (c->fd < 0 || c->token != tok) continue;
      if (evf & EPOLLERR) {
        if (c->out || c->static_out) s->pending_failed += 1;
        hey_web_shard_drop(s, c);
        continue;
      }
      if ((c->out || c->static_out) && (evf & (EPOLLOUT | EPOLLHUP))) {
        hey_web_shard_flush_out(s, c);
        if (c->fd < 0 || c->token != tok) continue;
      }
      if (!(c->out || c->static_out) && (evf & (EPOLLIN | EPOLLRDHUP | EPOLLHUP))) {
        int rdhup = (evf & (EPOLLRDHUP | EPOLLHUP)) != 0;
        hey_web_shard_read(s, c, rdhup, 0u);
      }
    }
#endif
    if (!s->direct_accept) {
      /* Catch any fd pushed just before wake_armed cleared. */
      if (atomic_load_explicit(&s->ring_head, memory_order_acquire) !=
          atomic_load_explicit(&s->ring_tail, memory_order_acquire)) {
        hey_web_shard_drain_ring(s);
      }
    }
    hey_web_shard_expire_timers(s);
    hey_web_shard_flush_counts_batched(s, ready == 0);
    if (!s->idle_collected && s->active == 0 &&
        s->batch_now_ns - s->last_active_ns >= (unsigned long long)HEY_SHARD_IDLE_COLLECT_MS * 1000000ULL) {
      s->idle_collected = 1;
      hey_thread_idle_collect();
    }
  }

  for (size_t i = 0; i < s->capacity; i++) {
    if (s->conns[i].fd >= 0) hey_web_shard_drop(s, &s->conns[i]);
  }
  hey_web_shard_flush_counts(s);
  hey_web_batch_now_ns = 0;
  hey_web_current_request_budget_ms = prev_budget_ms;
  if (s->armed_box) { hey_llvm_release_value_ptr(s->armed_box); s->armed_box = NULL; }
  if (s->resource_opened) {
    if (s->worker_resource_on_shard) {
      if (!hey_web_call_resource_hook(s->hooks.close, &s->worker_resource, NULL)) {
        fprintf(stderr, "hey: Web.serve worker resource close failed\n");
        atomic_fetch_add_explicit(&serve->failed, 1, memory_order_relaxed);
      }
      hey_value_release(s->worker_resource);
      s->worker_resource = hey_nil();
    } else {
      hey_web_worker_resource_close(serve, &s->hooks, s->armed);
    }
    s->resource_opened = 0;
  }
  if (!s->armed_is_shared_immortal || (serve->resource_open && !s->worker_resource_on_shard)) {
    hey_value_release(s->armed);
  }
  hey_web_worker_hooks_release(&s->hooks);
  atomic_fetch_sub_explicit(&serve->workers_live, 1, memory_order_relaxed);
  return NULL;
}

static void hey_web_acceptor_run(HeyWebAcceptorArg *acc) {
#if defined(__APPLE__)
  (void)pthread_set_qos_class_self_np(QOS_CLASS_USER_INITIATED, 0);
#endif
  HeyWebServeState *serve = acc->serve;
  long rr = 0;
  for (;;) {
    if (serve->max_requests >= 0 &&
        atomic_load_explicit(&serve->accepted, memory_order_relaxed) >= serve->max_requests) break;
    struct pollfd pfd = { acc->listen_fd, POLLIN, 0 };
    int ready;
    do { ready = poll(&pfd, 1, 100); } while (ready < 0 && errno == EINTR);
    if (ready <= 0) continue;
    for (int batch = 0; batch < HEY_SHARD_EVENT_BATCH; batch++) {
      int fd;
      do { fd = hey_accept_cloexec(acc->listen_fd, NULL, NULL); } while (fd < 0 && errno == EINTR);
      if (fd < 0) {
        if (errno != EAGAIN && errno != EWOULDBLOCK)
          atomic_fetch_add_explicit(&serve->failed, 1, memory_order_relaxed);
        break;
      }
      if (!acc->inherit_checked) {
        acc->inherit_checked = 1;
        int fl = fcntl(fd, F_GETFL, 0);
        if (fl < 0 || !(fl & O_NONBLOCK)) acc->set_per_socket = 1;
      }
      if (acc->set_per_socket) {
        if (!hey_web_shard_set_nonblocking(fd)) {
          close(fd);
          atomic_fetch_add_explicit(&serve->failed, 1, memory_order_relaxed);
          continue;
        }
      }
      if (!serve->is_unix) {
        int nodelay = 1;
        (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
      }
      hey_web_socket_suppress_sigpipe(fd);
      if (atomic_load_explicit(&hey_web_shed_active, memory_order_relaxed)) {
        hey_web_refuse_connection(fd);
        atomic_fetch_add_explicit(&serve->shed_rejected, 1, memory_order_relaxed);
        continue;
      }
      long accepted = atomic_fetch_add_explicit(&serve->accepted, 1, memory_order_relaxed) + 1;
      if (serve->max_requests >= 0 && accepted > serve->max_requests) {
        atomic_fetch_sub_explicit(&serve->accepted, 1, memory_order_relaxed);
        close(fd);
        goto done;
      }
      if (!hey_web_shard_try_admit(serve)) {
        hey_web_refuse_connection(fd);
        atomic_fetch_add_explicit(&serve->conn_rejected, 1, memory_order_relaxed);
        continue;
      }
      int pushed = 0;
      for (long attempt = 0; attempt < acc->shard_count; attempt++) {
        HeyWebShard *target = &acc->shards[(rr + attempt) % acc->shard_count];
        if (hey_web_shard_ring_push(target, fd)) {
          rr = (rr + attempt + 1) % acc->shard_count;
          pushed = 1;
          break;
        }
      }
      if (!pushed) {
        hey_web_refuse_connection(fd);
        hey_web_shard_release_admit(serve);
        atomic_fetch_add_explicit(&serve->conn_rejected, 1, memory_order_relaxed);
      }
      if (serve->max_requests >= 0 && accepted == serve->max_requests) goto done;
    }
  }
done:
  for (long i = 0; i < acc->shard_count; i++) {
    atomic_store_explicit(&acc->shards[i].stop_requested, 1, memory_order_release);
    hey_web_shard_wake(&acc->shards[i]);
  }
}

static int hey_web_shard_serve(HeyWebServeState *serve, int *worker_fds, long workers, int per_worker_listeners) {
  /* Use per-shard direct accept when Linux SO_REUSEPORT gives each shard its own
   * listener on an infinite server. Otherwise run a dedicated lightweight acceptor
   * feeding `workers` shards so over-cap 503 refusal and finite max_requests never
   * wait behind a slow handler. */
  long shard_count = workers > 0 ? workers : 1;
  int direct_accept = (serve->max_requests < 0) && per_worker_listeners && shard_count > 1;
  int share_immortal_armed = (serve->max_requests < 0) && shard_count > 1;
  HeyValue shared_armed = hey_nil();
  if (share_immortal_armed) {
    HeyRegionSuspend saved_region = hey_region_suspend_begin();
    shared_armed = hey_value_copy_isolated(serve->armed);
    hey_value_share_immortal(&shared_armed);
    hey_region_suspend_end(saved_region);
  }

  uint32_t ring_cap = HEY_SHARD_RING_CAP_MIN;
  if (!direct_accept) {
    size_t target_ring = ((size_t)serve->conn_cap / (size_t)shard_count) * 4u;
    if (target_ring < HEY_SHARD_RING_CAP_MIN) target_ring = HEY_SHARD_RING_CAP_MIN;
    if (target_ring > HEY_SHARD_RING_CAP_MAX) target_ring = HEY_SHARD_RING_CAP_MAX;
    while (ring_cap < target_ring && ring_cap < HEY_SHARD_RING_CAP_MAX) ring_cap <<= 1u;
  }

  HeyWebShard *shards = (HeyWebShard *)calloc((size_t)shard_count, sizeof(*shards));
  if (!shards) return 0;

  int ok = 1;
  long initialized = 0;
  for (long i = 0; i < shard_count; i++) {
    HeyWebShard *s = &shards[i];
    s->serve = serve;
    s->shared_armed = shared_armed;
    s->armed_is_shared_immortal = share_immortal_armed;
    s->queue = hey_ready_open();
    s->wake_fd = -1;
    s->listen_fd = direct_accept ? worker_fds[i] : -1;
    s->direct_accept = direct_accept;
    s->listening = direct_accept ? 1 : 0;
    s->free_slot = SIZE_MAX;
    if (s->queue < 0) { ok = 0; break; }
    if (direct_accept) {
      hey_web_shard_prepare_listener(s->listen_fd, serve->is_unix);
#if defined(HEY_WEB_SHARD_KQUEUE)
      struct kevent ev;
      EV_SET(&ev, (uintptr_t)s->listen_fd, EVFILT_READ, EV_ADD, 0, 0, (void *)(uintptr_t)1);
      if (kevent(s->queue, &ev, 1, NULL, 0, NULL) != 0) { ok = 0; close(s->queue); s->queue = -1; break; }
#elif defined(HEY_WEB_SHARD_EPOLL)
      struct epoll_event ev;
      ev.events = EPOLLIN;
      ev.data.u64 = 1;
      if (epoll_ctl(s->queue, EPOLL_CTL_ADD, s->listen_fd, &ev) != 0) { ok = 0; close(s->queue); s->queue = -1; break; }
#endif
    } else {
      s->ring_mask = ring_cap - 1u;
      s->ring_fds = (int *)malloc((size_t)ring_cap * sizeof(int));
      if (!s->ring_fds) { ok = 0; close(s->queue); s->queue = -1; break; }
      atomic_store_explicit(&s->ring_head, 0, memory_order_relaxed);
      atomic_store_explicit(&s->ring_tail, 0, memory_order_relaxed);
      atomic_store_explicit(&s->wake_armed, 0, memory_order_relaxed);
      atomic_store_explicit(&s->stop_requested, 0, memory_order_relaxed);
#if defined(HEY_WEB_SHARD_KQUEUE)
      struct kevent ev;
      EV_SET(&ev, HEY_SHARD_WAKE_IDENT, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, (void *)(uintptr_t)0);
      if (kevent(s->queue, &ev, 1, NULL, 0, NULL) != 0) { ok = 0; free(s->ring_fds); s->ring_fds = NULL; close(s->queue); s->queue = -1; break; }
#elif defined(HEY_WEB_SHARD_EPOLL)
      s->wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
      if (s->wake_fd < 0) { ok = 0; free(s->ring_fds); s->ring_fds = NULL; close(s->queue); s->queue = -1; break; }
      struct epoll_event ev;
      ev.events = EPOLLIN | EPOLLET;
      ev.data.u64 = 0;
      if (epoll_ctl(s->queue, EPOLL_CTL_ADD, s->wake_fd, &ev) != 0) {
        ok = 0; close(s->wake_fd); s->wake_fd = -1; free(s->ring_fds); s->ring_fds = NULL; close(s->queue); s->queue = -1; break;
      }
#endif
    }
    initialized++;
  }

  if (ok) {
    serve->workers_total = shard_count;
    atomic_store_explicit(&hey_concurrent_user_threads, 1, memory_order_release);
    long started = 0;
    for (long i = 0; i < shard_count; i++) {
      if (pthread_create(&shards[i].thread, hey_default_worker_thread_attr(0), hey_web_shard_main, &shards[i]) == 0) {
        started++;
      } else {
        ok = 0;
        break;
      }
    }
    if (ok && !direct_accept) {
      hey_web_shard_prepare_listener(worker_fds[0], serve->is_unix);
      HeyWebAcceptorArg acc;
      memset(&acc, 0, sizeof(acc));
      acc.serve = serve;
      acc.shards = shards;
      acc.shard_count = shard_count;
      acc.listen_fd = worker_fds[0];
      hey_web_acceptor_run(&acc);
    } else if (!ok) {
      for (long i = 0; i < started; i++) {
        atomic_store_explicit(&shards[i].stop_requested, 1, memory_order_release);
        shards[i].listening = 0;
        hey_web_shard_wake(&shards[i]);
      }
    }
    for (long i = 0; i < started; i++) pthread_join(shards[i].thread, NULL);
  }

  for (long i = 0; i < initialized; i++) {
    if (shards[i].wake_fd >= 0) close(shards[i].wake_fd);
    if (shards[i].queue >= 0) close(shards[i].queue);
    free(shards[i].ring_fds);
    free(shards[i].timers);
    free(shards[i].conns);
  }
  free(shards);
  return ok;
}

#endif /* HEY_WEB_SHARD_SUPPORTED */
