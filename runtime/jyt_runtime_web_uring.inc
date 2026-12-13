// SPDX-License-Identifier: Apache-2.0
/* Thread-per-core shared-nothing Linux io_uring HTTP/1.1 engine for Web.serve.
 *
 * Zero external library dependencies: talks directly to the Linux 6.0+ io_uring
 * kernel UAPI (<linux/io_uring.h> + raw syscalls). Uses:
 *   - IORING_SETUP_SINGLE_ISSUER (+ DEFER_TASKRUN / COOP_TASKRUN when available)
 *   - Multishot accept into a sparse fixed-file table (IORING_FILE_INDEX_ALLOC)
 *   - Multishot recv over a provided buffer ring (IORING_REGISTER_PBUF_RING)
 *   - Batched SEND + accept/recv re-arm submitted in ONE io_uring_enter per batch
 *   - Linux 6.8 CQ-sizing guard (cq >= 2 * somaxconn) and CQ overflow drain
 *   - Automatic startup probe: gracefully falls back to epoll under Docker
 *     seccomp (EPERM/ENOSYS), kernel.io_uring_disabled, or kernels < 6.0.
 */

#if defined(__linux__) && defined(__has_include)
#if __has_include(<linux/io_uring.h>)
#include <linux/io_uring.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#if defined(__NR_io_uring_setup) && defined(__NR_io_uring_enter) && defined(__NR_io_uring_register) && \
    defined(IORING_REGISTER_PBUF_RING) && defined(IORING_ACCEPT_MULTISHOT) && defined(IORING_RECV_MULTISHOT) && \
    defined(IORING_FILE_INDEX_ALLOC) && defined(IORING_FEAT_NODROP) && defined(IORING_FEAT_EXT_ARG) && \
    defined(IORING_ASYNC_CANCEL_FD_FIXED) && defined(IORING_ASYNC_CANCEL_ALL)
#define JYT_WEB_URING_SUPPORTED 1
#endif
#endif
#endif

#if defined(JYT_WEB_URING_SUPPORTED)

enum {
  JYT_UR_OP_ACCEPT = 1,
  JYT_UR_OP_RECV = 2,
  JYT_UR_OP_SEND = 3,
  JYT_UR_OP_CLOSE = 4,
  JYT_UR_OP_CANCEL = 5
};

enum {
  JYT_UR_F_OPEN = 1u,
  JYT_UR_F_RECV = 2u,
  JYT_UR_F_SENDING = 4u,
  JYT_UR_F_WANT_CLOSE = 8u,
  JYT_UR_F_DIRTY = 16u,
  JYT_UR_F_REARM = 32u,
  JYT_UR_F_READ_CLOSED = 64u
};

enum {
  JYT_UR_BGID = 0,
  JYT_UR_SQ_ENTRIES = 1024,
  JYT_UR_NBUFS = 1024,
  JYT_UR_BUF_SIZE = 2048,
  JYT_UR_INLINE_IN = 2048,
  JYT_UR_IDLE_COLLECT_MS = 50
};

typedef struct {
  int fd;
  void *sq_ring;
  size_t sq_ring_sz;
  void *cq_ring;
  size_t cq_ring_sz;
  struct io_uring_sqe *sqes;
  size_t sqes_sz;
  uint32_t *sq_head;
  uint32_t *sq_tail;
  uint32_t *sq_mask_ptr;
  uint32_t *sq_flags;
  uint32_t *sq_array;
  uint32_t sq_mask;
  uint32_t sq_entries;
  uint32_t sq_local_tail;
  uint32_t *cq_head;
  uint32_t *cq_tail;
  uint32_t cq_mask;
  struct io_uring_cqe *cqes;
  int single_mmap;
} JytUrRing;

typedef struct {
  char *buf;
  size_t len;
  size_t cap;
  char *out;
  size_t out_len;
  size_t out_cap;
  char *flight;
  size_t flight_len;
  size_t flight_sent;
  size_t timer_index;
  unsigned long long deadline;
  uint32_t gen;
  uint32_t flags;
  uint32_t completed_in_flight;
  uint32_t completed_queued;
  uint8_t buf_is_heap;
  char inline_in[JYT_UR_INLINE_IN + 1];
} JytUrConn;

typedef struct {
  uint64_t tag;
  char *buffer;
} JytUrOrphan;

typedef struct {
  uint32_t *items;
  size_t len;
  size_t cap;
} JytUrList;

typedef struct {
  JytWebServeState *serve;
  JytValue armed;
  JytValue *armed_box;
  JytWebWorkerHooks hooks;
  int resource_opened;
  JytUrRing ring;
  int listen_fd;
  uint32_t slots;
  JytUrConn *conns;
  size_t conns_cap;
  uint32_t *timers;
  size_t timer_count;
  size_t timers_cap;
  struct io_uring_buf_ring *br;
  size_t br_bytes;
  char *bufs;
  size_t bufs_bytes;
  uint32_t nbufs;
  uint32_t buf_size;
  uint16_t br_tail;
  uint16_t br_pending;
  int listening;
  int accept_armed;
  int closing;
  int broken;
  uint32_t accept_gen;
  size_t active;
  uint64_t outstanding;
  unsigned long long batch_now_ns;
  unsigned long long last_active_ns;
  int idle_collected;
  JytUrList dirty;
  JytUrList rearm;
  JytUrList close_backlog;
  JytUrOrphan *orphans;
  size_t orphans_len;
  size_t orphans_cap;
  pthread_t thread;
} JytWebUringShard;

static inline int jyt_ur_sys_setup(uint32_t entries, struct io_uring_params *p) {
  long r = syscall(__NR_io_uring_setup, entries, p);
  return r < 0 ? -errno : (int)r;
}

static inline int jyt_ur_sys_enter(int fd, uint32_t to_submit, uint32_t min_complete,
                                   uint32_t flags, const void *arg, size_t argsz) {
  long r = syscall(__NR_io_uring_enter, fd, to_submit, min_complete, flags, arg, argsz);
  return r < 0 ? -errno : (int)r;
}

static inline int jyt_ur_sys_register(int fd, unsigned opcode, const void *arg, unsigned nr_args) {
  long r = syscall(__NR_io_uring_register, fd, opcode, arg, nr_args);
  return r < 0 ? -errno : (int)r;
}

static inline uint64_t jyt_ur_tag(unsigned op, uint32_t slot, uint32_t gen) {
  return (uint64_t)op | ((uint64_t)(slot & 0xffffffu) << 8) | ((uint64_t)gen << 32);
}

static unsigned jyt_ur_pow2(unsigned v, unsigned lo, unsigned hi) {
  if (v < lo) v = lo;
  if (v > hi) v = hi;
  unsigned p = 1;
  while (p < v) p <<= 1;
  return p;
}

static int jyt_ur_kernel_ge_6_0(void) {
  struct utsname u;
  if (uname(&u) != 0) return 0;
  int maj = 0, min = 0;
  if (sscanf(u.release, "%d.%d", &maj, &min) < 2) return 0;
  return maj > 6 || (maj == 6 && min >= 0);
}

static int jyt_ur_sysctl_allowed(void) {
  FILE *f = fopen("/proc/sys/kernel/io_uring_disabled", "r");
  if (!f) return 1;
  int val = 0;
  int got = fscanf(f, "%d", &val);
  fclose(f);
  return got != 1 || val == 0;
}

static void jyt_ur_ring_close(JytUrRing *r) {
  if (r->sqes && r->sqes != MAP_FAILED) munmap(r->sqes, r->sqes_sz);
  if (r->cq_ring && r->cq_ring != MAP_FAILED && !r->single_mmap) munmap(r->cq_ring, r->cq_ring_sz);
  if (r->sq_ring && r->sq_ring != MAP_FAILED) munmap(r->sq_ring, r->sq_ring_sz);
  if (r->fd >= 0) close(r->fd);
  memset(r, 0, sizeof(*r));
  r->fd = -1;
}

static int jyt_ur_ring_open(JytUrRing *r, uint32_t sq, uint32_t cq) {
  memset(r, 0, sizeof(*r));
  r->fd = -1;
  unsigned candidates[3] = { 0, 0, 0 };
  int nc = 0;
#if defined(IORING_SETUP_SINGLE_ISSUER) && defined(IORING_SETUP_DEFER_TASKRUN)
  candidates[nc++] = IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_DEFER_TASKRUN;
#endif
#if defined(IORING_SETUP_SINGLE_ISSUER) && defined(IORING_SETUP_COOP_TASKRUN)
  candidates[nc++] = IORING_SETUP_SINGLE_ISSUER | IORING_SETUP_COOP_TASKRUN;
#endif
  candidates[nc++] = 0;

  struct io_uring_params p;
  int fd = -EINVAL;
  for (int i = 0; i < nc; i++) {
    memset(&p, 0, sizeof(p));
    p.flags = IORING_SETUP_CQSIZE | candidates[i];
    p.cq_entries = cq;
    fd = jyt_ur_sys_setup(sq, &p);
    if (fd >= 0) break;
    if (fd != -EINVAL) return 0;
  }
  if (fd < 0) return 0;

  unsigned need_feat = IORING_FEAT_NODROP | IORING_FEAT_EXT_ARG | IORING_FEAT_FAST_POLL | IORING_FEAT_SUBMIT_STABLE;
  if ((p.features & need_feat) != need_feat) {
    close(fd);
    return 0;
  }

  r->fd = fd;
  r->sq_entries = p.sq_entries;
  r->sq_ring_sz = p.sq_off.array + p.sq_entries * sizeof(uint32_t);
  r->cq_ring_sz = p.cq_off.cqes + p.cq_entries * sizeof(struct io_uring_cqe);
  r->single_mmap = (p.features & IORING_FEAT_SINGLE_MMAP) != 0;
  if (r->single_mmap && r->cq_ring_sz > r->sq_ring_sz) r->sq_ring_sz = r->cq_ring_sz;

  r->sq_ring = mmap(NULL, r->sq_ring_sz, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, IORING_OFF_SQ_RING);
  if (r->sq_ring == MAP_FAILED) { jyt_ur_ring_close(r); return 0; }
  if (r->single_mmap) {
    r->cq_ring = r->sq_ring;
  } else {
    r->cq_ring = mmap(NULL, r->cq_ring_sz, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, IORING_OFF_CQ_RING);
    if (r->cq_ring == MAP_FAILED) { jyt_ur_ring_close(r); return 0; }
  }
  r->sqes_sz = p.sq_entries * sizeof(struct io_uring_sqe);
  r->sqes = (struct io_uring_sqe *)mmap(NULL, r->sqes_sz, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_POPULATE, fd, IORING_OFF_SQES);
  if (r->sqes == MAP_FAILED) { jyt_ur_ring_close(r); return 0; }

  char *sb = (char *)r->sq_ring;
  char *cb = (char *)r->cq_ring;
  r->sq_head = (uint32_t *)(sb + p.sq_off.head);
  r->sq_tail = (uint32_t *)(sb + p.sq_off.tail);
  r->sq_mask_ptr = (uint32_t *)(sb + p.sq_off.ring_mask);
  r->sq_flags = (uint32_t *)(sb + p.sq_off.flags);
  r->sq_array = (uint32_t *)(sb + p.sq_off.array);
  r->sq_mask = *r->sq_mask_ptr;
  r->sq_local_tail = *r->sq_tail;
  for (uint32_t i = 0; i < r->sq_entries; i++) r->sq_array[i] = i;

  r->cq_head = (uint32_t *)(cb + p.cq_off.head);
  r->cq_tail = (uint32_t *)(cb + p.cq_off.tail);
  r->cq_mask = *(uint32_t *)(cb + p.cq_off.ring_mask);
  r->cqes = (struct io_uring_cqe *)(cb + p.cq_off.cqes);
  return 1;
}

static int jyt_ur_register_sparse_files(int ring_fd, uint32_t slots) {
  int *fds = (int *)malloc((size_t)slots * sizeof(int));
  if (!fds) return 0;
  for (uint32_t i = 0; i < slots; i++) fds[i] = -1;
  int r = jyt_ur_sys_register(ring_fd, IORING_REGISTER_FILES, fds, slots);
  free(fds);
  return r == 0;
}

static struct io_uring_buf_ring *jyt_ur_register_buf_ring(int ring_fd, uint32_t nbufs, size_t *bytes_out) {
  size_t sz = (size_t)nbufs * sizeof(struct io_uring_buf);
  long ps = sysconf(_SC_PAGESIZE);
  size_t page = ps > 0 ? (size_t)ps : 4096u;
  if (sz < page) sz = page;
  void *mem = mmap(NULL, sz, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (mem == MAP_FAILED) return NULL;
  struct io_uring_buf_reg reg;
  memset(&reg, 0, sizeof(reg));
  reg.ring_addr = (uint64_t)(uintptr_t)mem;
  reg.ring_entries = nbufs;
  reg.bgid = JYT_UR_BGID;
  if (jyt_ur_sys_register(ring_fd, IORING_REGISTER_PBUF_RING, &reg, 1) != 0) {
    munmap(mem, sz);
    return NULL;
  }
  *bytes_out = sz;
  return (struct io_uring_buf_ring *)mem;
}

static void jyt_ur_unregister_buf_ring(int ring_fd, struct io_uring_buf_ring *br, size_t bytes) {
  if (!br) return;
  struct io_uring_buf_reg reg;
  memset(&reg, 0, sizeof(reg));
  reg.bgid = JYT_UR_BGID;
  (void)jyt_ur_sys_register(ring_fd, IORING_UNREGISTER_PBUF_RING, &reg, 1);
  munmap(br, bytes);
}

/* Cached probe so Web.serve(backend: 'auto') picks io_uring cleanly on Linux 6.0+
 * and silently falls back to epoll under Docker seccomp or older kernels. */
static int jyt_web_uring_probe_live(void) {
  if (!jyt_ur_kernel_ge_6_0() || !jyt_ur_sysctl_allowed()) return 0;
  JytUrRing ring;
  if (!jyt_ur_ring_open(&ring, 8, 16)) return 0;
  size_t br_bytes = 0;
  int ok = jyt_ur_register_sparse_files(ring.fd, 16);
  struct io_uring_buf_ring *br = NULL;
  if (ok) {
    br = jyt_ur_register_buf_ring(ring.fd, 8, &br_bytes);
    if (!br) ok = 0;
  }
  if (br) jyt_ur_unregister_buf_ring(ring.fd, br, br_bytes);
  jyt_ur_ring_close(&ring);
  return ok;
}

static int jyt_web_uring_available(void) {
  static _Atomic int cached = -1;
  int v = atomic_load_explicit(&cached, memory_order_acquire);
  if (v >= 0) return v;
  v = jyt_web_uring_probe_live();
  atomic_store_explicit(&cached, v, memory_order_release);
  return v;
}

/* ---- SQ / CQ / buffer-ring helpers ---- */

static inline uint32_t jyt_ur_sq_pending(const JytUrRing *r) {
  return r->sq_local_tail - atomic_load_explicit((_Atomic uint32_t *)r->sq_tail, memory_order_relaxed);
}

static inline uint32_t jyt_ur_sq_space(const JytUrRing *r) {
  uint32_t head = atomic_load_explicit((_Atomic uint32_t *)r->sq_head, memory_order_acquire);
  return r->sq_entries - (r->sq_local_tail - head);
}

static inline void jyt_ur_publish_bufs(JytWebUringShard *s) {
  if (s->br_pending) {
    s->br_tail = (uint16_t)(s->br_tail + s->br_pending);
    s->br_pending = 0;
    atomic_store_explicit((_Atomic uint16_t *)&s->br->tail, s->br_tail, memory_order_release);
  }
}

static inline void jyt_ur_recycle_buf(JytWebUringShard *s, uint16_t bid) {
  if (bid >= s->nbufs) return;
  uint32_t idx = (uint32_t)(uint16_t)(s->br_tail + s->br_pending) & (s->nbufs - 1u);
  struct io_uring_buf *b = &s->br->bufs[idx];
  b->addr = (uint64_t)(uintptr_t)(s->bufs + (size_t)bid * s->buf_size);
  b->len = s->buf_size;
  b->bid = bid;
  s->br_pending++;
}

static int jyt_ur_submit_only(JytWebUringShard *s) {
  jyt_ur_publish_bufs(s);
  uint32_t n = jyt_ur_sq_pending(&s->ring);
  if (n == 0) return 0;
  atomic_store_explicit((_Atomic uint32_t *)s->ring.sq_tail, s->ring.sq_local_tail, memory_order_release);
  int r;
  do { r = jyt_ur_sys_enter(s->ring.fd, n, 0, 0, NULL, 0); } while (r == -EINTR);
  return r;
}

static struct io_uring_sqe *jyt_ur_get_sqe(JytWebUringShard *s) {
  if (jyt_ur_sq_space(&s->ring) == 0) {
    if (jyt_ur_submit_only(s) < 0) return NULL;
    if (jyt_ur_sq_space(&s->ring) == 0) return NULL;
  }
  uint32_t idx = s->ring.sq_local_tail & s->ring.sq_mask;
  s->ring.sq_local_tail++;
  struct io_uring_sqe *sqe = &s->ring.sqes[idx];
  memset(sqe, 0, sizeof(*sqe));
  return sqe;
}

static int jyt_ur_list_push(JytUrList *l, uint32_t v) {
  if (l->len == l->cap) {
    size_t next = l->cap ? l->cap * 2u : 128u;
    uint32_t *g = (uint32_t *)realloc(l->items, next * sizeof(uint32_t));
    if (!g) return 0;
    l->items = g;
    l->cap = next;
  }
  l->items[l->len++] = v;
  return 1;
}

static void jyt_ur_orphan_add(JytWebUringShard *s, uint64_t tag, char *buf) {
  if (s->orphans_len == s->orphans_cap) {
    size_t next = s->orphans_cap ? s->orphans_cap * 2u : 32u;
    JytUrOrphan *g = (JytUrOrphan *)realloc(s->orphans, next * sizeof(*g));
    if (!g) return; /* kernel owns buffer; never free early */
    s->orphans = g;
    s->orphans_cap = next;
  }
  s->orphans[s->orphans_len].tag = tag;
  s->orphans[s->orphans_len].buffer = buf;
  s->orphans_len++;
}

static void jyt_ur_orphan_free(JytWebUringShard *s, uint64_t tag) {
  for (size_t i = 0; i < s->orphans_len; i++) {
    if (s->orphans[i].tag == tag) {
      free(s->orphans[i].buffer);
      s->orphans[i] = s->orphans[--s->orphans_len];
      return;
    }
  }
}

/* ---- min-heap timers ---- */

static inline void jyt_ur_timer_place(JytWebUringShard *s, size_t idx, uint32_t slot) {
  s->timers[idx] = slot;
  s->conns[slot].timer_index = idx;
}

static void jyt_ur_timer_reorder(JytWebUringShard *s, size_t idx) {
  uint32_t slot = s->timers[idx];
  unsigned long long dl = s->conns[slot].deadline;
  while (idx > 0) {
    size_t parent = (idx - 1) / 2;
    if (s->conns[s->timers[parent]].deadline <= dl) break;
    jyt_ur_timer_place(s, idx, s->timers[parent]);
    idx = parent;
  }
  for (;;) {
    size_t child = idx * 2 + 1;
    if (child >= s->timer_count) break;
    if (child + 1 < s->timer_count && s->conns[s->timers[child + 1]].deadline < s->conns[s->timers[child]].deadline) child++;
    if (dl <= s->conns[s->timers[child]].deadline) break;
    jyt_ur_timer_place(s, idx, s->timers[child]);
    idx = child;
  }
  jyt_ur_timer_place(s, idx, slot);
}

static void jyt_ur_timer_remove(JytWebUringShard *s, JytUrConn *c) {
  size_t idx = c->timer_index;
  if (idx == SIZE_MAX) return;
  c->timer_index = SIZE_MAX;
  s->timer_count--;
  if (idx == s->timer_count) return;
  jyt_ur_timer_place(s, idx, s->timers[s->timer_count]);
  jyt_ur_timer_reorder(s, idx);
}

static void jyt_ur_timer_arm(JytWebUringShard *s, uint32_t slot, long timeout_ms) {
  JytUrConn *c = &s->conns[slot];
  unsigned long long now = s->batch_now_ns;
  unsigned long long ms = timeout_ms > 0 ? (unsigned long long)timeout_ms : 5000;
  c->deadline = ms <= (ULLONG_MAX - now) / 1000000ULL ? now + ms * 1000000ULL : ULLONG_MAX;
  if (c->timer_index == SIZE_MAX) {
    jyt_ur_timer_place(s, s->timer_count++, slot);
  }
  jyt_ur_timer_reorder(s, c->timer_index);
}

/* ---- connection state ---- */

static int jyt_ur_ensure_conn(JytWebUringShard *s, uint32_t slot) {
  if (slot < s->conns_cap) return 1;
  size_t next = s->conns_cap ? s->conns_cap : 256u;
  while (next <= slot) next *= 2u;
  if (next > s->slots) next = s->slots;
  if (slot >= next) return 0;
  JytUrConn *g = (JytUrConn *)realloc(s->conns, next * sizeof(*g));
  if (!g) return 0;
  s->conns = g;
  for (size_t i = 0; i < s->conns_cap; i++) {
    if ((g[i].flags & JYT_UR_F_OPEN) && !g[i].buf_is_heap) g[i].buf = g[i].inline_in;
  }
  uint32_t *gt = (uint32_t *)realloc(s->timers, next * sizeof(*gt));
  if (!gt) return 0;
  s->timers = gt;
  s->timers_cap = next;
  memset(g + s->conns_cap, 0, (next - s->conns_cap) * sizeof(*g));
  for (size_t i = s->conns_cap; i < next; i++) g[i].timer_index = SIZE_MAX;
  s->conns_cap = next;
  return 1;
}

static int jyt_ur_arm_accept(JytWebUringShard *s) {
  struct io_uring_sqe *sqe = jyt_ur_get_sqe(s);
  if (!sqe) return 0;
  s->accept_gen++;
  sqe->opcode = IORING_OP_ACCEPT;
  sqe->fd = s->listen_fd;
  sqe->ioprio = IORING_ACCEPT_MULTISHOT;
  sqe->file_index = IORING_FILE_INDEX_ALLOC;
  sqe->user_data = jyt_ur_tag(JYT_UR_OP_ACCEPT, 0, s->accept_gen);
  s->accept_armed = 1;
  s->outstanding++;
  return 1;
}

static int jyt_ur_arm_recv(JytWebUringShard *s, uint32_t slot) {
  JytUrConn *c = &s->conns[slot];
  struct io_uring_sqe *sqe = jyt_ur_get_sqe(s);
  if (!sqe) return 0;
  sqe->opcode = IORING_OP_RECV;
  sqe->fd = (int)slot;
  sqe->flags = IOSQE_FIXED_FILE | IOSQE_BUFFER_SELECT;
  sqe->ioprio = IORING_RECV_MULTISHOT;
  sqe->buf_group = JYT_UR_BGID;
  sqe->user_data = jyt_ur_tag(JYT_UR_OP_RECV, slot, c->gen);
  c->flags |= JYT_UR_F_RECV;
  s->outstanding++;
  return 1;
}

static int jyt_ur_queue_close_direct(JytWebUringShard *s, uint32_t slot, int cancel) {
  unsigned need = cancel ? 2u : 1u;
  if (jyt_ur_sq_space(&s->ring) < need) {
    if (jyt_ur_submit_only(s) < 0) return 0;
    if (jyt_ur_sq_space(&s->ring) < need) return 0;
  }
  if (cancel) {
    struct io_uring_sqe *sqe = jyt_ur_get_sqe(s);
    if (!sqe) return 0;
    sqe->opcode = IORING_OP_ASYNC_CANCEL;
    sqe->fd = (int)slot;
    sqe->cancel_flags = IORING_ASYNC_CANCEL_FD_FIXED | IORING_ASYNC_CANCEL_ALL;
    sqe->flags = IOSQE_IO_HARDLINK | IOSQE_CQE_SKIP_SUCCESS;
    sqe->user_data = jyt_ur_tag(JYT_UR_OP_CANCEL, slot, 0);
  }
  struct io_uring_sqe *sqe = jyt_ur_get_sqe(s);
  if (!sqe) return 0;
  sqe->opcode = IORING_OP_CLOSE;
  sqe->fd = 0;
  sqe->file_index = slot + 1u; /* Linux UAPI: fixed file index is 1-based */
  sqe->flags = IOSQE_CQE_SKIP_SUCCESS;
  sqe->user_data = jyt_ur_tag(JYT_UR_OP_CLOSE, slot, 0);
  return 1;
}

static int jyt_ur_queue_refuse_503_direct(JytWebUringShard *s, uint32_t slot) {
  if (jyt_ur_sq_space(&s->ring) < 2u) {
    if (jyt_ur_submit_only(s) < 0) return 0;
    if (jyt_ur_sq_space(&s->ring) < 2u) return 0;
  }
  struct io_uring_sqe *send_sqe = jyt_ur_get_sqe(s);
  if (!send_sqe) return 0;
  send_sqe->opcode = IORING_OP_SEND;
  send_sqe->fd = (int)slot;
  send_sqe->flags = IOSQE_FIXED_FILE | IOSQE_IO_HARDLINK | IOSQE_CQE_SKIP_SUCCESS;
  send_sqe->addr = (uint64_t)(uintptr_t)jyt_web_connection_busy;
  send_sqe->len = (uint32_t)(sizeof(jyt_web_connection_busy) - 1u);
  send_sqe->msg_flags = MSG_NOSIGNAL;
  send_sqe->user_data = jyt_ur_tag(JYT_UR_OP_CLOSE, slot, 0);

  struct io_uring_sqe *close_sqe = jyt_ur_get_sqe(s);
  if (!close_sqe) return 0;
  close_sqe->opcode = IORING_OP_CLOSE;
  close_sqe->fd = 0;
  close_sqe->file_index = slot + 1u;
  close_sqe->flags = IOSQE_CQE_SKIP_SUCCESS;
  close_sqe->user_data = jyt_ur_tag(JYT_UR_OP_CLOSE, slot, 0);
  return 1;
}

static void jyt_ur_close_conn(JytWebUringShard *s, uint32_t slot) {
  JytUrConn *c = &s->conns[slot];
  if (!(c->flags & JYT_UR_F_OPEN)) return;
  jyt_ur_timer_remove(s, c);
  int had_ops = (c->flags & (JYT_UR_F_RECV | JYT_UR_F_SENDING)) != 0;
  if ((c->flags & JYT_UR_F_SENDING) && c->flight) {
    jyt_ur_orphan_add(s, jyt_ur_tag(JYT_UR_OP_SEND, slot, c->gen), c->flight);
    c->flight = NULL;
  } else {
    free(c->flight);
    c->flight = NULL;
  }
  if (c->buf_is_heap && c->buf) free(c->buf);
  free(c->out);
  uint32_t gen = c->gen + 1u;
  memset(c, 0, sizeof(*c));
  c->gen = gen;
  c->timer_index = SIZE_MAX;
  s->active--;
  jyt_web_shard_release_admit(s->serve);
  if (!jyt_ur_queue_close_direct(s, slot, had_ops)) {
    (void)jyt_ur_list_push(&s->close_backlog, (slot << 1) | (uint32_t)(had_ops ? 1 : 0));
  }
}

static void jyt_ur_mark_dirty(JytWebUringShard *s, uint32_t slot) {
  JytUrConn *c = &s->conns[slot];
  if (c->flags & JYT_UR_F_DIRTY) return;
  c->flags |= JYT_UR_F_DIRTY;
  (void)jyt_ur_list_push(&s->dirty, slot);
}

static int jyt_ur_append_out(JytWebUringShard *s, uint32_t slot,
                             const char *p1, size_t l1, const char *p2, size_t l2,
                             int count_completed, int want_close) {
  JytUrConn *c = &s->conns[slot];
  size_t add = l1 + l2;
  if (c->out_len + add > c->out_cap) {
    size_t next = c->out_cap ? c->out_cap * 2u : 512u;
    while (next < c->out_len + add) next *= 2u;
    char *g = (char *)realloc(c->out, next);
    if (!g) {
      atomic_fetch_add_explicit(&s->serve->failed, 1, memory_order_relaxed);
      jyt_ur_close_conn(s, slot);
      return 0;
    }
    c->out = g;
    c->out_cap = next;
  }
  if (l1 > 0) memcpy(c->out + c->out_len, p1, l1);
  if (l2 > 0) memcpy(c->out + c->out_len + l1, p2, l2);
  c->out_len += add;
  if (count_completed) c->completed_queued++;
  if (want_close) c->flags |= JYT_UR_F_WANT_CLOSE;
  jyt_ur_mark_dirty(s, slot);
  return 1;
}

static int jyt_ur_submit_send(JytWebUringShard *s, uint32_t slot) {
  JytUrConn *c = &s->conns[slot];
  struct io_uring_sqe *sqe = jyt_ur_get_sqe(s);
  if (!sqe) return 0;
  size_t left = c->flight_len - c->flight_sent;
  if (left > 0x7fffffffu) left = 0x7fffffffu;
  sqe->opcode = IORING_OP_SEND;
  sqe->fd = (int)slot;
  sqe->flags = IOSQE_FIXED_FILE;
  sqe->addr = (uint64_t)(uintptr_t)(c->flight + c->flight_sent);
  sqe->len = (uint32_t)left;
  sqe->msg_flags = MSG_NOSIGNAL;
  sqe->user_data = jyt_ur_tag(JYT_UR_OP_SEND, slot, c->gen);
  c->flags |= JYT_UR_F_SENDING;
  s->outstanding++;
  return 1;
}

static void jyt_ur_consume_in(JytUrConn *c, size_t consumed) {
  if (consumed >= c->len) {
    if (c->buf_is_heap) {
      free(c->buf);
      c->buf = c->inline_in;
      c->buf_is_heap = 0;
      c->cap = JYT_UR_INLINE_IN;
    }
    c->len = 0;
    c->inline_in[0] = '\0';
    return;
  }
  size_t rem = c->len - consumed;
  if (c->buf_is_heap && rem <= JYT_UR_INLINE_IN) {
    memcpy(c->inline_in, c->buf + consumed, rem);
    free(c->buf);
    c->buf = c->inline_in;
    c->buf_is_heap = 0;
    c->cap = JYT_UR_INLINE_IN;
  } else {
    memmove(c->buf, c->buf + consumed, rem);
  }
  c->len = rem;
  c->buf[rem] = '\0';
}

static void jyt_ur_process_input(JytWebUringShard *s, uint32_t slot) {
  JytUrConn *c = &s->conns[slot];
  JytWebServeState *serve = s->serve;
  size_t max_req = JYT_WEB_SERVE_MAX_REQUEST_BYTES(serve);
  while (c->flags & JYT_UR_F_OPEN) {
    if (c->flags & JYT_UR_F_WANT_CLOSE) return;
    if (c->len == 0) {
      if (c->flags & JYT_UR_F_READ_CLOSED) {
        if (!(c->flags & JYT_UR_F_SENDING) && c->out_len == 0) jyt_ur_close_conn(s, slot);
        else { c->flags |= JYT_UR_F_WANT_CLOSE; jyt_ur_mark_dirty(s, slot); }
        return;
      }
      jyt_ur_timer_arm(s, slot, serve->keepalive_idle_ms);
      return;
    }
    size_t req_len = 0;
    int client_ka = 0;
    JytWebFrame frame = jyt_web_conn_frame_limit_ka(c->buf, c->len, max_req, &req_len, &client_ka);
    if (frame == JYT_WEB_FRAME_COMPLETE) {
      int keep = serve->max_requests < 0 && serve->keepalive_enabled && client_ka;
      if ((c->flags & JYT_UR_F_READ_CLOSED) && req_len == c->len) keep = 0;

      if (serve->resource_open && !s->resource_opened) {
        if (!jyt_web_worker_resource_open(serve, &s->hooks, &s->armed)) {
          jyt_ur_consume_in(c, req_len);
          (void)jyt_ur_append_out(s, slot, jyt_web_connection_busy,
                                  sizeof(jyt_web_connection_busy) - 1, NULL, 0, 0, 1);
          return;
        }
        s->resource_opened = 1;
        if (s->armed_box) jyt_llvm_release_value_ptr(s->armed_box);
        s->armed_box = jyt_llvm_box_value(jyt_value_clone(s->armed));
      }

      void *req_region = jyt_region_push_turn();
      JytValue response = jyt_nil();
      if (serve->dispatch_takes_parsed && serve->invoker == jyt_web_compiled_serve_invoker && s->armed_box &&
          serve->dispatch_fn.kind == JYT_CALLABLE && serve->dispatch_fn.as.callable_value &&
          serve->dispatch_fn.as.callable_value->entry) {
        const JytValue *worker_res = s->resource_opened ? jyt_web_borrow_key_ref(s->armed, "worker_resource") : NULL;
        JytValue parsed_req = jyt_web_parse_raw_buf((const unsigned char *)c->buf, req_len,
                                                    NULL, 0u, worker_res, NULL);
        jyt_ur_consume_in(c, req_len);
        if (parsed_req.kind != JYT_NIL) {
          JytValue *argv[] = {
            jyt_llvm_box_retain(s->armed_box),
            jyt_llvm_box_value(parsed_req),
          };
          JytValue *boxed = jyt_rt_callable_invoke_owned_argv(&serve->dispatch_fn, argv, 2);
          response = jyt_runtime_take_boxed_value(boxed, jyt_nil());
        }
      } else {
        JytValue raw = jyt_string_from_range(c->buf, req_len);
        JytValue peer = jyt_nil();
        jyt_ur_consume_in(c, req_len);
        if (serve->invoker == jyt_web_compiled_serve_invoker && s->armed_box &&
            serve->dispatch_fn.kind == JYT_CALLABLE && serve->dispatch_fn.as.callable_value &&
            serve->dispatch_fn.as.callable_value->entry) {
          JytValue *argv[] = {
            jyt_llvm_box_retain(s->armed_box),
            jyt_llvm_box_value(raw),
            jyt_llvm_box_value(peer),
          };
          raw = jyt_nil();
          peer = jyt_nil();
          JytValue *boxed = jyt_rt_callable_invoke_owned_argv(&serve->dispatch_fn, argv, 3);
          response = jyt_runtime_take_boxed_value(boxed, jyt_nil());
        } else {
          response = serve->invoker(serve->dispatch_fn, &s->armed, &raw, &peer);
          jyt_value_release(raw);
          jyt_value_release(peer);
        }
      }

      if (response.kind == JYT_NIL) {
        jyt_region_pop_turn(req_region);
        atomic_fetch_add_explicit(&serve->failed, 1, memory_order_relaxed);
        (void)jyt_ur_append_out(s, slot, jyt_web_reply_bad_request, sizeof(jyt_web_reply_bad_request) - 1,
                                NULL, 0, 0, 1);
        return;
      }
      JytWebHdrScratch hdr;
      const char *body = NULL;
      size_t body_len = 0;
      int fmt_ok = 0;
      {
        JytRuntimeRecovery recovery;
        jyt_runtime_recovery_push(&recovery);
        if (JYT_RUNTIME_RECOVERY_MARK(&recovery) == 0) {
          fmt_ok = jyt_web_format_response_headers_opts(response, keep, serve->date_header, &hdr, &body, &body_len);
          jyt_runtime_recovery_pop(&recovery, 0);
        } else {
          jyt_runtime_recovery_pop(&recovery, 1);
          fmt_ok = 0;
        }
      }
      if (!fmt_ok) {
        jyt_value_release(response);
        jyt_region_pop_turn(req_region);
        atomic_fetch_add_explicit(&serve->failed, 1, memory_order_relaxed);
        jyt_ur_close_conn(s, slot);
        return;
      }
      int appended = jyt_ur_append_out(s, slot, hdr.data, hdr.length, body, body_len, 1, !keep);
      if (hdr.data != hdr.inline_buf) free(hdr.data);
      jyt_value_release(response);
      jyt_region_pop_turn(req_region);
      if (!appended || !keep) return;
      continue;
    }
    if (frame != JYT_WEB_FRAME_INCOMPLETE || c->len > max_req) {
      size_t rlen = 0;
      const char *ref = jyt_web_frame_refusal(frame != JYT_WEB_FRAME_INCOMPLETE ? frame : JYT_WEB_FRAME_BAD,
                                              &rlen, NULL);
      atomic_fetch_add_explicit(&serve->failed, 1, memory_order_relaxed);
      (void)jyt_ur_append_out(s, slot, ref, rlen, NULL, 0, 0, 1);
      return;
    }
    if (c->flags & JYT_UR_F_READ_CLOSED) {
      if (!(c->flags & JYT_UR_F_SENDING) && c->out_len == 0) jyt_ur_close_conn(s, slot);
      else { c->flags |= JYT_UR_F_WANT_CLOSE; jyt_ur_mark_dirty(s, slot); }
      return;
    }
    jyt_ur_timer_arm(s, slot, serve->read_timeout_ms);
    return;
  }
}

static void jyt_ur_prepare_sqes(JytWebUringShard *s) {
  size_t kept = 0;
  for (size_t i = 0; i < s->close_backlog.len; i++) {
    uint32_t entry = s->close_backlog.items[i];
    if (!jyt_ur_queue_close_direct(s, entry >> 1, (int)(entry & 1u))) {
      s->close_backlog.items[kept++] = entry;
    }
  }
  s->close_backlog.len = kept;

  kept = 0;
  for (size_t i = 0; i < s->dirty.len; i++) {
    uint32_t slot = s->dirty.items[i];
    JytUrConn *c = &s->conns[slot];
    c->flags &= ~JYT_UR_F_DIRTY;
    if (!(c->flags & JYT_UR_F_OPEN)) continue;
    if (c->flags & JYT_UR_F_SENDING) continue;
    if (c->flight_sent < c->flight_len) {
      if (!jyt_ur_submit_send(s, slot)) { c->flags |= JYT_UR_F_DIRTY; s->dirty.items[kept++] = slot; }
      continue;
    }
    if (c->out_len > 0) {
      free(c->flight);
      c->flight = c->out;
      c->flight_len = c->out_len;
      c->flight_sent = 0;
      c->completed_in_flight = c->completed_queued;
      c->completed_queued = 0;
      c->out = NULL;
      c->out_len = 0;
      c->out_cap = 0;
      if (!jyt_ur_submit_send(s, slot)) { c->flags |= JYT_UR_F_DIRTY; s->dirty.items[kept++] = slot; }
      else jyt_ur_timer_arm(s, slot, s->serve->read_timeout_ms);
      continue;
    }
    if (c->flags & JYT_UR_F_WANT_CLOSE) {
      jyt_ur_close_conn(s, slot);
    }
  }
  s->dirty.len = kept;

  kept = 0;
  for (size_t i = 0; i < s->rearm.len; i++) {
    uint32_t slot = s->rearm.items[i];
    JytUrConn *c = &s->conns[slot];
    c->flags &= ~JYT_UR_F_REARM;
    if (!(c->flags & JYT_UR_F_OPEN) || (c->flags & JYT_UR_F_RECV) || (c->flags & JYT_UR_F_READ_CLOSED)) continue;
    if (!jyt_ur_arm_recv(s, slot)) {
      c->flags |= JYT_UR_F_REARM;
      s->rearm.items[kept++] = slot;
    }
  }
  s->rearm.len = kept;

  if (s->listening && !s->accept_armed && !s->closing) {
    (void)jyt_ur_arm_accept(s);
  }
}

static void jyt_ur_handle_cqe(JytWebUringShard *s, const struct io_uring_cqe *cqe) {
  unsigned op = (unsigned)(cqe->user_data & 0xffu);
  uint32_t slot = (uint32_t)((cqe->user_data >> 8) & 0xffffffu);
  uint32_t gen = (uint32_t)(cqe->user_data >> 32);
  int more = (cqe->flags & IORING_CQE_F_MORE) != 0;

  if (!more && (op == JYT_UR_OP_ACCEPT || op == JYT_UR_OP_RECV || op == JYT_UR_OP_SEND)) {
    if (s->outstanding > 0) s->outstanding--;
  }

  if (op == JYT_UR_OP_ACCEPT) {
    if (!more && gen == s->accept_gen) s->accept_armed = 0;
    if (cqe->res < 0) return;
    uint32_t new_slot = (uint32_t)cqe->res;
    JytWebServeState *serve = s->serve;
    if (s->closing || !s->listening) {
      (void)jyt_ur_queue_close_direct(s, new_slot, 0);
      return;
    }
    if (atomic_load_explicit(&jyt_web_shed_active, memory_order_relaxed)) {
      atomic_fetch_add_explicit(&serve->shed_rejected, 1, memory_order_relaxed);
      if (!jyt_ur_queue_refuse_503_direct(s, new_slot))
        (void)jyt_ur_queue_close_direct(s, new_slot, 0);
      return;
    }
    long accepted = atomic_fetch_add_explicit(&serve->accepted, 1, memory_order_relaxed) + 1;
    if (serve->max_requests >= 0 && accepted > serve->max_requests) {
      atomic_fetch_sub_explicit(&serve->accepted, 1, memory_order_relaxed);
      s->listening = 0;
      (void)jyt_ur_queue_close_direct(s, new_slot, 0);
      return;
    }
    if (serve->max_requests >= 0 && accepted == serve->max_requests) s->listening = 0;
    if (!jyt_web_shard_try_admit(serve)) {
      atomic_fetch_add_explicit(&serve->conn_rejected, 1, memory_order_relaxed);
      if (!jyt_ur_queue_refuse_503_direct(s, new_slot))
        (void)jyt_ur_queue_close_direct(s, new_slot, 0);
      return;
    }
    if (!jyt_ur_ensure_conn(s, new_slot)) {
      jyt_web_shard_release_admit(serve);
      atomic_fetch_add_explicit(&serve->conn_rejected, 1, memory_order_relaxed);
      if (!jyt_ur_queue_refuse_503_direct(s, new_slot))
        (void)jyt_ur_queue_close_direct(s, new_slot, 0);
      return;
    }
    JytUrConn *c = &s->conns[new_slot];
    uint32_t next_gen = c->gen + 1u;
    memset(c, 0, sizeof(*c));
    c->gen = next_gen;
    c->flags = JYT_UR_F_OPEN;
    c->buf = c->inline_in;
    c->cap = JYT_UR_INLINE_IN;
    c->inline_in[0] = '\0';
    c->timer_index = SIZE_MAX;
    s->active++;
    s->last_active_ns = s->batch_now_ns;
    s->idle_collected = 0;
    jyt_ur_timer_arm(s, new_slot, serve->keepalive_idle_ms);
    if (!jyt_ur_arm_recv(s, new_slot)) {
      c->flags |= JYT_UR_F_REARM;
      (void)jyt_ur_list_push(&s->rearm, new_slot);
    }
    return;
  }

  if (op == JYT_UR_OP_RECV) {
    int has_buf = (cqe->flags & IORING_CQE_F_BUFFER) != 0;
    uint16_t bid = has_buf ? (uint16_t)(cqe->flags >> IORING_CQE_BUFFER_SHIFT) : 0;
    JytUrConn *c = (slot < s->conns_cap && (s->conns[slot].flags & JYT_UR_F_OPEN) && s->conns[slot].gen == gen)
                   ? &s->conns[slot] : NULL;
    if (c && !more) c->flags &= ~JYT_UR_F_RECV;
    if (!c) {
      if (has_buf) jyt_ur_recycle_buf(s, bid);
      return;
    }
    if (cqe->res > 0 && has_buf) {
      size_t n = (size_t)cqe->res;
      size_t max_req = JYT_WEB_SERVE_MAX_REQUEST_BYTES(s->serve);
      if (c->len + n > max_req + 4096u) {
        jyt_ur_recycle_buf(s, bid);
        size_t rlen = 0;
        const char *ref = jyt_web_frame_refusal(JYT_WEB_FRAME_TOO_LARGE, &rlen, NULL);
        atomic_fetch_add_explicit(&s->serve->failed, 1, memory_order_relaxed);
        (void)jyt_ur_append_out(s, slot, ref, rlen, NULL, 0, 0, 1);
        return;
      }
      if (c->cap - c->len < n) {
        size_t next = c->cap * 2u;
        while (next - c->len < n) next *= 2u;
        char *grown;
        if (!c->buf_is_heap) {
          grown = (char *)malloc(next + 1u);
          if (grown && c->len > 0) memcpy(grown, c->inline_in, c->len);
        } else {
          grown = (char *)realloc(c->buf, next + 1u);
        }
        if (!grown) {
          jyt_ur_recycle_buf(s, bid);
          atomic_fetch_add_explicit(&s->serve->failed, 1, memory_order_relaxed);
          jyt_ur_close_conn(s, slot);
          return;
        }
        c->buf = grown;
        c->buf_is_heap = 1;
        c->cap = next;
      }
      memcpy(c->buf + c->len, s->bufs + (size_t)bid * s->buf_size, n);
      c->len += n;
      c->buf[c->len] = '\0';
      jyt_ur_recycle_buf(s, bid);
      jyt_ur_process_input(s, slot);
      if ((c->flags & JYT_UR_F_OPEN) && !more && !(c->flags & JYT_UR_F_RECV) && !(c->flags & JYT_UR_F_REARM)) {
        c->flags |= JYT_UR_F_REARM;
        (void)jyt_ur_list_push(&s->rearm, slot);
      }
      return;
    }
    if (has_buf) jyt_ur_recycle_buf(s, bid);
    if (cqe->res == -ENOBUFS) {
      if (!(c->flags & JYT_UR_F_REARM)) {
        c->flags |= JYT_UR_F_REARM;
        (void)jyt_ur_list_push(&s->rearm, slot);
      }
      return;
    }
    if (cqe->res == 0) {
      c->flags |= JYT_UR_F_READ_CLOSED;
      if (!(c->flags & JYT_UR_F_SENDING) && c->out_len == 0 && c->len == 0) jyt_ur_close_conn(s, slot);
      else jyt_ur_process_input(s, slot);
      return;
    }
    jyt_ur_close_conn(s, slot);
    return;
  }

  if (op == JYT_UR_OP_SEND) {
    JytUrConn *c = (slot < s->conns_cap && (s->conns[slot].flags & JYT_UR_F_OPEN) && s->conns[slot].gen == gen)
                   ? &s->conns[slot] : NULL;
    if (!c) {
      jyt_ur_orphan_free(s, cqe->user_data);
      return;
    }
    c->flags &= ~JYT_UR_F_SENDING;
    if (cqe->res <= 0) {
      atomic_fetch_add_explicit(&s->serve->failed, 1, memory_order_relaxed);
      jyt_ur_close_conn(s, slot);
      return;
    }
    c->flight_sent += (size_t)cqe->res;
    if (c->flight_sent < c->flight_len) {
      jyt_ur_mark_dirty(s, slot);
      return;
    }
    free(c->flight);
    c->flight = NULL;
    c->flight_len = 0;
    c->flight_sent = 0;
    if (c->completed_in_flight > 0) {
      atomic_fetch_add_explicit(&s->serve->completed, (long)c->completed_in_flight, memory_order_relaxed);
      c->completed_in_flight = 0;
    }
    if (c->out_len > 0 || (c->flags & JYT_UR_F_WANT_CLOSE)) {
      jyt_ur_mark_dirty(s, slot);
    } else if (c->flags & JYT_UR_F_READ_CLOSED) {
      jyt_ur_close_conn(s, slot);
    } else {
      jyt_ur_timer_arm(s, slot, s->serve->keepalive_idle_ms);
    }
  }
}

static int jyt_ur_drain_cq(JytWebUringShard *s) {
  int count = 0;
  for (;;) {
    uint32_t head = *s->ring.cq_head;
    uint32_t tail = atomic_load_explicit((_Atomic uint32_t *)s->ring.cq_tail, memory_order_acquire);
    while (head != tail) {
      struct io_uring_cqe cqe = s->ring.cqes[head & s->ring.cq_mask];
      head++;
      atomic_store_explicit((_Atomic uint32_t *)s->ring.cq_head, head, memory_order_release);
      jyt_ur_handle_cqe(s, &cqe);
      count++;
    }
    uint32_t sqf = atomic_load_explicit((_Atomic uint32_t *)s->ring.sq_flags, memory_order_acquire);
    if (!(sqf & IORING_SQ_CQ_OVERFLOW)) break;
    int r;
    do { r = jyt_ur_sys_enter(s->ring.fd, 0, 0, IORING_ENTER_GETEVENTS, NULL, 0); } while (r == -EINTR);
    if (r < 0) break;
  }
  return count;
}

static int jyt_ur_wait_ms(const JytWebUringShard *s) {
  int ms = -1;
  if (s->timer_count > 0) {
    unsigned long long dl = s->conns[s->timers[0]].deadline;
    unsigned long long now = s->batch_now_ns;
    if (dl <= now) return 0;
    unsigned long long ns = dl - now;
    unsigned long long dms = ns / 1000000ULL + (ns % 1000000ULL != 0);
    ms = dms <= (unsigned long long)INT_MAX ? (int)dms : INT_MAX;
  }
  if (!s->idle_collected && s->active == 0) {
    if (ms < 0 || ms > JYT_UR_IDLE_COLLECT_MS) ms = JYT_UR_IDLE_COLLECT_MS;
  }
  return ms;
}

static void *jyt_web_uring_shard_main(void *arg) {
  jyt_safepoint_thread_start();
  jyt_alloc_shard_bind_thread();
  JytWebUringShard *s = (JytWebUringShard *)arg;
  JytWebServeState *serve = s->serve;

  /* Setup ring on the thread that owns it (SINGLE_ISSUER). */
  unsigned sq = JYT_UR_SQ_ENTRIES;
  unsigned queue = JYT_LISTEN_BACKLOG;
  FILE *somax = fopen("/proc/sys/net/core/somaxconn", "r");
  if (somax) {
    unsigned cap = 0;
    if (fscanf(somax, "%u", &cap) == 1 && cap > 0 && cap < queue) queue = cap;
    fclose(somax);
  }
  unsigned cq = jyt_ur_pow2(queue * 2u > sq * 4u ? queue * 2u : sq * 4u, sq, 65536u);
  s->slots = (uint32_t)(serve->conn_cap > 16 ? serve->conn_cap + 16 : 64);
  if (s->slots > 65536u) s->slots = 65536u;
  s->nbufs = JYT_UR_NBUFS;
  s->buf_size = JYT_UR_BUF_SIZE;

  if (!jyt_ur_ring_open(&s->ring, sq, cq)) { s->broken = 1; return NULL; }
  if (!jyt_ur_register_sparse_files(s->ring.fd, s->slots)) {
    jyt_ur_ring_close(&s->ring); s->broken = 1; return NULL;
  }
  s->br = jyt_ur_register_buf_ring(s->ring.fd, s->nbufs, &s->br_bytes);
  if (!s->br) {
    jyt_ur_ring_close(&s->ring); s->broken = 1; return NULL;
  }
  s->bufs_bytes = (size_t)s->nbufs * s->buf_size;
  void *bmem = mmap(NULL, s->bufs_bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  if (bmem == MAP_FAILED) {
    jyt_ur_unregister_buf_ring(s->ring.fd, s->br, s->br_bytes);
    jyt_ur_ring_close(&s->ring); s->broken = 1; return NULL;
  }
  s->bufs = (char *)bmem;
  for (uint32_t i = 0; i < s->nbufs; i++) jyt_ur_recycle_buf(s, (uint16_t)i);
  jyt_ur_publish_bufs(s);

  s->armed = jyt_value_copy_isolated(serve->armed);
  s->hooks = jyt_web_worker_hooks_take(serve);
  s->resource_opened = 0;
  s->armed_box = serve->resource_open ? NULL : jyt_llvm_box_value(jyt_value_clone(s->armed));
  long prev_budget_ms = jyt_web_current_request_budget_ms;
  jyt_web_current_request_budget_ms = serve->request_timeout_ms;

  int one = 1;
  (void)setsockopt(s->listen_fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  s->listening = 1;
  atomic_fetch_add_explicit(&serve->workers_live, 1, memory_order_relaxed);
  s->batch_now_ns = jyt_now_ns();
  jyt_web_batch_now_ns = s->batch_now_ns;
  s->last_active_ns = s->batch_now_ns;
  s->idle_collected = 1;

  for (;;) {
    if (!s->listening && s->active == 0) break;
    jyt_ur_prepare_sqes(s);
    jyt_ur_publish_bufs(s);

    uint32_t to_submit = jyt_ur_sq_pending(&s->ring);
    if (to_submit > 0) {
      atomic_store_explicit((_Atomic uint32_t *)s->ring.sq_tail, s->ring.sq_local_tail, memory_order_release);
    }
    int timeout_ms = jyt_ur_wait_ms(s);
    struct __kernel_timespec ts;
    struct io_uring_getevents_arg ext;
    memset(&ext, 0, sizeof(ext));
    if (timeout_ms >= 0) {
      ts.tv_sec = timeout_ms / 1000;
      ts.tv_nsec = (timeout_ms % 1000) * 1000000LL;
      ext.ts = (uint64_t)(uintptr_t)&ts;
    }
    int r;
    do {
      r = jyt_ur_sys_enter(s->ring.fd, to_submit, 1,
                           IORING_ENTER_GETEVENTS | IORING_ENTER_EXT_ARG,
                           &ext, sizeof(ext));
      to_submit = 0;
    } while (r == -EINTR);
    if (r < 0 && r != -ETIME && r != -EAGAIN && r != -EBUSY) { s->broken = 1; break; }

    s->batch_now_ns = jyt_now_ns();
    jyt_web_batch_now_ns = s->batch_now_ns;
    int got = jyt_ur_drain_cq(s);
    if (got > 0) {
      s->last_active_ns = s->batch_now_ns;
      s->idle_collected = 0;
    }
    while (s->timer_count && s->conns[s->timers[0]].deadline <= s->batch_now_ns) {
      uint32_t slot = s->timers[0];
      if ((s->conns[slot].flags & JYT_UR_F_SENDING) || s->conns[slot].out_len > 0)
        atomic_fetch_add_explicit(&serve->failed, 1, memory_order_relaxed);
      jyt_ur_close_conn(s, slot);
    }
    if (!s->idle_collected && s->active == 0 &&
        s->batch_now_ns - s->last_active_ns >= (unsigned long long)JYT_UR_IDLE_COLLECT_MS * 1000000ULL) {
      s->idle_collected = 1;
      jyt_thread_idle_collect();
    }
  }

  /* Drain & cancel outstanding ops before releasing buffers. */
  jyt_web_batch_now_ns = 0;
  s->closing = 1;
  for (size_t i = 0; i < s->conns_cap; i++) {
    if (s->conns[i].flags & JYT_UR_F_OPEN) jyt_ur_close_conn(s, (uint32_t)i);
  }
  if (!s->broken) {
    struct io_uring_sqe *sqe = jyt_ur_get_sqe(s);
    if (sqe) {
      sqe->opcode = IORING_OP_ASYNC_CANCEL;
      sqe->cancel_flags = IORING_ASYNC_CANCEL_ANY;
      sqe->flags = IOSQE_CQE_SKIP_SUCCESS;
      sqe->user_data = jyt_ur_tag(JYT_UR_OP_CANCEL, 0, 0);
    }
    unsigned long long dl = jyt_now_ns() + 1000000000ULL;
    while (jyt_now_ns() < dl && (s->outstanding > 0 || s->close_backlog.len > 0)) {
      jyt_ur_prepare_sqes(s);
      jyt_ur_publish_bufs(s);
      uint32_t n = jyt_ur_sq_pending(&s->ring);
      if (n > 0) atomic_store_explicit((_Atomic uint32_t *)s->ring.sq_tail, s->ring.sq_local_tail, memory_order_release);
      struct __kernel_timespec ts = { .tv_sec = 0, .tv_nsec = 20000000LL };
      struct io_uring_getevents_arg ext = { 0, 0, 0, (uint64_t)(uintptr_t)&ts };
      if (jyt_ur_sys_enter(s->ring.fd, n, s->outstanding ? 1 : 0,
                           IORING_ENTER_GETEVENTS | IORING_ENTER_EXT_ARG, &ext, sizeof(ext)) < 0) break;
      (void)jyt_ur_drain_cq(s);
    }
  }
  int quiet = s->outstanding == 0;
  if (quiet) jyt_ur_unregister_buf_ring(s->ring.fd, s->br, s->br_bytes);
  jyt_ur_ring_close(&s->ring);
  if (quiet) {
    munmap(s->bufs, s->bufs_bytes);
    for (size_t i = 0; i < s->orphans_len; i++) free(s->orphans[i].buffer);
  }
  free(s->orphans);
  free(s->conns);
  free(s->timers);
  free(s->dirty.items);
  free(s->rearm.items);
  free(s->close_backlog.items);
  jyt_web_current_request_budget_ms = prev_budget_ms;
  if (s->armed_box) { jyt_llvm_release_value_ptr(s->armed_box); s->armed_box = NULL; }
  if (s->resource_opened) {
    jyt_web_worker_resource_close(serve, &s->hooks, s->armed);
    s->resource_opened = 0;
  }
  jyt_value_release(s->armed);
  jyt_web_worker_hooks_release(&s->hooks);
  atomic_fetch_sub_explicit(&serve->workers_live, 1, memory_order_relaxed);
  return NULL;
}

static int jyt_web_uring_serve(JytWebServeState *serve, int *worker_fds, long workers, int per_worker_listeners) {
  /* io_uring fixed-file multishot accept needs a listener per shard (SO_REUSEPORT on Linux)
   * or a single shard when sharing a listener / capture_peer / finite max_requests.
   * When capture_peer is requested, fall back to epoll shard loop (direct descriptors lack getpeername). */
  if (serve->capture_peer) return jyt_web_shard_serve(serve, worker_fds, workers, per_worker_listeners);
  long shard_count = (serve->max_requests >= 0 || workers <= 1 || !per_worker_listeners) ? 1 : workers;
  JytWebUringShard *shards = (JytWebUringShard *)calloc((size_t)shard_count, sizeof(*shards));
  if (!shards) return 0;
  for (long i = 0; i < shard_count; i++) {
    shards[i].serve = serve;
    shards[i].listen_fd = worker_fds[i];
    shards[i].ring.fd = -1;
  }
  serve->workers_total = shard_count;
  int ok = 1;
  if (shard_count == 1) {
    (void)jyt_web_uring_shard_main(&shards[0]);
    if (shards[0].broken) ok = 0;
  } else {
    atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
    long started = 0;
    for (long i = 0; i < shard_count; i++) {
      if (pthread_create(&shards[i].thread, jyt_default_worker_thread_attr(0), jyt_web_uring_shard_main, &shards[i]) == 0) {
        started++;
      } else {
        ok = 0;
        break;
      }
    }
    for (long i = 0; i < started; i++) {
      pthread_join(shards[i].thread, NULL);
      if (shards[i].broken) ok = 0;
    }
  }
  free(shards);
  return ok;
}

#else

static inline int jyt_web_uring_available(void) { return 0; }

#endif /* JYT_WEB_URING_SUPPORTED */
