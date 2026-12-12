// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"

static void jyt_rt_actors_ensure_init(void);


/* Execution model is chosen once at spawn, immutable afterwards, and is the discriminator for the single `step` slot. */
typedef void (*JytSupervisorStepFn)(JytActor *self, void *arg, JytValue message);

typedef enum {
  JYT_ACTOR_MODEL_POOLED_RECORD = 3, /* pooled, record-MIR step; step is JytRecordActorStepFn */
  JYT_ACTOR_MODEL_POOLED_SUPERVISOR = 5, /* pooled supervisor; step is JytSupervisorStepFn, arg is its JytSupervisorArgs */
  JYT_ACTOR_MODEL_REMOTE_PROXY = 6 /* distributed remote actor handle proxy */
} JytActorModel;

static void jyt_dist_proxy_send_take(JytActor *actor, JytValue message);
static JytValue jyt_dist_proxy_call(JytActor *actor, JytValue body, long timeout_ms);
static void jyt_dist_proxy_note_monitor(JytActor *target, unsigned long watcher_pid, unsigned long monitor_id);
static void jyt_dist_proxy_note_link(JytActor *left, JytActor *right);
static void jyt_dist_proxy_emit_info(JytActor *actor, JytJsonObject *object);

#define JYT_ACTOR_IS_POOLED(a) ((void)(a), 1)

/* Every field is paid per spawned actor: the name is interned (an id), never freed through the record; supervisor state and pthread_t are side tables. */
/* Mutex+cond (112 B of the former 192) became one 4-byte 3-state lock; a raw spinlock measured 1.23M vs os_unfair_lock's 84M acq/s at 16 producers. */
/* The mailbox is two lists. Senders push onto `inbox` with one compare-and-swap and never take the actor's lock (it is a stack, newest first, and JYT_INBOX_CLOSED once the actor has exited). The consumer, holding the lock, moves the inbox onto `head`/`tail` oldest first and runs from there. `scheduled` is set by whoever moves the actor from idle to queued and is atomic because senders set it without the lock. */
struct JytActor {
  unsigned long pid;
  /* The interned name (jyt_actor_name_text) and the reference count share one word. */
  uint32_t name_id;
  /* References: one per Actor value, one while the actor is live (the registry's), one while it is queued or
   * running, one per outbox batch addressed to it and one for a dedicated thread. The record is freed at zero. */
  _Atomic uint32_t refs;
  _Atomic(JytMessage *) inbox;
  JytMessage *head;
  JytMessage *tail;
  char *exit_reason;
  void *step;
  void *arg;
  struct JytActor *next_actor;
  _Atomic unsigned int lock;
  atomic_uchar scheduled;
  /* Written by the actor's worker at turn boundaries, read by senders: the top bit says a turn is running, the low seven bits are the mailbox backlog divided by 64 (saturating). Senders use it for backpressure (jyt_send_backpressure). It fills a padding byte, so the struct does not grow. */
  atomic_uchar backlog_level;
  unsigned char joined : 1;
  unsigned char stopping : 1;
  unsigned char exited : 1;
  /* Set once, under the lock, by jyt_actor_finish: the actor is off the registry and its payload is released. */
  unsigned char finished : 1;
  /* model gets its OWN byte, not a bitfield beside the mutable flags: it is write-once at construction and read unlocked (JYT_ACTOR_IS_POOLED), so sharing a byte with a lock-held RMW of the flags is a data race. */
  unsigned char model;
  unsigned char system_hidden;
  atomic_uchar force_stop;
};

/* A supervisor's own argument: how to start its child, the arguments each start copies, and the running state its turns share. */
typedef struct {
  const char *child_name;
  JytRecordActorStepFn record_step;
  size_t record_states;
  size_t arg_count;
  JytValue *args;
  int max_restarts;
  int restart_window_ms;
  JytValue child;
  int restarts;
  unsigned char stopping;
} JytSupervisorArgs;

/* Two park tables, not one: parking on an actor then unlocking it would self-deadlock on a shared bucket; the order is actor-lock -> actor-bucket -> lock-bucket. */
#define JYT_PARK_BUCKETS 64

typedef struct JytParkWaiter {
  const void *key;
  int signalled;
  struct JytParkWaiter *next;
} JytParkWaiter;

typedef struct {
  pthread_mutex_t mutex;
  pthread_cond_t cond;
  JytParkWaiter *waiters;
} JytParkBucket;

/* Table 0: threads blocked on an ACTOR (join, stop, thread-model receive). Table 1: threads blocked acquiring an actor's LOCK word. */
static JytParkBucket jyt_actor_park[JYT_PARK_BUCKETS];
static JytParkBucket jyt_lock_park[JYT_PARK_BUCKETS];
static pthread_once_t jyt_park_once = PTHREAD_ONCE_INIT;

static void jyt_park_init_once(void) {
  for (size_t i = 0; i < JYT_PARK_BUCKETS; i++) {
    pthread_mutex_init(&jyt_actor_park[i].mutex, NULL);
    pthread_cond_init(&jyt_actor_park[i].cond, NULL);
    jyt_actor_park[i].waiters = NULL;
    pthread_mutex_init(&jyt_lock_park[i].mutex, NULL);
    pthread_cond_init(&jyt_lock_park[i].cond, NULL);
    jyt_lock_park[i].waiters = NULL;
  }
}

static JytParkBucket *jyt_park_bucket(JytParkBucket *table, const void *key) {
  pthread_once(&jyt_park_once, jyt_park_init_once);
  /* >> 4 because these keys are 16-byte-aligned allocations; the low bits would collapse everything into one bucket. */
  uintptr_t h = ((uintptr_t)key >> 4);
  h ^= h >> 7;
  return &table[h % JYT_PARK_BUCKETS];
}

static void jyt_park_unlink(JytParkBucket *b, JytParkWaiter *w) {
  JytParkWaiter **link = &b->waiters;
  while (*link) {
    if (*link == w) { *link = w->next; return; }
    link = &(*link)->next;
  }
}

/* Wakes every thread parked on `key` in `table`; takes only the bucket mutex, so the caller may hold other locks. */
static void jyt_park_wake_all(JytParkBucket *table, const void *key) {
  JytParkBucket *b = jyt_park_bucket(table, key);
  pthread_mutex_lock(&b->mutex);
  int any = 0;
  for (JytParkWaiter *w = b->waiters; w; w = w->next) {
    if (w->key == key) { w->signalled = 1; any = 1; }
  }
  if (any) pthread_cond_broadcast(&b->cond);
  pthread_mutex_unlock(&b->mutex);
}

/* the 4-byte actor lock: 0 free, 1 held, 2 held-with-waiters */

static void jyt_actor_lock(JytActor *a) {
  unsigned int expected = 0;
  if (atomic_compare_exchange_strong_explicit(&a->lock, &expected, 1u,
                                              memory_order_acquire, memory_order_relaxed)) {
    return; /* uncontended: one CAS, the table is never touched */
  }
  for (;;) {
    /* Claim with the waiters bit set, so an unlocker knows to wake us. */
    if (atomic_exchange_explicit(&a->lock, 2u, memory_order_acquire) == 0u) return;
    /* Park only while the word still says held-with-waiters, checked UNDER the bucket mutex -- that is what closes the lost-wakeup window. */
    JytParkBucket *b = jyt_park_bucket(jyt_lock_park, &a->lock);
    pthread_mutex_lock(&b->mutex);
    if (atomic_load_explicit(&a->lock, memory_order_relaxed) != 2u) {
      pthread_mutex_unlock(&b->mutex);
      continue;
    }
    JytParkWaiter w = { .key = &a->lock, .signalled = 0, .next = b->waiters };
    b->waiters = &w;
    while (!w.signalled) pthread_cond_wait(&b->cond, &b->mutex);
    jyt_park_unlink(b, &w);
    pthread_mutex_unlock(&b->mutex);
  }
}

static void jyt_actor_unlock(JytActor *a) {
  if (atomic_exchange_explicit(&a->lock, 0u, memory_order_release) == 2u) {
    jyt_park_wake_all(jyt_lock_park, &a->lock);
  }
}

/* Separate entry point so instrumented hot paths stay instrumented and a census grepping jyt_actor_lock( still finds these. */
static void jyt_actor_lock_profiled(JytActor *a, atomic_ullong *wait_ns, atomic_ullong *acquires);

/* waiting ON an actor (join / stop / thread-model receive) */

/* Caller MUST hold a's lock; released and re-acquired per pthread_cond_wait, and the bucket is taken BEFORE the release to close the lost-wakeup window. */
JYT_RT_INTERNAL void jyt_worker_before_blocking(void);
/* Sends an actor turn has batched go out now: called before anything that may wait on another party (network, process, file and select waits), since the party may be waiting for those very messages. */
JYT_RT_INTERNAL void jyt_turn_flush_sends(void);

static void jyt_actor_park_wait(JytActor *a) {
  jyt_worker_before_blocking();
  JytParkBucket *b = jyt_park_bucket(jyt_actor_park, a);
  pthread_mutex_lock(&b->mutex);
  JytParkWaiter w = { .key = a, .signalled = 0, .next = b->waiters };
  b->waiters = &w;
  jyt_actor_unlock(a);
  while (!w.signalled) pthread_cond_wait(&b->cond, &b->mutex);
  jyt_park_unlink(b, &w);
  pthread_mutex_unlock(&b->mutex);
  jyt_actor_lock(a);
}

/* Timed park wait on an actor; returns 1 when woken or 0 on deadline expiry. Caller holds a's lock. */
static int jyt_actor_park_wait_timed(JytActor *a, unsigned long long wait_ns) {
  jyt_worker_before_blocking();
  JytParkBucket *b = jyt_park_bucket(jyt_actor_park, a);
  pthread_mutex_lock(&b->mutex);
  JytParkWaiter w = { .key = a, .signalled = 0, .next = b->waiters };
  b->waiters = &w;
  jyt_actor_unlock(a);
  struct timespec until;
  clock_gettime(CLOCK_REALTIME, &until);
  until.tv_sec += (time_t)(wait_ns / 1000000000ULL);
  until.tv_nsec += (long)(wait_ns % 1000000000ULL);
  if (until.tv_nsec >= 1000000000L) {
    until.tv_sec += until.tv_nsec / 1000000000L;
    until.tv_nsec %= 1000000000L;
  }
  int rc = 0;
  while (!w.signalled && rc == 0) {
    rc = pthread_cond_timedwait(&b->cond, &b->mutex, &until);
    if (rc == EINTR) rc = 0;
  }
  int got = w.signalled;
  jyt_park_unlink(b, &w);
  pthread_mutex_unlock(&b->mutex);
  jyt_actor_lock(a);
  return got;
}

/* Wakes everyone waiting on this actor; callers hold a's lock, matching the old pthread_cond_broadcast sites. */
static void jyt_actor_wake_all(JytActor *a) {
  jyt_park_wake_all(jyt_actor_park, a);
}

#define JYT_INBOX_CLOSED ((JytMessage *)(uintptr_t)1)

/* A pushed node's link is written just after the exchange that published it; until then it reads PENDING. A node pushed onto a closed inbox gets CLOSED as its link, which also ends any walk. */
#define JYT_INBOX_LINK_PENDING ((JytMessage *)(uintptr_t)2)

static inline void jyt_cpu_relax(void) {
#if defined(__aarch64__)
  __asm__ __volatile__("yield");
#elif defined(__x86_64__) || defined(__i386__)
  __asm__ __volatile__("pause");
#endif
}

/* The next (older) node of an inbox chain, waiting out the instant between a sender's exchange and its link store; NULL at the bottom. */
static JytMessage *jyt_inbox_next(JytMessage *node) {
  JytMessage *next;
  while ((next = __atomic_load_n(&node->next, __ATOMIC_ACQUIRE)) == JYT_INBOX_LINK_PENDING) jyt_cpu_relax();
  return next == JYT_INBOX_CLOSED ? NULL : next;
}

static void jyt_message_recycle(JytMessage *node);
static void jyt_message_release_and_recycle(JytMessage *node);

/* Sender side: one atomic exchange per chain, so concurrent senders never retry against each other. `newest`..`oldest` is a chain already linked newest first (a single message is a chain of one); its inner links are written before the exchange that publishes it, and only the oldest link, to whatever the inbox held, is written after. Returns 1 when the actor owns the chain (delivered, or taken by the actor's own close), 0 when the caller still owns it because the actor had exited; then the chain still ends at `oldest`, whose link reads CLOSED. */
static int jyt_inbox_push_chain(JytActor *a, JytMessage *newest, JytMessage *oldest) {
  if (atomic_load_explicit(&a->inbox, memory_order_acquire) == JYT_INBOX_CLOSED) {
    __atomic_store_n(&oldest->next, JYT_INBOX_CLOSED, __ATOMIC_RELAXED);
    return 0;
  }
  __atomic_store_n(&oldest->next, JYT_INBOX_LINK_PENDING, __ATOMIC_RELAXED);
  JytMessage *prev = atomic_exchange_explicit(&a->inbox, newest, memory_order_seq_cst);
  if (prev != JYT_INBOX_CLOSED) {
    __atomic_store_n(&oldest->next, prev, __ATOMIC_RELEASE);
    return 1;
  }
  /* Lost a race with the actor's exit and displaced the closed marker: put it back. Senders that pushed on top of this chain in the meantime sent to an exited actor, so their messages are dropped here, as such a send always is. */
  __atomic_store_n(&oldest->next, JYT_INBOX_CLOSED, __ATOMIC_RELEASE);
  JytMessage *top = atomic_exchange_explicit(&a->inbox, JYT_INBOX_CLOSED, memory_order_acq_rel);
  if (top == JYT_INBOX_CLOSED) return 1; /* the actor's close took this chain and releases it */
  /* The chain taken back is either this one (it is at the bottom) or, if a close took this chain and another sender then displaced the marker in turn, that sender's. Release down to this chain; if the bottom comes first, this chain went with the close and is not the caller's to release. */
  while (top && top != newest) {
    JytMessage *next = jyt_inbox_next(top);
    jyt_message_release_and_recycle(top);
    top = next;
  }
  return top == newest ? 0 : 1;
}

static int jyt_inbox_push(JytActor *a, JytMessage *node) {
  return jyt_inbox_push_chain(a, node, node);
}

static int jyt_inbox_has_mail(JytActor *a) {
  JytMessage *top = atomic_load_explicit(&a->inbox, memory_order_seq_cst);
  return top != NULL && top != JYT_INBOX_CLOSED;
}

/* Appends a newest-first chain to head/tail in arrival order; returns how many messages it appended. */
static size_t jyt_inbox_append_reversed(JytActor *a, JytMessage *top) {
  JytMessage *oldest_first = NULL;
  JytMessage *newest = top;
  size_t count = 0;
  while (top) {
    JytMessage *next = jyt_inbox_next(top);
    top->next = oldest_first;
    oldest_first = top;
    count += top->batch_count ? (size_t)(top->batch_count - top->batch_head) : 1u;
    top = next;
  }
  if (!oldest_first) return 0;
  if (a->tail) a->tail->next = oldest_first;
  else a->head = oldest_first;
  a->tail = newest;
  return count;
}

/* Consumer side, under the actor lock (only a lock holder closes the inbox, so it cannot close underneath this). */
static size_t jyt_inbox_drain_locked(JytActor *a) {
  if (!jyt_inbox_has_mail(a)) return 0;
  return jyt_inbox_append_reversed(a, atomic_exchange_explicit(&a->inbox, NULL, memory_order_acq_rel));
}

/* Refuses all further mail. Caller holds the lock, or the actor is joined and has no other consumer. Mail already pushed joins head/tail and is released with the actor's payload. */
static void jyt_inbox_close(JytActor *a) {
  JytMessage *top = atomic_exchange_explicit(&a->inbox, JYT_INBOX_CLOSED, memory_order_acq_rel);
  if (top != JYT_INBOX_CLOSED) jyt_inbox_append_reversed(a, top);
}

typedef struct JytActorLink {
  unsigned long left_pid;
  unsigned long right_pid;
  struct JytActorLink *next;
} JytActorLink;

typedef struct JytMonitorEntry {
  unsigned long id;
  unsigned long target_pid;
  unsigned long watcher_pid;
  char *target_name;
  char *event;
  char *reason;
  int delivered;
  struct JytMonitorEntry *next;
} JytMonitorEntry;


/* The live-actor registry, keyed by pid. Sharded by pid so spawns and joins on different workers rarely meet on one mutex, and hashed within a shard so finding or removing one actor costs O(1) instead of a scan of every actor ever spawned (a join of 100,000 actors measured 9 seconds with the old single list). Chains reuse JytActor.next_actor, so an actor pays only its bucket slot here. */
#define JYT_REGISTRY_SHARDS 64u
typedef struct {
  pthread_mutex_t mutex;
  JytActor **buckets;
  size_t bucket_count; /* zero or a power of two */
  size_t count;
} JytRegistryShard;
static JytRegistryShard jyt_registry_shards[JYT_REGISTRY_SHARDS];
static pthread_once_t jyt_registry_once = PTHREAD_ONCE_INIT;
static atomic_ulong jyt_next_actor_pid = 1;
JYT_RT_INTERNAL void jyt_actor_unref(JytActor *actor);
static void jyt_actor_finish(JytActor *actor);
static void jyt_supervisor_spec_release(void *arg);
static void jyt_supervisor_state_forget(unsigned long pid);

static pthread_mutex_t jyt_link_monitor_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytActorLink *jyt_actor_links = NULL;
static JytMonitorEntry *jyt_monitor_entries = NULL;
static unsigned long jyt_next_monitor_id = 1;


static void jyt_profiled_mutex_lock(pthread_mutex_t *mutex, atomic_ullong *wait_ns, atomic_ullong *acquires) {
  if (!jyt_worker_pool.profile_enabled) {
    pthread_mutex_lock(mutex);
    return;
  }
  unsigned long long started_ns = jyt_now_ns();
  pthread_mutex_lock(mutex);
  atomic_fetch_add_explicit(wait_ns, jyt_now_ns() - started_ns, memory_order_relaxed);
  atomic_fetch_add_explicit(acquires, 1, memory_order_relaxed);
}

/* Actor-lock twin of jyt_profiled_mutex_lock; keep this name greppable -- a primitive-only census found 15 of 21 lock sites (docs/agents/PLAN-ACTOR-DIET.md) */
static void jyt_actor_lock_profiled(JytActor *a, atomic_ullong *wait_ns, atomic_ullong *acquires) {
  if (!jyt_worker_pool.profile_enabled) {
    jyt_actor_lock(a);
    return;
  }
  unsigned long long started_ns = jyt_now_ns();
  jyt_actor_lock(a);
  atomic_fetch_add_explicit(wait_ns, jyt_now_ns() - started_ns, memory_order_relaxed);
  atomic_fetch_add_explicit(acquires, 1, memory_order_relaxed);
}


/* Message nodes are cached per thread: a sender allocates from its own cache and the worker that consumes the message returns the node to ITS cache, so the per-message path never takes a shared lock. Each cache is bounded and is flushed when its thread ends. */
#define JYT_MESSAGE_CACHE_LIMIT 256u
#define JYT_MSG_BATCH_CACHE_LIMIT 16u
/* Nodes freed on one thread are usually allocated on another (a worker consumes what the main program or another worker sent). A full per-thread cache hands half of itself to this shared stack in one compare-and-swap, and an empty one takes the whole stack in one exchange, so cross-thread traffic recycles nodes too. Taking everything at once (never one node) is what keeps the stack free of the ABA problem. */
static _Atomic(JytMessage *) jyt_message_spill = NULL;
static _Atomic(JytMsgBatch *) jyt_msg_batch_spill = NULL;
static JytMessage *jyt_message_cache_take_spill(unsigned int *count_out);
typedef struct {
  JytMessage *head;
  unsigned int count;
  JytMsgBatch *batch_head;
  unsigned int batch_count;
} JytMessageCache;
/* The pthread key owns the cache. TLS is only a borrowed fast-path alias:
 * some platforms retire C TLS before running pthread key destructors. */
static _Thread_local JytMessageCache *jyt_message_cache = NULL;
static pthread_key_t jyt_message_cache_key;
static pthread_once_t jyt_message_cache_once = PTHREAD_ONCE_INIT;
static atomic_bool jyt_message_cache_key_ready = false;

static void jyt_message_cache_free_list(JytMessage *node) {
  while (node) {
    JytMessage *next = node->next;
    free(node);
    node = next;
  }
}

static void jyt_msg_batch_free_list(JytMsgBatch *batch) {
  while (batch) {
    JytMsgBatch *next = (JytMsgBatch *)batch->hdr.next;
    free(batch);
    batch = next;
  }
}

static void jyt_message_cache_destructor(void *value) {
  JytMessageCache *cache = (JytMessageCache *)value;
  if (!cache) return;
  if (jyt_message_cache == cache) jyt_message_cache = NULL;
  jyt_message_cache_free_list(cache->head);
  jyt_msg_batch_free_list(cache->batch_head);
  free(cache);
}

static void jyt_message_cache_key_init(void) {
  if (pthread_key_create(&jyt_message_cache_key, jyt_message_cache_destructor) != 0) {
    fprintf(stderr, "hey: cannot create message cache owner key\n");
    abort();
  }
  atomic_store_explicit(&jyt_message_cache_key_ready, true, memory_order_release);
}

static JytMessageCache *jyt_message_cache_find(void) {
  if (jyt_message_cache) return jyt_message_cache;
  if (atomic_load_explicit(&jyt_message_cache_key_ready, memory_order_acquire))
    jyt_message_cache = (JytMessageCache *)pthread_getspecific(jyt_message_cache_key);
  return jyt_message_cache;
}

static JytMessageCache *jyt_message_cache_ensure(void) {
  JytMessageCache *cache = jyt_message_cache_find();
  if (cache) return cache;
  if (pthread_once(&jyt_message_cache_once, jyt_message_cache_key_init) != 0) abort();
  cache = (JytMessageCache *)jyt_xmalloc(sizeof(JytMessageCache));
  cache->head = NULL;
  cache->count = 0;
  cache->batch_head = NULL;
  cache->batch_count = 0;
  if (pthread_setspecific(jyt_message_cache_key, cache) != 0) {
    free(cache);
    fprintf(stderr, "hey: cannot register message cache owner\n");
    abort();
  }
  jyt_message_cache = cache;
  return cache;
}

JYT_RT_INTERNAL void jyt_message_cache_flush(void) {
  JytMessageCache *cache = jyt_message_cache_find();
  if (!cache) return;
  /* Detach before freeing: a failed detach must never leave a stale owner. */
  if (pthread_setspecific(jyt_message_cache_key, NULL) != 0) {
    fprintf(stderr, "hey: cannot detach message cache owner\n");
    abort();
  }
  jyt_message_cache_destructor(cache);
}

/* Process exit only: the workers have ended. */
JYT_RT_INTERNAL void jyt_message_spill_flush(void) {
  jyt_message_cache_free_list(atomic_exchange_explicit(&jyt_message_spill, NULL, memory_order_acquire));
  jyt_msg_batch_free_list(atomic_exchange_explicit(&jyt_msg_batch_spill, NULL, memory_order_acquire));
}

/* Exact running peak needs a shared compare-and-swap per message, so it is kept only under JYT_ALLOC_STATS; message_outstanding itself is derived from the per-thread counters. */
static void jyt_message_note_peak(void) {
  if (!jyt_alloc_stats_enabled) return;
  unsigned long long cur = atomic_fetch_add_explicit(&jyt_alloc_stats.message_outstanding, 1, memory_order_relaxed) + 1;
  unsigned long long peak = atomic_load_explicit(&jyt_alloc_stats.message_peak_outstanding, memory_order_relaxed);
  while (cur > peak &&
         !atomic_compare_exchange_weak_explicit(&jyt_alloc_stats.message_peak_outstanding, &peak, cur,
                                                memory_order_relaxed, memory_order_relaxed)) {
  }
}

static JytMessage *jyt_message_cache_take_spill(unsigned int *count_out) {
  JytMessage *chain = atomic_exchange_explicit(&jyt_message_spill, NULL, memory_order_acquire);
  unsigned int count = 0;
  for (JytMessage *m = chain; m; m = m->next) count++;
  *count_out = count;
  return chain;
}

static void jyt_message_spill_push(JytMessage *head, JytMessage *tail) {
  JytMessage *old = atomic_load_explicit(&jyt_message_spill, memory_order_relaxed);
  do {
    tail->next = old;
  } while (!atomic_compare_exchange_weak_explicit(&jyt_message_spill, &old, head, memory_order_release, memory_order_relaxed));
}

static JytMessage *jyt_message_alloc(void) {
  JytMessageCache *cache = jyt_message_cache;
  if ((!cache || !cache->head) && atomic_load_explicit(&jyt_message_spill, memory_order_relaxed)) {
    if (!cache) cache = jyt_message_cache_ensure();
    if (!cache->head) {
      unsigned int count = 0;
      cache->head = jyt_message_cache_take_spill(&count);
      cache->count = count;
    }
  }
  JytMessage *node = cache ? cache->head : NULL;
  JytAllocShard *shard = jyt_alloc_shard_local();
  if (node) {
    cache->head = node->next;
    cache->count--;
    if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.message_reuses, 1, memory_order_relaxed);
    jyt_alloc_shard_bump(shard, JYT_SHARD_MESSAGE_REUSES, 1);
  } else {
    node = (JytMessage *)jyt_xmalloc(sizeof(JytMessage));
    if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.message_allocations, 1, memory_order_relaxed);
    jyt_alloc_shard_bump(shard, JYT_SHARD_MESSAGE_ALLOCS, 1);
  }
  node->next = NULL;
  node->backlog = 0;
  node->batch_count = 0;
  node->batch_head = 0;
  jyt_message_note_peak();
  return node;
}

static JytMsgBatch *jyt_msg_batch_take_spill(unsigned int *count_out) {
  JytMsgBatch *chain = atomic_exchange_explicit(&jyt_msg_batch_spill, NULL, memory_order_acquire);
  unsigned int count = 0;
  for (JytMsgBatch *b = chain; b; b = (JytMsgBatch *)b->hdr.next) count++;
  *count_out = count;
  return chain;
}

static void jyt_msg_batch_spill_push(JytMsgBatch *head, JytMsgBatch *tail) {
  JytMsgBatch *old = atomic_load_explicit(&jyt_msg_batch_spill, memory_order_relaxed);
  do {
    tail->hdr.next = &old->hdr;
  } while (!atomic_compare_exchange_weak_explicit(&jyt_msg_batch_spill, &old, head, memory_order_release, memory_order_relaxed));
}

static JytMsgBatch *jyt_msg_batch_alloc(void) {
  JytMessageCache *cache = jyt_message_cache;
  if ((!cache || !cache->batch_head) && atomic_load_explicit(&jyt_msg_batch_spill, memory_order_relaxed)) {
    if (!cache) cache = jyt_message_cache_ensure();
    if (!cache->batch_head) {
      unsigned int count = 0;
      cache->batch_head = jyt_msg_batch_take_spill(&count);
      cache->batch_count = count;
    }
  }
  JytMsgBatch *batch = cache ? cache->batch_head : NULL;
  JytAllocShard *shard = jyt_alloc_shard_local();
  if (batch) {
    cache->batch_head = (JytMsgBatch *)batch->hdr.next;
    cache->batch_count--;
    if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.message_reuses, 1, memory_order_relaxed);
    jyt_alloc_shard_bump(shard, JYT_SHARD_MESSAGE_REUSES, 1);
  } else {
    batch = (JytMsgBatch *)jyt_xmalloc(sizeof(JytMsgBatch));
    if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.message_allocations, 1, memory_order_relaxed);
    jyt_alloc_shard_bump(shard, JYT_SHARD_MESSAGE_ALLOCS, 1);
  }
  batch->hdr.value = jyt_nil();
  batch->hdr.next = NULL;
  batch->hdr.backlog = 0;
  batch->hdr.batch_count = 0;
  batch->hdr.batch_head = 0;
  jyt_message_note_peak();
  return batch;
}

static void jyt_msg_batch_recycle(JytMsgBatch *batch) {
  if (!batch) return;
  batch->hdr.batch_count = 0;
  batch->hdr.batch_head = 0;
  if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.message_returns, 1, memory_order_relaxed);
  jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_MESSAGE_RETURNS, 1);
  if (jyt_alloc_stats_enabled) atomic_fetch_sub_explicit(&jyt_alloc_stats.message_outstanding, 1, memory_order_relaxed);
  JytMessageCache *cache = jyt_message_cache_ensure();
  if (cache->batch_count >= JYT_MSG_BATCH_CACHE_LIMIT) {
    JytMsgBatch *keep_tail = cache->batch_head;
    for (unsigned int i = 1; i < JYT_MSG_BATCH_CACHE_LIMIT / 2; i++) keep_tail = (JytMsgBatch *)keep_tail->hdr.next;
    JytMsgBatch *spill_head = (JytMsgBatch *)keep_tail->hdr.next;
    keep_tail->hdr.next = NULL;
    JytMsgBatch *spill_tail = spill_head;
    while (spill_tail->hdr.next) spill_tail = (JytMsgBatch *)spill_tail->hdr.next;
    jyt_msg_batch_spill_push(spill_head, spill_tail);
    cache->batch_count = JYT_MSG_BATCH_CACHE_LIMIT / 2;
  }
  batch->hdr.next = &cache->batch_head->hdr;
  cache->batch_head = batch;
  cache->batch_count++;
}

static inline int jyt_inline_msg_can_pack(JytValue v) {
  switch (v.kind) {
    case JYT_NIL:
    case JYT_BOOL:
    case JYT_INT:
    case JYT_FLOAT:
    case JYT_ACTOR:
    case JYT_ARRAY:
    case JYT_JSON:
    case JYT_CALLABLE:
    case JYT_BIGINT:
    case JYT_SECRET:
    case JYT_TENSOR:
    case JYT_NATIVE_HANDLE:
      return 1;
    case JYT_STRING:
      return jyt_string_value_length(&v) <= 13u;
    default:
      return 0;
  }
}

static inline void jyt_inline_msg_pack(JytInlineMsg *dst, JytValue v) {
  dst->w.kind = (uint8_t)v.kind;
  dst->w.flags = 0u;
  dst->w.len = 0u;
  dst->w.pad = 0u;
  dst->w.extra = 0u;
  switch (v.kind) {
    case JYT_NIL:
      dst->w.word = 0u;
      break;
    case JYT_BOOL:
      dst->w.word = v.as.bool_value ? 1u : 0u;
      break;
    case JYT_INT:
      dst->w.word = (uint64_t)v.as.int_value;
      break;
    case JYT_FLOAT: {
      uint64_t bits = 0u;
      memcpy(&bits, &v.as.float_value, sizeof(bits));
      dst->w.word = bits;
      break;
    }
    case JYT_ACTOR:
      dst->w.word = (uint64_t)(uintptr_t)v.as.actor_value;
      break;
    case JYT_ARRAY:
      dst->w.word = (uint64_t)(uintptr_t)v.as.array_value;
      break;
    case JYT_JSON:
      dst->w.word = (uint64_t)(uintptr_t)v.as.json_value;
      break;
    case JYT_CALLABLE:
      dst->w.word = (uint64_t)(uintptr_t)v.as.callable_value;
      break;
    case JYT_BIGINT:
      dst->w.word = (uint64_t)(uintptr_t)v.as.bigint_value;
      break;
    case JYT_SECRET:
      dst->w.word = (uint64_t)(uintptr_t)v.as.secret_value;
      break;
    case JYT_TENSOR:
      dst->w.word = (uint64_t)(uintptr_t)v.as.tensor_value;
      break;
    case JYT_NATIVE_HANDLE:
      dst->w.word = (uint64_t)(uintptr_t)v.as.native_handle_value;
      break;
    case JYT_STRING: {
      size_t n = jyt_string_value_length(&v);
      dst->s.flags = 1u;
      dst->s.len = (uint8_t)n;
      if (n > 0u) memcpy(dst->s.inline_str, jyt_string_value_data(&v), n);
      jyt_value_str_release(&v);
      break;
    }
    default:
      dst->w.word = 0u;
      break;
  }
}

static inline JytValue jyt_inline_msg_unpack(const JytInlineMsg *src) {
  JytValue out;
  out.kind = (JytKind)src->w.kind;
  out.box_refs = 0u;
  switch (out.kind) {
    case JYT_NIL:
      out.as.int_value = 0;
      return out;
    case JYT_BOOL:
      out.as.bool_value = src->w.word != 0u ? 1 : 0;
      return out;
    case JYT_INT:
      out.as.int_value = (long)src->w.word;
      return out;
    case JYT_FLOAT:
      memcpy(&out.as.float_value, &src->w.word, sizeof(out.as.float_value));
      return out;
    case JYT_ACTOR:
      out.as.actor_value = (JytActor *)(uintptr_t)src->w.word;
      return out;
    case JYT_ARRAY:
      out.as.array_value = (JytJsonArray *)(uintptr_t)src->w.word;
      return out;
    case JYT_JSON:
      out.as.json_value = (JytJsonObject *)(uintptr_t)src->w.word;
      return out;
    case JYT_CALLABLE:
      out.as.callable_value = (JytCallable *)(uintptr_t)src->w.word;
      return out;
    case JYT_BIGINT:
      out.as.bigint_value = (JytBigInt *)(uintptr_t)src->w.word;
      return out;
    case JYT_SECRET:
      out.as.secret_value = (JytSecret *)(uintptr_t)src->w.word;
      return out;
    case JYT_TENSOR:
      out.as.tensor_value = (JytTensor *)(uintptr_t)src->w.word;
      return out;
    case JYT_NATIVE_HANDLE:
      out.as.native_handle_value = (JytNativeHandleBox *)(uintptr_t)src->w.word;
      return out;
    case JYT_STRING:
      return jyt_string_from_range(src->s.inline_str, src->s.len);
    default:
      return jyt_nil();
  }
}

static void jyt_message_recycle(JytMessage *node) {
  if (!node) return;
  if (node->batch_count > 0u) {
    jyt_msg_batch_recycle((JytMsgBatch *)node);
    return;
  }
  if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.message_returns, 1, memory_order_relaxed);
  jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_MESSAGE_RETURNS, 1);
  if (jyt_alloc_stats_enabled) atomic_fetch_sub_explicit(&jyt_alloc_stats.message_outstanding, 1, memory_order_relaxed);
  JytMessageCache *cache = jyt_message_cache_ensure();
  if (cache->count >= JYT_MESSAGE_CACHE_LIMIT) {
    /* Spill the older half for other threads; keep the rest warm here. */
    JytMessage *keep_tail = cache->head;
    for (unsigned int i = 1; i < JYT_MESSAGE_CACHE_LIMIT / 2; i++) keep_tail = keep_tail->next;
    JytMessage *spill_head = keep_tail->next;
    keep_tail->next = NULL;
    JytMessage *spill_tail = spill_head;
    while (spill_tail->next) spill_tail = spill_tail->next;
    jyt_message_spill_push(spill_head, spill_tail);
    cache->count = JYT_MESSAGE_CACHE_LIMIT / 2;
  }
  node->next = cache->head;
  cache->head = node;
  cache->count++;
}

static void jyt_message_release_and_recycle(JytMessage *node) {
  if (!node) return;
  if (node->batch_count > 0u) {
    JytMsgBatch *batch = (JytMsgBatch *)node;
    for (unsigned short i = node->batch_head; i < node->batch_count; i++) {
      uint8_t k = batch->slots[i].w.kind;
      if (k != JYT_INT && k != JYT_FLOAT && k != JYT_BOOL && k != JYT_NIL &&
          !(k == JYT_STRING && batch->slots[i].s.flags == 1u)) {
        jyt_value_release(jyt_inline_msg_unpack(&batch->slots[i]));
      }
    }
    jyt_msg_batch_recycle(batch);
    return;
  }
  jyt_value_release(node->value);
  jyt_message_recycle(node);
}

/* A turn's handled messages, `head`..`tail` linked through next, returned in one go: one round of bookkeeping per turn instead of per message, and when the cache is full the whole chain goes to the shared stack in one compare-and-swap. */
__attribute__((noinline)) static void jyt_message_recycle_chain(JytMessage *head, JytMessage *tail, unsigned int count) {
  if (!head) return;
  if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.message_returns, count, memory_order_relaxed);
  jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_MESSAGE_RETURNS, count);
  if (jyt_alloc_stats_enabled) atomic_fetch_sub_explicit(&jyt_alloc_stats.message_outstanding, count, memory_order_relaxed);
  JytMessageCache *cache = jyt_message_cache_find();
  if ((cache && cache->count > JYT_MESSAGE_CACHE_LIMIT) ||
      count > JYT_MESSAGE_CACHE_LIMIT - (cache ? cache->count : 0)) {
    jyt_message_spill_push(head, tail);
    return;
  }
  if (!cache) cache = jyt_message_cache_ensure();
  tail->next = cache->head;
  cache->head = head;
  cache->count += count;
}

static void jyt_registry_init_once(void) {
  for (size_t i = 0; i < JYT_REGISTRY_SHARDS; i++) {
    pthread_mutex_init(&jyt_registry_shards[i].mutex, NULL);
    jyt_registry_shards[i].buckets = NULL;
    jyt_registry_shards[i].bucket_count = 0;
    jyt_registry_shards[i].count = 0;
  }
}

static JytRegistryShard *jyt_registry_shard_lock(unsigned long pid) {
  pthread_once(&jyt_registry_once, jyt_registry_init_once);
  JytRegistryShard *shard = &jyt_registry_shards[pid % JYT_REGISTRY_SHARDS];
  jyt_profiled_mutex_lock(&shard->mutex, &jyt_scheduler_profile.registry_lock_wait_ns, &jyt_scheduler_profile.registry_lock_acquires);
  return shard;
}

static size_t jyt_registry_bucket(const JytRegistryShard *shard, unsigned long pid) {
  return (size_t)(pid / JYT_REGISTRY_SHARDS) & (shard->bucket_count - 1);
}

static void jyt_registry_grow_locked(JytRegistryShard *shard) {
  size_t next_count = shard->bucket_count ? shard->bucket_count * 2 : 16;
  JytActor **next = (JytActor **)calloc(next_count, sizeof(JytActor *));
  if (!next) { fprintf(stderr, "hey: out of memory growing the actor registry\n"); abort(); }
  JytActor **old = shard->buckets;
  size_t old_count = shard->bucket_count;
  shard->buckets = next;
  shard->bucket_count = next_count;
  for (size_t i = 0; i < old_count; i++) {
    JytActor *actor = old[i];
    while (actor) {
      JytActor *following = actor->next_actor;
      size_t b = jyt_registry_bucket(shard, actor->pid);
      actor->next_actor = shard->buckets[b];
      shard->buckets[b] = actor;
      actor = following;
    }
  }
  free(old);
}

static void jyt_actor_registry_add(JytActor *actor) {
  JytRegistryShard *shard = jyt_registry_shard_lock(actor->pid);
  /* Up to two actors per bucket: chains stay short and the table costs 4 to 8 bytes per actor. */
  if (shard->count + 1 > 2 * shard->bucket_count) jyt_registry_grow_locked(shard);
  size_t b = jyt_registry_bucket(shard, actor->pid);
  actor->next_actor = shard->buckets[b];
  shard->buckets[b] = actor;
  shard->count++;
  pthread_mutex_unlock(&shard->mutex);
}

static void jyt_actor_registry_remove(JytActor *actor) {
  JytRegistryShard *shard = jyt_registry_shard_lock(actor->pid);
  if (shard->bucket_count) {
    JytActor **cursor = &shard->buckets[jyt_registry_bucket(shard, actor->pid)];
    while (*cursor) {
      if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.registry_nodes_scanned, 1, memory_order_relaxed);
      if (*cursor == actor) {
        *cursor = actor->next_actor;
        shard->count--;
        actor->next_actor = NULL;
        break;
      }
      cursor = &(*cursor)->next_actor;
    }
  }
  pthread_mutex_unlock(&shard->mutex);
}

/* A live actor by pid, with a reference the caller drops (jyt_actor_unref); NULL once it has finished. */
static JytActor *jyt_actor_registry_find(unsigned long pid) {
  JytRegistryShard *shard = jyt_registry_shard_lock(pid);
  JytActor *found = NULL;
  if (shard->bucket_count) {
    for (JytActor *actor = shard->buckets[jyt_registry_bucket(shard, pid)]; actor; actor = actor->next_actor) {
      if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.registry_nodes_scanned, 1, memory_order_relaxed);
      if (actor->pid == pid) { found = actor; atomic_fetch_add_explicit(&actor->refs, 1, memory_order_relaxed); break; }
    }
  }
  pthread_mutex_unlock(&shard->mutex);
  return found;
}

static int jyt_actor_pid_compare_desc(const void *left, const void *right) {
  unsigned long a = (*(JytActor *const *)left)->pid;
  unsigned long b = (*(JytActor *const *)right)->pid;
  return a < b ? 1 : (a > b ? -1 : 0);
}

/* Every registered actor, newest first (the order the single list used to give), each with a reference; the caller drops them and frees the array. */
static JytActor **jyt_actor_registry_snapshot(size_t *count_out) {
  pthread_once(&jyt_registry_once, jyt_registry_init_once);
  size_t capacity = 64, count = 0;
  JytActor **items = (JytActor **)jyt_xmalloc(sizeof(JytActor *) * capacity);
  for (size_t s = 0; s < JYT_REGISTRY_SHARDS; s++) {
    JytRegistryShard *shard = &jyt_registry_shards[s];
    pthread_mutex_lock(&shard->mutex);
    for (size_t b = 0; b < shard->bucket_count; b++) {
      for (JytActor *actor = shard->buckets[b]; actor; actor = actor->next_actor) {
        if (count == capacity) {
          capacity *= 2;
          JytActor **grown = (JytActor **)realloc(items, sizeof(JytActor *) * capacity);
          if (!grown) { fprintf(stderr, "hey: out of memory listing actors\n"); abort(); }
          items = grown;
        }
        atomic_fetch_add_explicit(&actor->refs, 1, memory_order_relaxed);
        items[count++] = actor;
      }
    }
    pthread_mutex_unlock(&shard->mutex);
  }
  qsort(items, count, sizeof(JytActor *), jyt_actor_pid_compare_desc);
  *count_out = count;
  return items;
}

JYT_RT_INTERNAL void jyt_actor_registry_shutdown(void) {
  pthread_once(&jyt_registry_once, jyt_registry_init_once);
  for (size_t s = 0; s < JYT_REGISTRY_SHARDS; s++) {
    JytRegistryShard *shard = &jyt_registry_shards[s];
    pthread_mutex_lock(&shard->mutex);
    free(shard->buckets);
    shard->buckets = NULL;
    shard->bucket_count = 0;
    shard->count = 0;
    pthread_mutex_unlock(&shard->mutex);
  }
}

static void jyt_actor_set_exit_reason_locked(JytActor *actor, const char *reason) {
  free(actor->exit_reason);
  actor->exit_reason = jyt_strdup(reason ? reason : "exited");
}

static JytValue jyt_monitor_event_value(JytMonitorEntry *entry) {
  JytJsonObject *object = jyt_json_object_new();
  jyt_json_object_set_take(object, "monitor_id", jyt_int((long)entry->id));
  jyt_json_object_set_take(object, "target_pid", jyt_int((long)entry->target_pid));
  jyt_json_object_set_take(object, "target_name", jyt_string(entry->target_name));
  jyt_json_object_set_take(object, "event", jyt_string(entry->event));
  jyt_json_object_set_take(object, "reason", jyt_string(entry->reason));
  return jyt_json_value_take(object);
}

static void jyt_supervisor_notice_child_exit(unsigned long child_pid);
static void jyt_monitor_notify_exit(unsigned long pid, const char *reason) {
  jyt_supervisor_notice_child_exit(pid);
  typedef struct PendingMonitorEvent {
    unsigned long watcher_pid;
    JytValue event;
    struct PendingMonitorEvent *next;
  } PendingMonitorEvent;
  PendingMonitorEvent *pending = NULL;

  pthread_mutex_lock(&jyt_link_monitor_mutex);
  for (JytMonitorEntry *entry = jyt_monitor_entries; entry; entry = entry->next) {
    if (entry->target_pid == pid) {
      free(entry->event);
      free(entry->reason);
      entry->event = jyt_strdup("exit");
      entry->reason = jyt_strdup(reason ? reason : "exited");
      if (entry->watcher_pid && !entry->delivered) {
        PendingMonitorEvent *node = (PendingMonitorEvent *)jyt_xmalloc(sizeof(PendingMonitorEvent));
        node->watcher_pid = entry->watcher_pid;
        node->event = jyt_monitor_event_value(entry);
        node->next = pending;
        pending = node;
        entry->delivered = 1;
      }
    }
  }
  pthread_mutex_unlock(&jyt_link_monitor_mutex);

  while (pending) {
    PendingMonitorEvent *next = pending->next;
    jyt_actor_enqueue_by_pid(pending->watcher_pid, pending->event);
    jyt_value_release(pending->event);
    free(pending);
    pending = next;
  }
}

JYT_RT_INTERNAL int jyt_actor_enqueue_by_pid(unsigned long pid, JytValue message) {
  JytActor *actor = jyt_actor_registry_find(pid);
  if (!actor) return 0;
  jyt_actor_enqueue(actor, message);
  jyt_actor_unref(actor);
  return 1;
}

JYT_RT_INTERNAL int jyt_actor_enqueue_by_pid_take(unsigned long pid, JytValue message) {
  JytActor *actor = jyt_actor_registry_find(pid);
  if (!actor) {
    jyt_value_release(message);
    return 0;
  }
  jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_SEND_MOVES, 1);
  jyt_actor_enqueue_take(actor, message);
  jyt_actor_unref(actor);
  return 1;
}

static void jyt_actor_request_stop_by_pid(unsigned long pid, const char *reason) {
  JytActor *actor = jyt_actor_registry_find(pid);
  if (!actor) return;
  jyt_actor_lock(actor);
  if (!actor->joined && !actor->exited) {
    actor->stopping = 1;
    if (!actor->exit_reason || !*actor->exit_reason) jyt_actor_set_exit_reason_locked(actor, reason ? reason : "linked_exit");
    jyt_actor_unlock(actor);
    jyt_actor_enqueue(actor, jyt_stop_value());
  } else {
    jyt_actor_unlock(actor);
  }
  jyt_actor_unref(actor);
}

JYT_RT_INTERNAL void jyt_link_propagate_exit(unsigned long pid, const char *reason) {
  unsigned long targets[256];
  size_t count = 0;
  pthread_mutex_lock(&jyt_link_monitor_mutex);
  JytActorLink **cursor = &jyt_actor_links;
  while (*cursor) {
    JytActorLink *link = *cursor;
    if (link->left_pid == pid || link->right_pid == pid) {
      unsigned long other = link->left_pid == pid ? link->right_pid : link->left_pid;
      if (count < sizeof(targets) / sizeof(targets[0])) targets[count++] = other;
      *cursor = link->next;
      free(link);
    } else {
      cursor = &link->next;
    }
  }
  pthread_mutex_unlock(&jyt_link_monitor_mutex);
  for (size_t i = 0; i < count; i++) jyt_actor_request_stop_by_pid(targets[i], reason && strcmp(reason, "stopped") == 0 ? "linked_stop" : "linked_exit");
}

static JytJsonArray *jyt_actor_linked_pids_array(unsigned long pid) {
  JytJsonArray *array = jyt_json_array_new();
  pthread_mutex_lock(&jyt_link_monitor_mutex);
  for (JytActorLink *link = jyt_actor_links; link; link = link->next) {
    if (link->left_pid == pid) jyt_json_array_append_take(array, jyt_int((long)link->right_pid));
    else if (link->right_pid == pid) jyt_json_array_append_take(array, jyt_int((long)link->left_pid));
  }
  pthread_mutex_unlock(&jyt_link_monitor_mutex);
  return array;
}

static void jyt_actor_links_remove_pid(unsigned long pid) {
  pthread_mutex_lock(&jyt_link_monitor_mutex);
  JytActorLink **cursor = &jyt_actor_links;
  while (*cursor) {
    JytActorLink *link = *cursor;
    if (link->left_pid == pid || link->right_pid == pid) {
      *cursor = link->next;
      free(link);
    } else {
      cursor = &link->next;
    }
  }
  pthread_mutex_unlock(&jyt_link_monitor_mutex);
}

/* Supervisor state side table keyed by pid (pids are never reused); its mutex is a LEAF -- never take an actor or registry mutex while holding it.
 * Two hash indexes over the same entries: by the supervisor's pid (actor_info, listings) and by its current child's pid (the exit notice that
 * every actor exit makes). An entry lives while its supervisor's record does: it goes when the record is freed, when no handle can ask. */
typedef struct JytSupervisorState {
  unsigned long pid;
  char *child_name;
  char *last_event;
  char *last_reason;
  unsigned long child_pid;
  int restarts;
  int max_restarts;
  int restart_window_ms;
  int window_restarts;
  unsigned long long window_started_ns;
  struct JytSupervisorState *next_by_pid;
  struct JytSupervisorState *next_by_child;
} JytSupervisorState;

static pthread_mutex_t jyt_supervisor_states_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytSupervisorState **jyt_supervisor_by_pid = NULL;
static JytSupervisorState **jyt_supervisor_by_child = NULL;
static size_t jyt_supervisor_buckets = 0;
/* Read without the mutex by the exit notice, so a program with no supervisor pays nothing per actor exit. */
static _Atomic size_t jyt_supervisor_state_count = 0;

static JytSupervisorState *jyt_supervisor_state_find_locked(unsigned long pid) {
  if (!jyt_supervisor_buckets) return NULL;
  for (JytSupervisorState *state = jyt_supervisor_by_pid[pid & (jyt_supervisor_buckets - 1)]; state; state = state->next_by_pid) {
    if (state->pid == pid) return state;
  }
  return NULL;
}

static JytSupervisorState *jyt_supervisor_state_find_by_child_locked(unsigned long child_pid) {
  if (!jyt_supervisor_buckets) return NULL;
  for (JytSupervisorState *state = jyt_supervisor_by_child[child_pid & (jyt_supervisor_buckets - 1)]; state; state = state->next_by_child) {
    if (state->child_pid == child_pid) return state;
  }
  return NULL;
}

static void jyt_supervisor_child_index_unlink_locked(JytSupervisorState *state) {
  if (!state->child_pid) return;
  JytSupervisorState **cursor = &jyt_supervisor_by_child[state->child_pid & (jyt_supervisor_buckets - 1)];
  while (*cursor && *cursor != state) cursor = &(*cursor)->next_by_child;
  if (*cursor) *cursor = state->next_by_child;
  state->next_by_child = NULL;
}

static void jyt_supervisor_set_child_locked(JytSupervisorState *state, unsigned long child_pid) {
  jyt_supervisor_child_index_unlink_locked(state);
  state->child_pid = child_pid;
  if (!child_pid) return;
  size_t bucket = child_pid & (jyt_supervisor_buckets - 1);
  state->next_by_child = jyt_supervisor_by_child[bucket];
  jyt_supervisor_by_child[bucket] = state;
}

/* Doubles both indexes when the entries outnumber the buckets, so lookups stay a short chain at any count. */
static void jyt_supervisor_states_grow_locked(void) {
  size_t buckets = jyt_supervisor_buckets ? jyt_supervisor_buckets * 2 : 64;
  JytSupervisorState **by_pid = (JytSupervisorState **)calloc(buckets, sizeof(JytSupervisorState *));
  JytSupervisorState **by_child = (JytSupervisorState **)calloc(buckets, sizeof(JytSupervisorState *));
  if (!by_pid || !by_child) abort();
  for (size_t i = 0; i < jyt_supervisor_buckets; i++) {
    JytSupervisorState *state = jyt_supervisor_by_pid[i];
    while (state) {
      JytSupervisorState *next = state->next_by_pid;
      state->next_by_pid = by_pid[state->pid & (buckets - 1)];
      by_pid[state->pid & (buckets - 1)] = state;
      if (state->child_pid) {
        state->next_by_child = by_child[state->child_pid & (buckets - 1)];
        by_child[state->child_pid & (buckets - 1)] = state;
      }
      state = next;
    }
  }
  free(jyt_supervisor_by_pid);
  free(jyt_supervisor_by_child);
  jyt_supervisor_by_pid = by_pid;
  jyt_supervisor_by_child = by_child;
  jyt_supervisor_buckets = buckets;
}

/* Creates on first use with the spawn constructors' defaults (notably max_restarts = -1) */
/* A stop-kind value with payload JYT_STOP_CHILD_DOWN wakes a supervisor whose child ended; it is not a stop. */
#define JYT_STOP_CHILD_DOWN 1
/* A stop-kind value with payload JYT_STOP_ACTOR_INIT is the first message of an actor that declares state: its step runs the state initialisers, in the actor own unit of work and scope, before any other message. It is not a stop. */
#define JYT_STOP_ACTOR_INIT 2

/* The supervisor hears of its child's exit at once (OTP), not when its next message arrives. */
static void jyt_supervisor_notice_child_exit(unsigned long child_pid) {
  if (child_pid == 0 || atomic_load_explicit(&jyt_supervisor_state_count, memory_order_acquire) == 0) return;
  unsigned long supervisor_pid = 0;
  pthread_mutex_lock(&jyt_supervisor_states_mutex);
  JytSupervisorState *state = jyt_supervisor_state_find_by_child_locked(child_pid);
  if (state) supervisor_pid = state->pid;
  pthread_mutex_unlock(&jyt_supervisor_states_mutex);
  if (supervisor_pid == 0) return;
  JytActor *supervisor = jyt_actor_registry_find(supervisor_pid);
  if (!supervisor) return;
  JytValue down = {0};
  down.kind = JYT_STOP;
  down.as.int_value = JYT_STOP_CHILD_DOWN;
  jyt_actor_enqueue(supervisor, down);
  jyt_actor_unref(supervisor);
}

static JytSupervisorState *jyt_supervisor_state_ensure_locked(unsigned long pid) {
  JytSupervisorState *state = jyt_supervisor_state_find_locked(pid);
  if (state) return state;
  if (atomic_load_explicit(&jyt_supervisor_state_count, memory_order_relaxed) >= jyt_supervisor_buckets) jyt_supervisor_states_grow_locked();
  state = (JytSupervisorState *)jyt_xmalloc(sizeof(JytSupervisorState));
  state->pid = pid;
  state->child_name = NULL;
  state->last_event = NULL;
  state->last_reason = NULL;
  state->child_pid = 0;
  state->restarts = 0;
  state->max_restarts = -1;
  state->restart_window_ms = 0;
  state->window_restarts = 0;
  state->window_started_ns = 0;
  state->next_by_child = NULL;
  size_t bucket = pid & (jyt_supervisor_buckets - 1);
  state->next_by_pid = jyt_supervisor_by_pid[bucket];
  jyt_supervisor_by_pid[bucket] = state;
  atomic_fetch_add_explicit(&jyt_supervisor_state_count, 1, memory_order_release);
  return state;
}

static void jyt_supervisor_state_free(JytSupervisorState *state) {
  free(state->child_name);
  free(state->last_event);
  free(state->last_reason);
  free(state);
}

/* The supervisor's record is being freed: no handle is left to read its facts. */
static void jyt_supervisor_state_forget(unsigned long pid) {
  pthread_mutex_lock(&jyt_supervisor_states_mutex);
  JytSupervisorState *state = NULL;
  if (jyt_supervisor_buckets) {
    JytSupervisorState **cursor = &jyt_supervisor_by_pid[pid & (jyt_supervisor_buckets - 1)];
    while (*cursor && (*cursor)->pid != pid) cursor = &(*cursor)->next_by_pid;
    state = *cursor;
    if (state) {
      *cursor = state->next_by_pid;
      jyt_supervisor_child_index_unlink_locked(state);
      atomic_fetch_sub_explicit(&jyt_supervisor_state_count, 1, memory_order_release);
    }
  }
  pthread_mutex_unlock(&jyt_supervisor_states_mutex);
  if (state) jyt_supervisor_state_free(state);
}

static void jyt_supervisor_states_shutdown(void) {
  pthread_mutex_lock(&jyt_supervisor_states_mutex);
  for (size_t i = 0; i < jyt_supervisor_buckets; i++) {
    JytSupervisorState *state = jyt_supervisor_by_pid[i];
    while (state) {
      JytSupervisorState *next = state->next_by_pid;
      jyt_supervisor_state_free(state);
      state = next;
    }
  }
  free(jyt_supervisor_by_pid);
  free(jyt_supervisor_by_child);
  jyt_supervisor_by_pid = NULL;
  jyt_supervisor_by_child = NULL;
  jyt_supervisor_buckets = 0;
  atomic_store_explicit(&jyt_supervisor_state_count, 0, memory_order_release);
  pthread_mutex_unlock(&jyt_supervisor_states_mutex);
}


/* Actor names interned one copy per spelling (10,000 spawns previously cost 10,028 never-freed strdups); pool worker names still add one entry per worker start */
#define JYT_ACTOR_NAME_BUCKETS 512

typedef struct JytActorNameEntry {
  unsigned long long hash;
  char *text;
  uint32_t id;
  struct JytActorNameEntry *next;
} JytActorNameEntry;

static pthread_mutex_t jyt_actor_names_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytActorNameEntry *jyt_actor_names[JYT_ACTOR_NAME_BUCKETS];
/* Names by id, in chunks that never move, so a reader needs no lock: an id reaches a reader only through an actor
 * record published after its chunk slot was written. */
#define JYT_ACTOR_NAME_CHUNK 256u
#define JYT_ACTOR_NAME_CHUNKS 65536u
static _Atomic(_Atomic(const char **) *) jyt_actor_name_chunks = NULL;
static uint32_t jyt_actor_name_count = 0;

static const char *jyt_actor_name_text(const JytActor *actor) {
  _Atomic(const char **) *chunks = atomic_load_explicit(&jyt_actor_name_chunks, memory_order_acquire);
  if (!chunks) return "actor";
  const char **chunk = atomic_load_explicit(&chunks[actor->name_id / JYT_ACTOR_NAME_CHUNK], memory_order_acquire);
  return chunk ? chunk[actor->name_id % JYT_ACTOR_NAME_CHUNK] : "actor";
}

static unsigned long long jyt_actor_name_hash(const char *text) {
  unsigned long long hash = 1469598103934665603ULL; /* FNV-1a 64 */
  for (const unsigned char *p = (const unsigned char *)text; *p; p++) {
    hash ^= (unsigned long long)*p;
    hash *= 1099511628211ULL;
  }
  return hash;
}

static uint32_t jyt_actor_name_intern(const char *name) {
  jyt_rt_actors_ensure_init();
  const char *text = name ? name : "actor";
  unsigned long long hash = jyt_actor_name_hash(text);
  size_t bucket = (size_t)(hash % JYT_ACTOR_NAME_BUCKETS);
  pthread_mutex_lock(&jyt_actor_names_mutex);
  for (JytActorNameEntry *entry = jyt_actor_names[bucket]; entry; entry = entry->next) {
    if (entry->hash == hash && strcmp(entry->text, text) == 0) {
      pthread_mutex_unlock(&jyt_actor_names_mutex);
      return entry->id;
    }
  }
  _Atomic(const char **) *chunks = atomic_load_explicit(&jyt_actor_name_chunks, memory_order_relaxed);
  if (!chunks) {
    chunks = (_Atomic(const char **) *)calloc(JYT_ACTOR_NAME_CHUNKS, sizeof(_Atomic(const char **)));
    if (!chunks) { fprintf(stderr, "hey: out of memory allocating actor name table\n"); abort(); }
    atomic_store_explicit(&jyt_actor_name_chunks, chunks, memory_order_release);
  }
  JytActorNameEntry *entry = (JytActorNameEntry *)jyt_xmalloc(sizeof(JytActorNameEntry));
  entry->hash = hash;
  entry->text = jyt_strdup(text);
  entry->next = jyt_actor_names[bucket];
  jyt_actor_names[bucket] = entry;
  if (jyt_actor_name_count >= JYT_ACTOR_NAME_CHUNK * JYT_ACTOR_NAME_CHUNKS) { fprintf(stderr, "hey: too many distinct actor names\n"); abort(); }
  entry->id = jyt_actor_name_count++;
  const char **chunk = atomic_load_explicit(&chunks[entry->id / JYT_ACTOR_NAME_CHUNK], memory_order_relaxed);
  if (!chunk) {
    chunk = (const char **)calloc(JYT_ACTOR_NAME_CHUNK, sizeof(const char *));
    if (!chunk) { fprintf(stderr, "hey: out of memory interning an actor name\n"); abort(); }
  }
  chunk[entry->id % JYT_ACTOR_NAME_CHUNK] = entry->text;
  atomic_store_explicit(&chunks[entry->id / JYT_ACTOR_NAME_CHUNK], chunk, memory_order_release);
  pthread_mutex_unlock(&jyt_actor_names_mutex);
  return entry->id;
}

JYT_RT_INTERNAL void jyt_actor_names_shutdown(void) {
  pthread_mutex_lock(&jyt_actor_names_mutex);
  for (size_t i = 0; i < JYT_ACTOR_NAME_BUCKETS; i++) {
    JytActorNameEntry *entry = jyt_actor_names[i];
    jyt_actor_names[i] = NULL;
    while (entry) {
      JytActorNameEntry *next = entry->next;
      free(entry->text);
      free(entry);
      entry = next;
    }
  }
  _Atomic(const char **) *chunks = atomic_exchange_explicit(&jyt_actor_name_chunks, NULL, memory_order_acq_rel);
  if (chunks) {
    uint32_t used_chunks = (jyt_actor_name_count + JYT_ACTOR_NAME_CHUNK - 1u) / JYT_ACTOR_NAME_CHUNK;
    for (uint32_t i = 0; i < used_chunks && i < JYT_ACTOR_NAME_CHUNKS; i++) {
      free(atomic_load_explicit(&chunks[i], memory_order_relaxed));
    }
    free(chunks);
  }
  jyt_actor_name_count = 0;
  pthread_mutex_unlock(&jyt_actor_names_mutex);
}

JYT_RT_INTERNAL void jyt_actor_link_monitor_shutdown(void) {
  jyt_supervisor_states_shutdown();
  pthread_mutex_lock(&jyt_link_monitor_mutex);
  while (jyt_actor_links) {
    JytActorLink *next = jyt_actor_links->next;
    free(jyt_actor_links);
    jyt_actor_links = next;
  }
  while (jyt_monitor_entries) {
    JytMonitorEntry *next = jyt_monitor_entries->next;
    free(jyt_monitor_entries->target_name);
    free(jyt_monitor_entries->event);
    free(jyt_monitor_entries->reason);
    free(jyt_monitor_entries);
    jyt_monitor_entries = next;
  }
  pthread_mutex_unlock(&jyt_link_monitor_mutex);
}


typedef struct { JytActor **items; size_t count; size_t capacity; } JytActorList;

static void jyt_actor_list_push(JytActorList *list, JytActor *actor) {
  if (list->count == list->capacity) {
    list->capacity = list->capacity ? list->capacity * 2 : 64;
    list->items = (JytActor **)realloc(list->items, sizeof(JytActor *) * list->capacity);
    if (!list->items) { fprintf(stderr, "hey: out of memory draining actors\n"); abort(); }
  }
  list->items[list->count++] = actor;
}

/* Queued or running pooled actors right now (each thread counts on its own line; see JYT_SHARD_ACTOR_SCHEDULES). */
static long jyt_actors_with_work(void) {
  /* Unschedules first: a turn that ends between the two reads then counts as work, never the other way round. */
  unsigned long long unschedules = jyt_alloc_shard_total_acquire(JYT_SHARD_ACTOR_UNSCHEDULES);
  unsigned long long schedules = jyt_alloc_shard_total_acquire(JYT_SHARD_ACTOR_SCHEDULES);
  return (long)(schedules - unschedules);
}

/* Stop and join every actor that still has work; callers that free state actor threads can touch must drain first
 * (parity plan Track R). A pooled actor that is neither queued nor running has nothing to finish, so with none of
 * those and no dedicated thread left this costs nothing, however many idle actors exist. Only when allocations are
 * being accounted (JYT_ALLOC_STATS) are idle actors finished too, so every box they hold is counted back. */
void jyt_runtime_drain_actors(void) {
  pthread_once(&jyt_registry_once, jyt_registry_init_once);
  while (1) {
    int account = jyt_alloc_stats_enabled;
    if (!account && jyt_actors_with_work() <= 0 && 0u == 0) return;
    JytActorList idle = {0}, active = {0};
    /* One registry pass: dormant pooled actors are detached (when accounting); the rest are collected to be stopped. */
    for (size_t s = 0; s < JYT_REGISTRY_SHARDS; s++) {
      JytRegistryShard *shard = &jyt_registry_shards[s];
      pthread_mutex_lock(&shard->mutex);
      for (size_t b = 0; b < shard->bucket_count; b++) {
        for (JytActor *actor = shard->buckets[b]; actor; actor = actor->next_actor) {
          int dormant = 0;
          jyt_actor_lock(actor);
          if (JYT_ACTOR_IS_POOLED(actor) && !atomic_load_explicit(&actor->scheduled, memory_order_seq_cst) && (actor->exited || (!actor->head && !jyt_inbox_has_mail(actor)))) {
            dormant = 1;
            if (account) {
              actor->stopping = 1;
              actor->exited = 1;
              jyt_inbox_close(actor);
              actor->joined = 1;
              if (!actor->exit_reason || !*actor->exit_reason) jyt_actor_set_exit_reason_locked(actor, "stopped");
              jyt_actor_wake_all(actor);
            }
          }
          jyt_actor_unlock(actor);
          if (dormant && !account) continue;
          atomic_fetch_add_explicit(&actor->refs, 1, memory_order_relaxed);
          jyt_actor_list_push(dormant ? &idle : &active, actor);
        }
      }
      pthread_mutex_unlock(&shard->mutex);
    }
    for (size_t i = 0; i < idle.count; i++) {
      jyt_actor_finish(idle.items[i]);
      jyt_actor_unref(idle.items[i]);
    }
    free(idle.items);
    if (!active.count) return;
    /* Supervisors first, as a supervision tree shuts down from the top: a supervisor stops its own child, and a child
     * the drain stopped first would read to its supervisor as a failure to restart. */
    for (int supervisors = 1; supervisors >= 0; supervisors--) {
      for (size_t i = 0; i < active.count; i++) {
        if ((active.items[i]->model == JYT_ACTOR_MODEL_POOLED_SUPERVISOR) != supervisors) continue;
        JytValue handle = jyt_actor_value(active.items[i]);
        jyt_actor_stop_value(handle);
        jyt_value_release(handle);
      }
    }
    for (size_t i = 0; i < active.count; i++) {
      jyt_actor_unref(active.items[i]);
    }
    free(active.items);
  }
}

JYT_RT_INTERNAL void jyt_actor_release_joined_payload(JytActor *actor);

/* The last reference went: nothing can reach the record. */
static void jyt_actor_destroy(JytActor *actor) {
  jyt_actor_release_joined_payload(actor);
  if (actor->model == JYT_ACTOR_MODEL_POOLED_SUPERVISOR) jyt_supervisor_state_forget(actor->pid);
  free(actor->exit_reason);
  free(actor);
}

JYT_RT_INTERNAL void jyt_actor_unref(JytActor *actor) {
  if (actor && atomic_fetch_sub_explicit(&actor->refs, 1, memory_order_acq_rel) == 1) jyt_actor_destroy(actor);
}

/* A new owned handle: one reference. */
JytValue jyt_actor_value(JytActor *actor) {
  jyt_rt_actors_ensure_init();
  if (actor) atomic_fetch_add_explicit(&actor->refs, 1, memory_order_relaxed);
  JytValue result = {0};
  result.kind = JYT_ACTOR;
  result.as.actor_value = actor;
  return result;
}



JYT_RT_INTERNAL JytValue jyt_actor_arg_clone(void *arg, size_t index) {
  JytActorArgs *args = (JytActorArgs *)arg;
  if (!args || index >= args->count) return jyt_nil();
  return jyt_value_clone(args->values[index]);
}

/* Move slot `index` out, leaving nil: its owner is now the caller. */
static JytValue jyt_actor_arg_take(void *arg, size_t index) {
  JytActorArgs *args = (JytActorArgs *)arg;
  if (!args || index >= args->count) return jyt_nil();
  JytValue value = args->values[index];
  args->values[index] = jyt_nil();
  return value;
}

JYT_RT_INTERNAL void jyt_actor_arg_set(void *arg, size_t index, JytValue value) {
  JytActorArgs *args = (JytActorArgs *)arg;
  if (!args || index >= args->count) { jyt_value_release(value); return; }
  value = jyt_value_for_storage(value);
  jyt_value_release(args->values[index]);
  args->values[index] = value;
}

JYT_RT_INTERNAL void jyt_actor_args_release(void *arg) {
  JytActorArgs *args = (JytActorArgs *)arg;
  if (!args) return;
  for (size_t i = 0; i < args->count; i++) jyt_value_release(args->values[i]);
  free(args->values);
  free(args);
}

/* ---- M:N actor scheduler --------------------------------------------------
   One worker thread per core. Each worker owns a lock-free run queue (JytRunQueue)
   plus a `runnext` slot; idle workers steal half of another worker's queue; threads
   that are not workers hand ready actors in through the injection queue. An actor
   is on at most one queue at a time (its `scheduled` flag, guarded by its lock),
   and a worker runs up to JYT_ACTOR_TURN_BUDGET messages per turn before the actor
   goes to the back of the queue, unless nothing else is waiting. Idle workers park on
   their own condition variable; the per-message path takes no global lock and wakes a
   worker only when queued work could be taken by another worker (never for runnext),
   a worker is parked and none is already spinning. */

#define JYT_ACTOR_TURN_BUDGET 64u
/* After this many consecutive runnext turns the worker takes from the queue instead, so two actors replying to each other cannot starve the rest of the queue. */
#define JYT_RUNNEXT_STREAK_LIMIT 16u
#define JYT_INJECTION_BATCH 64u

static _Thread_local int jyt_current_actor_exited = 0;

static inline JytRunQueue *jyt_runq(size_t index) { return &jyt_worker_pool.runqs[index]; }

static void jyt_worker_injection_push(JytActor **actors, size_t count) {
  JytWorkerQueue *queue = &jyt_worker_pool.injection;
  jyt_profiled_mutex_lock(&queue->mutex, &jyt_scheduler_profile.queue_lock_wait_ns, &jyt_scheduler_profile.queue_lock_acquires);
  size_t depth = atomic_load_explicit(&queue->depth, memory_order_relaxed);
  if (depth + count > queue->capacity) {
    size_t capacity = queue->capacity ? queue->capacity : 256;
    while (capacity < depth + count) capacity *= 2;
    JytActor **items = (JytActor **)jyt_xmalloc(sizeof(JytActor *) * capacity);
    for (size_t i = 0; i < depth; i++) items[i] = queue->items[(queue->first + i) % queue->capacity];
    free(queue->items);
    queue->items = items;
    queue->capacity = capacity;
    queue->first = 0;
  }
  for (size_t i = 0; i < count; i++) queue->items[(queue->first + depth + i) % queue->capacity] = actors[i];
  atomic_store_explicit(&queue->depth, depth + count, memory_order_seq_cst);
  queue->enqueued += count;
  pthread_mutex_unlock(&queue->mutex);
  if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.injection_enqueues, count, memory_order_relaxed);
}

/* Owner only. Returns 1 when the ring had room. */
static int jyt_runq_put_ring(size_t index, JytActor *actor) {
  JytRunQueue *q = jyt_runq(index);
  for (;;) {
    unsigned int h = atomic_load_explicit(&q->head, memory_order_acquire);
    unsigned int t = atomic_load_explicit(&q->tail, memory_order_relaxed);
    if (t - h < JYT_RUNQ_SIZE) {
      atomic_store_explicit(&q->buf[t % JYT_RUNQ_SIZE], actor, memory_order_relaxed);
      atomic_store_explicit(&q->tail, t + 1, memory_order_seq_cst);
      return 1;
    }
    /* Full: move the older half plus this actor to the injection queue, where any worker can take them. */
    unsigned int n = (t - h) / 2;
    JytActor **batch = (JytActor **)jyt_xmalloc(sizeof(JytActor *) * (n + 1));
    for (unsigned int i = 0; i < n; i++) batch[i] = atomic_load_explicit(&q->buf[(h + i) % JYT_RUNQ_SIZE], memory_order_relaxed);
    if (!atomic_compare_exchange_strong_explicit(&q->head, &h, h + n, memory_order_release, memory_order_relaxed)) { free(batch); continue; }
    batch[n] = actor;
    jyt_worker_injection_push(batch, n + 1);
    free(batch);
    return 0;
  }
}

/* Owner only. `next` puts the actor in runnext; the actor it displaces goes to the ring. Returns 1 when something landed in the ring or the injection queue (the caller then considers waking a worker). */
static int jyt_runq_put(size_t index, JytActor *actor, int next) {
  JytRunQueue *q = jyt_runq(index);
  if (jyt_worker_pool.stats_enabled) atomic_fetch_add_explicit(&jyt_worker_pool.starts[index].enqueued, 1, memory_order_relaxed);
  if (next) {
    JytActor *old = atomic_exchange_explicit(&q->runnext, actor, memory_order_seq_cst);
    if (!old) return 0;
    actor = old;
  }
  jyt_runq_put_ring(index, actor);
  return 1;
}

static JytActor *jyt_runq_get(JytWorkerStart *w) {
  JytRunQueue *q = jyt_runq(w->index);
  if (w->runnext_streak < JYT_RUNNEXT_STREAK_LIMIT) {
    JytActor *next = atomic_load_explicit(&q->runnext, memory_order_relaxed);
    if (next && atomic_compare_exchange_strong_explicit(&q->runnext, &next, NULL, memory_order_acquire, memory_order_relaxed)) {
      w->runnext_streak++;
      return next;
    }
  }
  w->runnext_streak = 0;
  for (;;) {
    unsigned int h = atomic_load_explicit(&q->head, memory_order_acquire);
    unsigned int t = atomic_load_explicit(&q->tail, memory_order_relaxed);
    if (t == h) break;
    JytActor *actor = atomic_load_explicit(&q->buf[h % JYT_RUNQ_SIZE], memory_order_relaxed);
    if (atomic_compare_exchange_weak_explicit(&q->head, &h, h + 1, memory_order_release, memory_order_relaxed)) {
      if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.local_queue_pops, 1, memory_order_relaxed);
      return actor;
    }
  }
  /* The streak limit skipped runnext and the ring was empty: run it after all. */
  JytActor *next = atomic_exchange_explicit(&q->runnext, NULL, memory_order_acquire);
  return next;
}

static int jyt_runq_has_work(size_t index) {
  JytRunQueue *q = jyt_runq(index);
  unsigned int h = atomic_load_explicit(&q->head, memory_order_seq_cst);
  unsigned int t = atomic_load_explicit(&q->tail, memory_order_seq_cst);
  return t != h || atomic_load_explicit(&q->runnext, memory_order_seq_cst) != NULL;
}

/* Thief side: take half of victim's ring into `own`'s ring and return one actor to run. Only `own`'s owner calls this, so writing own's ring beyond its tail is safe. */
static JytActor *jyt_runq_steal(JytWorkerStart *w, size_t victim_index, int steal_runnext) {
  JytRunQueue *victim = jyt_runq(victim_index);
  JytRunQueue *own = jyt_runq(w->index);
  if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.steal_attempts, 1, memory_order_relaxed);
  unsigned int own_tail = atomic_load_explicit(&own->tail, memory_order_relaxed);
  for (;;) {
    unsigned int h = atomic_load_explicit(&victim->head, memory_order_acquire);
    unsigned int t = atomic_load_explicit(&victim->tail, memory_order_acquire);
    unsigned int n = t - h;
    n = n - n / 2;
    if (n == 0) {
      if (steal_runnext) {
        JytActor *next = atomic_load_explicit(&victim->runnext, memory_order_acquire);
        if (next && atomic_compare_exchange_strong_explicit(&victim->runnext, &next, NULL, memory_order_acq_rel, memory_order_relaxed)) {
          if (jyt_worker_pool.profile_enabled) {
            atomic_fetch_add_explicit(&jyt_scheduler_profile.steal_successes, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&jyt_scheduler_profile.steal_batches, 1, memory_order_relaxed);
            atomic_fetch_add_explicit(&jyt_scheduler_profile.stolen_actors, 1, memory_order_relaxed);
          }
          if (jyt_worker_pool.stats_enabled) atomic_fetch_add_explicit(&jyt_worker_pool.starts[victim_index].steals, 1, memory_order_relaxed);
          return next;
        }
      }
      if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.steal_empty_skips, 1, memory_order_relaxed);
      return NULL;
    }
    if (n > JYT_RUNQ_SIZE / 2) continue; /* read head and tail across a concurrent update; retry */
    for (unsigned int i = 0; i < n; i++) {
      JytActor *actor = atomic_load_explicit(&victim->buf[(h + i) % JYT_RUNQ_SIZE], memory_order_relaxed);
      atomic_store_explicit(&own->buf[(own_tail + i) % JYT_RUNQ_SIZE], actor, memory_order_relaxed);
    }
    if (!atomic_compare_exchange_strong_explicit(&victim->head, &h, h + n, memory_order_acq_rel, memory_order_relaxed)) continue;
    n--;
    JytActor *actor = atomic_load_explicit(&own->buf[(own_tail + n) % JYT_RUNQ_SIZE], memory_order_relaxed);
    if (n) atomic_store_explicit(&own->tail, own_tail + n, memory_order_release);
    if (jyt_worker_pool.profile_enabled) {
      atomic_fetch_add_explicit(&jyt_scheduler_profile.steal_successes, 1, memory_order_relaxed);
      atomic_fetch_add_explicit(&jyt_scheduler_profile.steal_batches, 1, memory_order_relaxed);
      atomic_fetch_add_explicit(&jyt_scheduler_profile.stolen_actors, n + 1, memory_order_relaxed);
    }
    if (jyt_worker_pool.stats_enabled) atomic_fetch_add_explicit(&jyt_worker_pool.starts[victim_index].steals, n + 1, memory_order_relaxed);
    return actor;
  }
}

/* Takes a share of the injection queue: one actor to run now, the rest into this worker's ring. */
static JytActor *jyt_worker_take_injection(JytWorkerStart *w) {
  JytWorkerQueue *queue = &jyt_worker_pool.injection;
  if (atomic_load_explicit(&queue->depth, memory_order_seq_cst) == 0) return NULL;
  jyt_profiled_mutex_lock(&queue->mutex, &jyt_scheduler_profile.queue_lock_wait_ns, &jyt_scheduler_profile.queue_lock_acquires);
  size_t depth = atomic_load_explicit(&queue->depth, memory_order_relaxed);
  size_t take = depth / jyt_worker_pool.thread_count + 1;
  if (take > depth) take = depth;
  if (take > JYT_INJECTION_BATCH) take = JYT_INJECTION_BATCH;
  if (take == 0) {
    pthread_mutex_unlock(&queue->mutex);
    return NULL;
  }
  JytActor *taken_actors[JYT_INJECTION_BATCH];
  for (size_t i = 0; i < take; i++) taken_actors[i] = queue->items[(queue->first + i) % queue->capacity];
  queue->first = (queue->first + take) % queue->capacity;
  atomic_store_explicit(&queue->depth, depth - take, memory_order_seq_cst);
  queue->dequeued += take;
  pthread_mutex_unlock(&queue->mutex);
  size_t taken = take;
  JytActor *first = taken_actors[0];
  for (size_t i = 1; i < take; i++) jyt_runq_put_ring(w->index, taken_actors[i]);
  if (jyt_worker_pool.profile_enabled) {
    atomic_fetch_add_explicit(&jyt_scheduler_profile.injection_drains, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&jyt_scheduler_profile.injection_actors, taken, memory_order_relaxed);
  }
  return first;
}

static unsigned long long jyt_worker_random_next(JytWorkerStart *start) {
  unsigned long long x = start->rng_state;
  x ^= x << 13;
  x ^= x >> 7;
  x ^= x << 17;
  start->rng_state = x ? x : 0x9e3779b97f4a7c15ULL + (unsigned long long)start->index;
  return start->rng_state;
}

/* Victims probed per steal round. An empty victim costs two atomic loads, so this bounds spinning CPU rather than lock traffic; the final check before parking still looks at every queue. */
static size_t jyt_worker_steal_probe_limit(size_t count) {
  if (count <= 1) return 0;
  size_t available = count - 1;
  const char *env = getenv("JYT_SCHEDULER_STEAL_PROBES");
  if (env && *env) {
    long configured = strtol(env, NULL, 10);
    if (configured > 0 && (size_t)configured < available) return (size_t)configured;
  }
  return available < 4 ? available : 4;
}

static void jyt_worker_set_state(JytWorkerStart *start, int next) {
  int previous = atomic_exchange_explicit(&start->state, next, memory_order_relaxed);
  if (previous == next) return;
  if (previous == JYT_WORKER_RUNNING) atomic_fetch_sub_explicit(&jyt_worker_pool.running_workers, 1, memory_order_relaxed);
  else if (previous == JYT_WORKER_SPINNING) atomic_fetch_sub_explicit(&jyt_worker_pool.spinning_workers, 1, memory_order_relaxed);
  else atomic_fetch_sub_explicit(&jyt_worker_pool.parked_workers, 1, memory_order_relaxed);
  if (next == JYT_WORKER_RUNNING) atomic_fetch_add_explicit(&jyt_worker_pool.running_workers, 1, memory_order_relaxed);
  else if (next == JYT_WORKER_SPINNING) atomic_fetch_add_explicit(&jyt_worker_pool.spinning_workers, 1, memory_order_relaxed);
  else atomic_fetch_add_explicit(&jyt_worker_pool.parked_workers, 1, memory_order_relaxed);
  if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.state_transitions, 1, memory_order_relaxed);
}

static void jyt_netpoller_wake(void);

/* Wake one parked worker as a spinner, but only if nobody is spinning already: a spinner will find the work, and waking more would only burn CPU. Callers publish their work with a seq_cst store or exchange (run queue tail, runnext, injection depth) before calling, and a parking worker increments npidle (seq_cst) before its final jyt_worker_any_work check, so either this load sees the parked worker or that check sees the work. No standalone fence: ThreadSanitizer does not model fences (spec 1221). */
static void jyt_worker_wakep(void) {
  if (atomic_load_explicit(&jyt_worker_pool.npidle, memory_order_seq_cst) == 0) return;
  size_t expected = 0;
  if (atomic_load_explicit(&jyt_worker_pool.nspinning, memory_order_seq_cst) != 0) return;
  if (!atomic_compare_exchange_strong_explicit(&jyt_worker_pool.nspinning, &expected, 1, memory_order_seq_cst, memory_order_relaxed)) return;
  pthread_mutex_lock(&jyt_worker_pool.mutex);
  JytWorkerStart *w = jyt_worker_pool.idle_list;
  if (w) {
    jyt_worker_pool.idle_list = w->next_idle;
    w->next_idle = NULL;
    w->idle_listed = 0;
    w->woken_spinning = 1;
    atomic_fetch_sub_explicit(&jyt_worker_pool.npidle, 1, memory_order_seq_cst);
  }
  pthread_mutex_unlock(&jyt_worker_pool.mutex);
  if (!w) {
    atomic_fetch_sub_explicit(&jyt_worker_pool.nspinning, 1, memory_order_seq_cst);
    return;
  }
  if (jyt_worker_pool.stats_enabled) atomic_fetch_add_explicit(&jyt_worker_pool.wake_signals, 1, memory_order_relaxed);
  pthread_mutex_lock(&w->park_mutex);
  w->notified = 1;
  pthread_cond_signal(&w->park_cond);
  int wake_poller = (w->park_poll_fd >= 0);
  pthread_mutex_unlock(&w->park_mutex);
  if (wake_poller) jyt_netpoller_wake();
}

/* Sends made by the current turn since it put an actor in this worker's runnext; 0 means runnext holds nothing this turn put there. */
#define JYT_RUNNEXT_SEND_LIMIT 32u

/* Per-thread state of the actor turn being run, in ONE thread-local: on Darwin every distinct _Thread_local access is a call to _tlv_get_addr, and the send path should pay for one, not three.
   batching: set while a worker runs a message of an actor turn and owns its slot; only then are sends batched.
   dest/newest/oldest/count: the outbox -- consecutive messages this turn sent to one receiver (see jyt_actor_enqueue_take), newest first, linked exactly as they will sit in its inbox.
   runnext_held_sends: sends made since this turn put an actor in the worker's runnext; 0 when it put none there.
   no_park: above zero while runtime code holds a lock around user code (a partitioned job holds its partition mutex while the worker runs). A sleep there must block the thread: parked on a fiber, the turn would keep the lock while the same thread ran turns that wait for it.
unrun_dest/unrun_sent: messages this thread has delivered to one receiver that was queued but not running each time (see jyt_send_note_unrun). */
#define JYT_OUTBOX_LIMIT JYT_MSG_BATCH_CAP
#define JYT_INLINE_TURN_MAX_DEPTH 4u
typedef struct {
  JytActor *dest;
  JytMessage *newest;
  JytMessage *oldest;
  unsigned int count;
  unsigned int runnext_held_sends;
  int batching;
  int no_park;
  JytActor *unrun_dest;
  unsigned int unrun_sent;
  JytActor *inline_next;
  unsigned int inline_turn_depth;
} JytTurnState;
static _Thread_local JytTurnState jyt_turn = { NULL, NULL, NULL, 0, 0, 0, 0, NULL, 0, NULL, 0u };
static void jyt_outbox_flush_slow(void) __attribute__((noinline));
static void jyt_worker_pool_enqueue_actor(JytActor *actor) __attribute__((noinline));
__attribute__((noinline)) static JytTurnState *jyt_turn_ptr_reload(void) {
  __asm__ __volatile__("" ::: "memory");
  return &jyt_turn;
}
__attribute__((noinline)) static void jyt_turn_flush_inline_next(void) {
  JytTurnState *t = jyt_turn_ptr_reload();
  JytActor *next = t->inline_next;
  if (__builtin_expect(next != NULL, 0)) {
    t->inline_next = NULL;
    jyt_worker_pool_enqueue_actor(next);
  }
}
__attribute__((noinline)) JYT_RT_INTERNAL void jyt_outbox_flush(void) {
  JytTurnState *t = jyt_turn_ptr_reload();
  if (t->dest) jyt_outbox_flush_slow();
}

/* Owner only: move whatever sits in runnext to the ring, where a woken spinner can steal it. */
static void jyt_worker_release_runnext(size_t index) {
  JytActor *next = atomic_exchange_explicit(&jyt_runq(index)->runnext, NULL, memory_order_acq_rel);
  if (!next) return;
  jyt_runq_put_ring(index, next);
  jyt_worker_wakep();
}

/* Called after every send from a turn. A turn that keeps sending after it put an actor in runnext is not about to end, so that actor goes where another worker can take it (the fan-in case: the receiver would otherwise wait out a producer's whole turn). */
static inline void jyt_runnext_note_send(void) {
  if (!jyt_turn.runnext_held_sends) return;
  if (++jyt_turn.runnext_held_sends <= JYT_RUNNEXT_SEND_LIMIT) return;
  jyt_turn.runnext_held_sends = 0;
  size_t index = jyt_current_worker_index;
  if (index < jyt_worker_pool.thread_count) jyt_worker_release_runnext(index);
}

/* Called by whoever just set `scheduled`. An actor that lands in an empty runnext wakes nobody: this worker runs it as soon as the current turn ends, on this core, with the message still in cache (Tokio's LIFO slot). Waking a spinner there instead, as the Go runtime does, costs a futex wake per message and lets the spinner move the receiver to another core, which on a ping-pong is the whole cost. Three things keep runnext from stranding an actor: a turn about to block gives up its slot or spills its queue (jyt_worker_before_blocking), a turn that keeps sending releases runnext (jyt_runnext_note_send), and the monitor thread moves runnext off a worker whose turn has run for a whole monitor tick (jyt_worker_monitor_main). */
__attribute__((noinline)) static void jyt_worker_pool_enqueue_actor(JytActor *actor) {
  size_t index = jyt_current_worker_index;
  if (index < jyt_worker_pool.thread_count) {
    if (!jyt_runq_put(index, actor, 1)) {
      jyt_turn.runnext_held_sends = 1;
      return;
    }
  } else {
    jyt_worker_injection_push(&actor, 1);
  }
  jyt_worker_wakep();
}

/* After a successful push: queue the actor unless it is already queued or running. A sender that loses the race leaves it to the winner; the consumer re-checks the inbox after clearing `scheduled`, so mail is never stranded. */
static void jyt_actor_schedule_after_push(JytActor *actor) {
  if (atomic_load_explicit(&actor->scheduled, memory_order_seq_cst)) return;
  unsigned char expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&actor->scheduled, &expected, 1, memory_order_seq_cst, memory_order_relaxed)) return;
  atomic_fetch_add_explicit(&actor->refs, 1, memory_order_relaxed);
  jyt_alloc_count_published(JYT_SHARD_ACTOR_SCHEDULES);
  /* L-ACT-36 M1.3: capture an idle pooled receiver on the same worker pool for bounded inline turn execution (depth <= 4).
   * Only stash inline_next while inside an active actor turn (jyt_current_actor != NULL); exit/stop notification paths
   * clear jyt_current_actor before notifying monitors/links and return early without draining inline_next. */
  JytTurnState *t = jyt_turn_ptr_reload();
  if (!t->batching && t->inline_next == NULL &&
      jyt_current_actor != NULL &&
      jyt_current_worker_index < jyt_worker_pool.thread_count &&
      t->inline_turn_depth < JYT_INLINE_TURN_MAX_DEPTH &&
      actor != jyt_current_actor &&
      actor->model == JYT_ACTOR_MODEL_POOLED_RECORD && actor->step != NULL &&
      !atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) {
    t->inline_next = actor;
    return;
  }
  jyt_worker_pool_enqueue_actor(actor);
}

/* End of a turn with nothing left: go idle, then look once more for mail that arrived while `scheduled` still said queued. Caller holds the lock. Returns 1 when the queued reference was given up: the caller drops it after unlocking. */
__attribute__((noinline)) static int jyt_actor_go_idle_locked(JytActor *actor) {
  atomic_store_explicit(&actor->scheduled, 0, memory_order_seq_cst);
  if (jyt_inbox_has_mail(actor)) {
    unsigned char expected = 0;
    /* Requeued: the reference this turn held carries over to the new queue entry. */
    if (atomic_compare_exchange_strong_explicit(&actor->scheduled, &expected, 1, memory_order_seq_cst, memory_order_relaxed)) { jyt_worker_pool_enqueue_actor(actor); return 0; }
  }
  jyt_alloc_count_published(JYT_SHARD_ACTOR_UNSCHEDULES);
  return 1;
}

static void jyt_worker_stop_spinning(JytWorkerStart *w) {
  if (!w->spinning) return;
  w->spinning = 0;
  /* The last spinner to find work wakes a replacement, so queued work never waits for a worker that is busy running an actor. */
  if (atomic_fetch_sub_explicit(&jyt_worker_pool.nspinning, 1, memory_order_seq_cst) == 1) jyt_worker_wakep();
}

static int jyt_worker_any_work(void) {
  if (atomic_load_explicit(&jyt_worker_pool.injection.depth, memory_order_seq_cst) != 0) return 1;
  for (size_t i = 0; i < jyt_worker_pool.thread_count; i++) {
    if (jyt_runq_has_work(i)) return 1;
  }
  return 0;
}

/* ---- Actor fibers, demand-paged virtual stacks & global shared netpoller --
   An actor turn that sleeps or blocks on socket I/O parks its fiber stack and immediately yields the OS worker
   thread to run other actors. Demand-paged virtual stacks (512 KB default, configurable 256 KB..1024 KB via
   JYT_FIBER_STACK_KB) keep physical RSS tiny (only touched pages cost RAM) while providing deep recursion
   headroom with a bottom guard page. Socket I/O fibers park in the global shared netpoller (kqueue EV_ONESHOT
   on macOS/BSD, epoll EPOLLONESHOT on Linux, IOCP/WSAPoll hook on Windows); any free worker thread polls ready
   events and resumes the woken actor fiber seamlessly across OS threads. */
#if ((defined(__aarch64__) || defined(__x86_64__)) && (defined(__APPLE__) || defined(__linux__))) || \
    (defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64)))
#define JYT_FIBERS_SUPPORTED 1
#else
#define JYT_FIBERS_SUPPORTED 0
#endif
#if defined(__SANITIZE_ADDRESS__)
#undef JYT_FIBERS_SUPPORTED
#define JYT_FIBERS_SUPPORTED 0
#endif
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#undef JYT_FIBERS_SUPPORTED
#define JYT_FIBERS_SUPPORTED 0
#endif
#endif
#define JYT_FIBER_TSAN 0
#if defined(__SANITIZE_THREAD__)
#undef JYT_FIBER_TSAN
#define JYT_FIBER_TSAN 1
#endif
#if defined(__has_feature)
#if __has_feature(thread_sanitizer)
#undef JYT_FIBER_TSAN
#define JYT_FIBER_TSAN 1
#endif
#endif
#if JYT_FIBER_TSAN
void *__tsan_get_current_fiber(void);
void *__tsan_create_fiber(unsigned flags);
void __tsan_destroy_fiber(void *fiber);
void __tsan_switch_to_fiber(void *fiber, unsigned flags);
#endif
#if defined(_WIN32)
#define JYT_WIN_MEM_COMMIT 0x00001000UL
#define JYT_WIN_MEM_RESERVE 0x00002000UL
#define JYT_WIN_MEM_RESET 0x00080000UL
#define JYT_WIN_MEM_RELEASE 0x00008000UL
#define JYT_WIN_PAGE_READWRITE 0x00000004UL
#define JYT_WIN_PAGE_GUARD 0x00000100UL
__declspec(dllimport) void *__stdcall VirtualAlloc(void *address, size_t size, unsigned long alloc_type, unsigned long protect);
__declspec(dllimport) int __stdcall VirtualProtect(void *address, size_t size, unsigned long new_protect, unsigned long *old_protect);
__declspec(dllimport) int __stdcall VirtualFree(void *address, size_t size, unsigned long free_type);
typedef struct {
  unsigned long long fd;
  short events;
  short revents;
} JytWinPollFd;
#define JYT_WIN_POLLRDNORM 0x0100
#define JYT_WIN_POLLWRNORM 0x0010
#define JYT_WIN_POLLERR    0x0001
#define JYT_WIN_POLLHUP    0x0002
#define JYT_WIN_POLLNVAL   0x0004
__declspec(dllimport) int __stdcall WSAPoll(JytWinPollFd *fds, unsigned long nfds, int timeout_ms);
#endif

typedef struct JytFiber {
  void *sp;                 /* saved stack pointer while not running */
  void *stack;              /* mapping (guard page first); NULL for the root fiber */
  size_t stack_bytes;
  unsigned long long wake_ns;
  unsigned long long wake_order; /* stable FIFO for equal deadlines */
  size_t heap_index;
  int in_timer_heap;
  int timer_counted_stealable;
  atomic_int parked;
  int wait_fd;
  int wait_write;
  int io_pending_arm;
  int io_has_deadline;
  int in_io_deadline_heap;
  size_t io_heap_index;
  unsigned long long io_deadline_ns;
  unsigned long long io_deadline_order;
  size_t parked_worker_index;
  struct JytFiber *io_slot_next;
  int io_result;
  int io_errno;
  struct JytFiber *next;
  void *tsan;
  /* The parked turn's thread-local state. */
  JytActor *actor;
  int actor_exited;
  JytTurnState turn;
  int silence_depth;
  JytThreadErrors errors;
  void *region; /* the parked turn's active region (REGIONS) */
  void *deadline; /* the parked turn's unit deadline, detached from the thread while parked */
} JytFiber;

typedef struct {
  int fd;
  uint64_t rd_token;
  uint64_t wr_token;
  JytFiber *rd_head;
  JytFiber *rd_tail;
  JytFiber *wr_head;
  JytFiber *wr_tail;
} JytNetpollSlot;

typedef struct {
  pthread_mutex_t mutex;
  atomic_int poll_fd;
  atomic_int wake_fd;
#if defined(_WIN32)
  JytWinHandle wake_event;
  JytWinRuntimeLifecycle iocp;
#endif
  int initialized;
  uint64_t next_token;
  unsigned long long next_deadline_order;
  JytNetpollSlot *slots;
  size_t slot_cap;
  size_t slot_used;
  JytFiber **deadline_heap;
  size_t deadline_count;
  size_t deadline_cap;
  atomic_ullong earliest_deadline_ns;
  atomic_ullong poll_wake_ns;
  JytFiber *ready_head;
  JytFiber *ready_tail;
  atomic_size_t ready_count;
  atomic_size_t wait_count;
  atomic_int polling;
  atomic_ullong cross_thread_resumes;
  atomic_ullong total_resumes;
} JytGlobalNetpoller;

static JytGlobalNetpoller jyt_netpoller = {
  .mutex = PTHREAD_MUTEX_INITIALIZER,
  .poll_fd = ATOMIC_VAR_INIT(-1),
  .wake_fd = ATOMIC_VAR_INIT(-1),
  .earliest_deadline_ns = ATOMIC_VAR_INIT(ULLONG_MAX),
  .poll_wake_ns = ATOMIC_VAR_INIT(ULLONG_MAX),
  .ready_count = ATOMIC_VAR_INIT(0),
  .wait_count = ATOMIC_VAR_INIT(0),
  .polling = ATOMIC_VAR_INIT(0),
  .cross_thread_resumes = ATOMIC_VAR_INIT(0),
  .total_resumes = ATOMIC_VAR_INIT(0)
};

typedef struct {
  int ready;                /* this thread is a pool worker thread and may use fibers */
  int slot_exit_result;     /* return value of jyt_worker_slot_loop handed back to root fiber */
  JytFiber root;
  JytFiber *current;
  JytFiber *just_left;
  /* Per-worker deadline min-heap guarded by timer_mutex so idle workers can steal due pure-sleep fibers. */
  pthread_mutex_t timer_mutex;
  int timer_mutex_ready;
  JytWorkerStart *bound_slot;
  JytFiber **sleep_heap;
  size_t sleep_count;
  size_t sleep_capacity;
  atomic_size_t sleep_count_atomic;
  atomic_ullong earliest_stealable_wake_ns;
  atomic_ullong earliest_any_wake_ns;
  unsigned long long next_sleep_order;
  JytFiber *io_ready_head;
  JytFiber *io_ready_tail;
  JytFiber *preempt_head;
  JytFiber *preempt_tail;
  atomic_int local_ready_hint;
  JytFiber *free;           /* parked between turns */
  unsigned int free_count;
  char *chunk;              /* unused stacks of the last mapping, carved from the low end */
  unsigned int chunk_left;
} JytFiberThread;

static _Thread_local JytFiberThread jyt_fibers = { 0 };
#if JYT_FIBERS_SUPPORTED
static int jyt_fibers_disabled = -1; /* settled by jyt_worker_pool_start before the workers start */
#endif
static size_t jyt_fiber_stack_bytes = 0;
#define JYT_FIBER_FREE_KEEP 8u
#define JYT_FIBER_CHUNK 16u
#define JYT_FIBER_DUE ((JytActor *)(uintptr_t)1)
#define JYT_FIBER_STACK_MIN_KB 256L
#define JYT_FIBER_STACK_DEFAULT_KB 512L
#define JYT_FIBER_STACK_MAX_KB 1024L

#if JYT_FIBERS_SUPPORTED
#if defined(_WIN32)
#define JYT_FIBER_VIS
#define JYT_FIBER_SYM(name) #name
#define JYT_FIBER_HIDE(name) ""
#elif defined(__APPLE__)
#define JYT_FIBER_VIS __attribute__((visibility("hidden")))
#define JYT_FIBER_SYM(name) "_" #name
#define JYT_FIBER_HIDE(name) ".private_extern _" #name "\n"
#else
#define JYT_FIBER_VIS __attribute__((visibility("hidden")))
#define JYT_FIBER_SYM(name) #name
#define JYT_FIBER_HIDE(name) ".hidden " #name "\n"
#endif
void jyt_fiber_entry_c(JytFiber *self) JYT_FIBER_VIS __attribute__((used));
void jyt_fiber_switch(void **save_sp, void *load_sp) JYT_FIBER_VIS;
void jyt_fiber_trampoline(void) JYT_FIBER_VIS;
#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
/* Windows x64 ABI: rcx = save_sp, rdx = load_sp. Saves non-volatile GPRs (rbx, rbp, rdi, rsi, r12-r15),
   non-volatile XMM6-XMM15, MXCSR/x87 CW, and TIB stack fields (gs:0x08 StackBase, gs:0x10 StackLimit,
   gs:0x1478 DeallocationStack) in a 16-byte-aligned 264-byte frame. Trampoline allocates 32B shadow space. */
__asm__(
  ".text\n.p2align 4\n"
  ".globl " JYT_FIBER_SYM(jyt_fiber_switch) "\n"
  JYT_FIBER_SYM(jyt_fiber_switch) ":\n"
  "  subq $264, %rsp\n"
  "  movaps %xmm6,    0(%rsp)\n  movaps %xmm7,   16(%rsp)\n"
  "  movaps %xmm8,   32(%rsp)\n  movaps %xmm9,   48(%rsp)\n"
  "  movaps %xmm10,  64(%rsp)\n  movaps %xmm11,  80(%rsp)\n"
  "  movaps %xmm12,  96(%rsp)\n  movaps %xmm13, 112(%rsp)\n"
  "  movaps %xmm14, 128(%rsp)\n  movaps %xmm15, 144(%rsp)\n"
  "  movq %rbx, 160(%rsp)\n  movq %rbp, 168(%rsp)\n"
  "  movq %rdi, 176(%rsp)\n  movq %rsi, 184(%rsp)\n"
  "  movq %r12, 192(%rsp)\n  movq %r13, 200(%rsp)\n"
  "  movq %r14, 208(%rsp)\n  movq %r15, 216(%rsp)\n"
  "  stmxcsr 224(%rsp)\n  fnstcw 228(%rsp)\n"
  "  movq %gs:0x08, %rax\n   movq %rax, 232(%rsp)\n"
  "  movq %gs:0x10, %rax\n   movq %rax, 240(%rsp)\n"
  "  movq %gs:0x1478, %rax\n movq %rax, 248(%rsp)\n"
  "  movq %rsp, (%rcx)\n"
  "  movq %rdx, %rsp\n"
  "  movq 232(%rsp), %rax\n  movq %rax, %gs:0x08\n"
  "  movq 240(%rsp), %rax\n  movq %rax, %gs:0x10\n"
  "  movq 248(%rsp), %rax\n  movq %rax, %gs:0x1478\n"
  "  ldmxcsr 224(%rsp)\n  fldcw 228(%rsp)\n"
  "  movaps   0(%rsp), %xmm6\n   movaps  16(%rsp), %xmm7\n"
  "  movaps  32(%rsp), %xmm8\n   movaps  48(%rsp), %xmm9\n"
  "  movaps  64(%rsp), %xmm10\n  movaps  80(%rsp), %xmm11\n"
  "  movaps  96(%rsp), %xmm12\n  movaps 112(%rsp), %xmm13\n"
  "  movaps 128(%rsp), %xmm14\n  movaps 144(%rsp), %xmm15\n"
  "  movq 160(%rsp), %rbx\n  movq 168(%rsp), %rbp\n"
  "  movq 176(%rsp), %rdi\n  movq 184(%rsp), %rsi\n"
  "  movq 192(%rsp), %r12\n  movq 200(%rsp), %r13\n"
  "  movq 208(%rsp), %r14\n  movq 216(%rsp), %r15\n"
  "  addq $264, %rsp\n"
  "  ret\n"
  ".globl " JYT_FIBER_SYM(jyt_fiber_trampoline) "\n"
  JYT_FIBER_SYM(jyt_fiber_trampoline) ":\n"
  "  subq $32, %rsp\n  movq %rbx, %rcx\n  call " JYT_FIBER_SYM(jyt_fiber_entry_c) "\n  ud2\n");
#elif defined(__aarch64__)
/* Saves the callee-saved registers (x19-x30, d8-d15) on the current stack, stores sp, loads the other stack and restores its registers. A new fiber's frame returns into the trampoline with x19 = the fiber. */
__asm__(
  ".text\n.p2align 2\n"
  ".globl " JYT_FIBER_SYM(jyt_fiber_switch) "\n" JYT_FIBER_HIDE(jyt_fiber_switch)
  JYT_FIBER_SYM(jyt_fiber_switch) ":\n"
  "  sub sp, sp, #160\n"
  "  stp x19, x20, [sp, #0]\n  stp x21, x22, [sp, #16]\n  stp x23, x24, [sp, #32]\n  stp x25, x26, [sp, #48]\n"
  "  stp x27, x28, [sp, #64]\n  stp x29, x30, [sp, #80]\n  stp d8, d9, [sp, #96]\n  stp d10, d11, [sp, #112]\n"
  "  stp d12, d13, [sp, #128]\n  stp d14, d15, [sp, #144]\n"
  "  mov x2, sp\n  str x2, [x0]\n  mov sp, x1\n"
  "  ldp x19, x20, [sp, #0]\n  ldp x21, x22, [sp, #16]\n  ldp x23, x24, [sp, #32]\n  ldp x25, x26, [sp, #48]\n"
  "  ldp x27, x28, [sp, #64]\n  ldp x29, x30, [sp, #80]\n  ldp d8, d9, [sp, #96]\n  ldp d10, d11, [sp, #112]\n"
  "  ldp d12, d13, [sp, #128]\n  ldp d14, d15, [sp, #144]\n"
  "  add sp, sp, #160\n  ret\n"
  ".globl " JYT_FIBER_SYM(jyt_fiber_trampoline) "\n" JYT_FIBER_HIDE(jyt_fiber_trampoline)
  JYT_FIBER_SYM(jyt_fiber_trampoline) ":\n"
  "  mov x0, x19\n  bl " JYT_FIBER_SYM(jyt_fiber_entry_c) "\n  brk #1\n");
#elif defined(__x86_64__)
/* Saves rbp, rbx, r12-r15 and the SSE/x87 control words, stores rsp, loads the other stack and restores its registers. A new fiber's frame returns into the trampoline with rbx = the fiber. */
__asm__(
  ".text\n.p2align 4\n"
  ".globl " JYT_FIBER_SYM(jyt_fiber_switch) "\n" JYT_FIBER_HIDE(jyt_fiber_switch)
  JYT_FIBER_SYM(jyt_fiber_switch) ":\n"
  "  pushq %rbp\n  pushq %rbx\n  pushq %r12\n  pushq %r13\n  pushq %r14\n  pushq %r15\n"
  "  subq $8, %rsp\n  stmxcsr (%rsp)\n  fnstcw 4(%rsp)\n"
  "  movq %rsp, (%rdi)\n  movq %rsi, %rsp\n"
  "  ldmxcsr (%rsp)\n  fldcw 4(%rsp)\n  addq $8, %rsp\n"
  "  popq %r15\n  popq %r14\n  popq %r13\n  popq %r12\n  popq %rbx\n  popq %rbp\n  ret\n"
  ".globl " JYT_FIBER_SYM(jyt_fiber_trampoline) "\n" JYT_FIBER_HIDE(jyt_fiber_trampoline)
  JYT_FIBER_SYM(jyt_fiber_trampoline) ":\n"
  "  movq %rbx, %rdi\n  call " JYT_FIBER_SYM(jyt_fiber_entry_c) "\n  ud2\n");
#endif
#endif

static size_t jyt_fiber_page_size(void) {
#if defined(_WIN32)
  return 4096u;
#else
  long p = sysconf(_SC_PAGESIZE);
  return p > 0 ? (size_t)p : 4096u;
#endif
}

static unsigned long long jyt_fiber_clock_ns(void) {
#if defined(__APPLE__)
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#elif defined(_WIN32)
  JytWinI64 freq = jyt_win_clock_frequency();
  JytWinI64 now = jyt_win_clock_now();
  if (freq <= 0) return 0ULL;
  return (unsigned long long)((now / freq) * 1000000000LL + ((now % freq) * 1000000000LL) / freq);
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (unsigned long long)ts.tv_sec * 1000000000ULL + (unsigned long long)ts.tv_nsec;
#endif
}

static int jyt_fibers_enabled(void) {
#if JYT_FIBERS_SUPPORTED
  if (jyt_fibers_disabled < 0) {
    const char *env = jyt_test_hook_getenv("JYT_SLEEP_FIBERS");
    /* Demand-paged virtual fiber stack: 512 KB default (1 MB under ASan/TSan), clamped 256 KB..1024 KB. */
#if JYT_FIBER_TSAN || defined(__SANITIZE_ADDRESS__)
    size_t bytes = (size_t)JYT_FIBER_STACK_MAX_KB << 10;
#else
    size_t bytes = (size_t)JYT_FIBER_STACK_DEFAULT_KB << 10;
#endif
    const char *kb_env = getenv("JYT_FIBER_STACK_KB");
    if (kb_env && *kb_env) {
      long kb = strtol(kb_env, NULL, 10);
      if (kb > 0) {
        if (kb < JYT_FIBER_STACK_MIN_KB) kb = JYT_FIBER_STACK_MIN_KB;
        if (kb > JYT_FIBER_STACK_MAX_KB) kb = JYT_FIBER_STACK_MAX_KB;
        bytes = (size_t)kb << 10;
      }
    }
    size_t page = jyt_fiber_page_size();
    if (page > 0) bytes = (bytes + page - 1) & ~(page - 1);
    jyt_fiber_stack_bytes = bytes;
    jyt_fibers_disabled = (env && strcmp(env, "0") == 0) ? 1 : 0;
  }
  return jyt_fibers_disabled == 0;
#else
  return 0;
#endif
}

/* Called once on each pool worker thread, on its own stack. */
static void jyt_fiber_thread_init(void) {
  memset(&jyt_fibers, 0, sizeof(jyt_fibers));
  jyt_fibers.root.wait_fd = -1;
  pthread_mutex_init(&jyt_fibers.timer_mutex, NULL);
  jyt_fibers.timer_mutex_ready = 1;
  atomic_init(&jyt_fibers.sleep_count_atomic, 0);
  atomic_init(&jyt_fibers.earliest_stealable_wake_ns, ULLONG_MAX);
  atomic_init(&jyt_fibers.earliest_any_wake_ns, ULLONG_MAX);
  atomic_init(&jyt_fibers.local_ready_hint, 0);
  if (!jyt_fibers_enabled()) return;
  jyt_fibers.current = &jyt_fibers.root;
#if JYT_FIBER_TSAN
  jyt_fibers.root.tsan = __tsan_get_current_fiber();
#endif
  jyt_fibers.ready = 1;
}

static void jyt_fiber_destroy(JytFiber *f) {
  if (!f || !f->stack) return;
#if JYT_FIBER_TSAN
  if (f->tsan) __tsan_destroy_fiber(f->tsan);
#endif
#if defined(_WIN32)
  (void)VirtualFree(f->stack, 0, JYT_WIN_MEM_RELEASE);
#else
  munmap(f->stack, f->stack_bytes);
#endif
}

/* Thread end, on the root fiber, with no turn parked. */
static void jyt_fiber_thread_finish(void) {
  while (jyt_fibers.free) {
    JytFiber *f = jyt_fibers.free;
    jyt_fibers.free = f->next;
    if (f != &jyt_fibers.root) jyt_fiber_destroy(f);
  }
  jyt_fibers.free_count = 0;
  /* Normal termination has no parked turns. The per-worker pointer array is
   * independent of the fiber stacks (which are reclaimed above). */
  free(jyt_fibers.sleep_heap);
  jyt_fibers.sleep_heap = NULL;
  jyt_fibers.sleep_count = jyt_fibers.sleep_capacity = 0;
  atomic_store_explicit(&jyt_fibers.sleep_count_atomic, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_fibers.earliest_stealable_wake_ns, ULLONG_MAX, memory_order_relaxed);
  atomic_store_explicit(&jyt_fibers.earliest_any_wake_ns, ULLONG_MAX, memory_order_relaxed);
  jyt_fibers.preempt_head = jyt_fibers.preempt_tail = NULL;
  jyt_fibers.io_ready_head = jyt_fibers.io_ready_tail = NULL;
  atomic_store_explicit(&jyt_fibers.local_ready_hint, 0, memory_order_relaxed);
  if (jyt_fibers.timer_mutex_ready) {
    pthread_mutex_destroy(&jyt_fibers.timer_mutex);
    jyt_fibers.timer_mutex_ready = 0;
  }
#if !defined(_WIN32)
  if (jyt_fibers.chunk_left) munmap(jyt_fibers.chunk, (jyt_fiber_stack_bytes + jyt_fiber_page_size()) * jyt_fibers.chunk_left);
#endif
  jyt_fibers.chunk = NULL;
  jyt_fibers.chunk_left = 0;
  jyt_fibers.ready = 0;
}

static JytFiber *jyt_fiber_new(void) {
#if JYT_FIBERS_SUPPORTED
  size_t page = jyt_fiber_page_size();
  size_t bytes = jyt_fiber_stack_bytes + page;
#if defined(_WIN32)
  void *mem = VirtualAlloc(NULL, bytes, JYT_WIN_MEM_RESERVE | JYT_WIN_MEM_COMMIT, JYT_WIN_PAGE_READWRITE);
  if (!mem) return NULL;
  unsigned long old_prot = 0;
  if (!VirtualProtect(mem, page, JYT_WIN_PAGE_READWRITE | JYT_WIN_PAGE_GUARD, &old_prot)) {
    (void)VirtualFree(mem, 0, JYT_WIN_MEM_RELEASE);
    return NULL;
  }
#else
  if (!jyt_fibers.chunk_left) {
    /* Stacks are mapped JYT_FIBER_CHUNK at a time: every mmap takes the process-wide VM lock, and a burst of sleepers otherwise queues on it. Each stack is still unmapped on its own. */
    int flags = MAP_PRIVATE | MAP_ANON;
#if defined(MAP_NORESERVE)
    flags |= MAP_NORESERVE;
#endif
    void *chunk = mmap(NULL, bytes * JYT_FIBER_CHUNK, PROT_READ | PROT_WRITE, flags, -1, 0);
    if (chunk == MAP_FAILED) return NULL;
    jyt_fibers.chunk = (char *)chunk;
    jyt_fibers.chunk_left = JYT_FIBER_CHUNK;
  }
  void *mem = jyt_fibers.chunk;
  jyt_fibers.chunk += bytes;
  jyt_fibers.chunk_left--;
  if (mprotect(mem, page, PROT_NONE) != 0) { munmap(mem, bytes); return NULL; }
#endif
  /* The fiber record lives at the top of its own stack. */
  uintptr_t top = ((uintptr_t)mem + bytes - sizeof(JytFiber)) & ~(uintptr_t)63;
  JytFiber *f = (JytFiber *)top;
  memset(f, 0, sizeof(*f));
  f->wait_fd = -1;
  f->io_deadline_ns = ULLONG_MAX;
  f->stack = mem;
  f->stack_bytes = bytes;
  uintptr_t sp = (top - 64) & ~(uintptr_t)15;
#if defined(_WIN32) && (defined(__x86_64__) || defined(_M_X64))
  sp -= 8; ((uintptr_t *)sp)[0] = (uintptr_t)&jyt_fiber_trampoline;
  sp -= 264;
  memset((void *)sp, 0, 264);
  *(uintptr_t *)(sp + 160) = (uintptr_t)f;                      /* rbx */
  *(uint32_t *)(sp + 224) = 0x1F80u;                            /* mxcsr */
  *(uint16_t *)(sp + 228) = 0x037Fu;                            /* x87 cw */
  *(uintptr_t *)(sp + 232) = (uintptr_t)mem + bytes;            /* TIB StackBase */
  *(uintptr_t *)(sp + 240) = (uintptr_t)mem + page;             /* TIB StackLimit */
  *(uintptr_t *)(sp + 248) = (uintptr_t)mem;                    /* TIB DeallocationStack */
#elif defined(__aarch64__)
  sp -= 160;
  memset((void *)sp, 0, 160);
  ((uintptr_t *)sp)[0] = (uintptr_t)f;                          /* x19 */
  ((uintptr_t *)sp)[11] = (uintptr_t)&jyt_fiber_trampoline;     /* x30 */
#elif defined(__x86_64__)
  /* After `ret` pops the trampoline, rsp is 16-byte aligned, as the trampoline's call needs. */
  sp -= 8;  ((uintptr_t *)sp)[0] = (uintptr_t)&jyt_fiber_trampoline;
  sp -= 8;  ((uintptr_t *)sp)[0] = 0;                           /* rbp */
  sp -= 8;  ((uintptr_t *)sp)[0] = (uintptr_t)f;                /* rbx */
  sp -= 32; memset((void *)sp, 0, 32);                          /* r12-r15 */
  sp -= 8;  ((uint32_t *)sp)[0] = 0x1F80u; ((uint16_t *)sp)[2] = 0x037Fu;
#endif
  f->sp = (void *)sp;
#if JYT_FIBER_TSAN
  f->tsan = __tsan_create_fiber(0);
#endif
  return f;
#else
  return NULL;
#endif
}

static void jyt_fiber_advise_free(JytFiber *f) {
#if JYT_FIBERS_SUPPORTED && (defined(_WIN32) || defined(MADV_FREE) || defined(MADV_DONTNEED))
  if (!f || !f->stack || f == &jyt_fibers.root) return;
  size_t page = jyt_fiber_page_size();
  if (page == 0u) return;
  uintptr_t low = (uintptr_t)f->stack + page;
  uintptr_t sp_page = (uintptr_t)f->sp & ~(page - 1u);
  if (sp_page > low) {
#if defined(_WIN32)
    (void)VirtualAlloc((void *)low, (size_t)(sp_page - low), JYT_WIN_MEM_RESET, JYT_WIN_PAGE_READWRITE);
#elif defined(MADV_FREE)
    (void)madvise((void *)low, (size_t)(sp_page - low), MADV_FREE);
#else
    (void)madvise((void *)low, (size_t)(sp_page - low), MADV_DONTNEED);
#endif
  }
#else
  (void)f;
#endif
}

static void jyt_netpoller_arm(JytFiber *f);

__attribute__((noinline)) static void jyt_fiber_post_switch(void) {
  __asm__ __volatile__("" ::: "memory");
  JytFiber *left = jyt_fibers.just_left;
  if (left) {
    jyt_fibers.just_left = NULL;
    jyt_fiber_advise_free(left);
    atomic_store_explicit(&left->parked, 1, memory_order_release);
    if (left->io_pending_arm) {
      left->io_pending_arm = 0;
      jyt_netpoller_arm(left);
    }
  }
}

__attribute__((noinline)) static void jyt_fiber_switch_to(JytFiber *from, JytFiber *to) {
#if JYT_FIBERS_SUPPORTED
  jyt_fibers.current = to;
  /* A fiber stack begins with one guard page; scale reserve to the stack size. */
  jyt_safepoint_stack_switch_for_fiber(to->stack, to->stack_bytes);
#if JYT_FIBER_TSAN
  __tsan_switch_to_fiber(to->tsan, 0);
#endif
  jyt_fiber_switch(&from->sp, to->sp);
  jyt_fiber_post_switch();
#else
  (void)from; (void)to;
#endif
}

__attribute__((noinline)) static void jyt_fiber_clean_turn_state(void) {
  __asm__ __volatile__("" ::: "memory");
  jyt_current_actor = NULL;
  jyt_current_actor_exited = 0;
  memset(&jyt_turn, 0, sizeof(jyt_turn));
  jyt_runtime_error_silence_depth = 0;
  memset(&jyt_thread_errors, 0, sizeof(jyt_thread_errors));
  jyt_region_fiber_clean();
  jyt_unit_deadline_clear_current();
}

static void jyt_fiber_save_turn_state(JytFiber *f) {
  f->actor = jyt_current_actor;
  f->actor_exited = jyt_current_actor_exited;
  f->turn = jyt_turn;
  f->silence_depth = jyt_runtime_error_silence_depth;
  f->errors = jyt_thread_errors;
  f->region = jyt_region_fiber_save();
  f->deadline = jyt_unit_deadline_park();
  size_t widx = jyt_current_worker_index;
  if (widx < jyt_worker_pool.thread_count && jyt_worker_pool.starts) {
    atomic_store_explicit(&jyt_worker_pool.starts[widx].running_actor, NULL, memory_order_release);
  }
}

/* noinline + barrier: a migrated fiber resumes on a different OS thread, so TLS addresses MUST be computed freshly here. */
__attribute__((noinline)) static void jyt_fiber_restore_turn_state(JytFiber *f) {
  __asm__ __volatile__("" ::: "memory");
  jyt_current_actor = f->actor;
  jyt_current_actor_exited = f->actor_exited;
  jyt_turn = f->turn;
  jyt_runtime_error_silence_depth = f->silence_depth;
  jyt_thread_errors = f->errors;
  jyt_region_fiber_restore(f->region);
  f->region = NULL;
  jyt_unit_deadline_resume(f->deadline);
  f->deadline = NULL;
  size_t widx = jyt_current_worker_index;
  if (widx < jyt_worker_pool.thread_count && jyt_worker_pool.starts) {
    atomic_store_explicit(&jyt_worker_pool.starts[widx].running_actor, f->actor, memory_order_release);
  }
}

__attribute__((noinline)) static void jyt_fiber_set_errno_reload(int err) {
  __asm__ __volatile__("" ::: "memory");
  errno = err;
}

/* The min-heap has exact nanosecond deadlines, unlike a coarse timer bucket.
 * Ties are stable: a later sleeper cannot overtake an earlier one. */
static int jyt_fiber_timer_before(const JytFiber *a, const JytFiber *b) {
  return a->wake_ns < b->wake_ns ||
         (a->wake_ns == b->wake_ns && a->wake_order < b->wake_order);
}

static void jyt_fiber_timer_sync_locked(JytFiberThread *ft) {
  atomic_store_explicit(&ft->sleep_count_atomic, ft->sleep_count, memory_order_release);
  unsigned long long any_wake = ft->sleep_count != 0 ? ft->sleep_heap[0]->wake_ns : ULLONG_MAX;
  unsigned long long steal_wake = ULLONG_MAX;
  if (ft->sleep_count != 0) {
    JytFiber *top = ft->sleep_heap[0];
    if (top->stack != NULL && top->wait_fd < 0) {
      steal_wake = top->wake_ns;
    } else {
      for (size_t i = 1; i < ft->sleep_count; i++) {
        JytFiber *cand = ft->sleep_heap[i];
        if (cand->stack != NULL && cand->wait_fd < 0 && cand->wake_ns < steal_wake) {
          steal_wake = cand->wake_ns;
        }
      }
    }
  }
  atomic_store_explicit(&ft->earliest_any_wake_ns, any_wake, memory_order_release);
  atomic_store_explicit(&ft->earliest_stealable_wake_ns, steal_wake, memory_order_release);
  if (ft->bound_slot) {
    atomic_store_explicit(&ft->bound_slot->earliest_any_wake_ns, any_wake, memory_order_release);
    atomic_store_explicit(&ft->bound_slot->earliest_stealable_wake_ns, steal_wake, memory_order_release);
  }
}

static int jyt_fiber_timer_reserve(void) {
  pthread_mutex_lock(&jyt_fibers.timer_mutex);
  if (jyt_fibers.sleep_count < jyt_fibers.sleep_capacity) {
    pthread_mutex_unlock(&jyt_fibers.timer_mutex);
    return 1;
  }
  size_t capacity = jyt_fibers.sleep_capacity ? jyt_fibers.sleep_capacity * 2 : 32;
  if (capacity < jyt_fibers.sleep_capacity || capacity > SIZE_MAX / sizeof(JytFiber *)) {
    pthread_mutex_unlock(&jyt_fibers.timer_mutex);
    return 0;
  }
  JytFiber **storage = (JytFiber **)realloc(jyt_fibers.sleep_heap, capacity * sizeof(JytFiber *));
  if (!storage) {
    pthread_mutex_unlock(&jyt_fibers.timer_mutex);
    return 0; /* caller retains the normal worker-handoff fallback */
  }
  jyt_fibers.sleep_heap = storage;
  jyt_fibers.sleep_capacity = capacity;
  pthread_mutex_unlock(&jyt_fibers.timer_mutex);
  return 1;
}

static void jyt_fiber_timer_sift_down_locked(JytFiberThread *ft, size_t at, JytFiber *item) {
  for (;;) {
    size_t left = at * 2 + 1;
    if (left >= ft->sleep_count) break;
    size_t smaller = left;
    if (left + 1 < ft->sleep_count &&
        jyt_fiber_timer_before(ft->sleep_heap[left + 1], ft->sleep_heap[left])) smaller++;
    if (!jyt_fiber_timer_before(ft->sleep_heap[smaller], item)) break;
    ft->sleep_heap[at] = ft->sleep_heap[smaller];
    ft->sleep_heap[at]->heap_index = at;
    at = smaller;
  }
  ft->sleep_heap[at] = item;
  item->heap_index = at;
}

static JytFiber *jyt_fiber_timer_remove_at_locked(JytFiberThread *ft, size_t at) {
  if (at >= ft->sleep_count) return NULL;
  JytFiber *removed = ft->sleep_heap[at];
  removed->in_timer_heap = 0;
  if (removed->timer_counted_stealable) {
    removed->timer_counted_stealable = 0;
    atomic_fetch_sub_explicit(&jyt_worker_pool.stealable_sleepers, 1, memory_order_release);
  }
  JytFiber *last = ft->sleep_heap[--ft->sleep_count];
  if (at < ft->sleep_count) {
    if (at > 0 && jyt_fiber_timer_before(last, ft->sleep_heap[(at - 1) / 2])) {
      while (at != 0) {
        size_t parent = (at - 1) / 2;
        if (!jyt_fiber_timer_before(last, ft->sleep_heap[parent])) break;
        ft->sleep_heap[at] = ft->sleep_heap[parent];
        ft->sleep_heap[at]->heap_index = at;
        at = parent;
      }
      ft->sleep_heap[at] = last;
      last->heap_index = at;
    } else {
      jyt_fiber_timer_sift_down_locked(ft, at, last);
    }
  }
  jyt_fiber_timer_sync_locked(ft);
  return removed;
}

/* Caller has reserved capacity BEFORE parking the current actor; insertion
 * cannot fail after a suspended turn loses its worker slot. */
static unsigned long long jyt_fiber_timer_push(JytFiber *fiber) {
  pthread_mutex_lock(&jyt_fibers.timer_mutex);
  size_t at = jyt_fibers.sleep_count++;
  unsigned long long comparisons = 0;
  while (at != 0) {
    size_t parent = (at - 1) / 2;
    comparisons++;
    if (!jyt_fiber_timer_before(fiber, jyt_fibers.sleep_heap[parent])) break;
    jyt_fibers.sleep_heap[at] = jyt_fibers.sleep_heap[parent];
    jyt_fibers.sleep_heap[at]->heap_index = at;
    at = parent;
  }
  jyt_fibers.sleep_heap[at] = fiber;
  fiber->heap_index = at;
  fiber->in_timer_heap = 1;
  if (fiber->stack != NULL && fiber->wait_fd < 0) {
    fiber->timer_counted_stealable = 1;
    atomic_fetch_add_explicit(&jyt_worker_pool.stealable_sleepers, 1, memory_order_release);
  } else {
    fiber->timer_counted_stealable = 0;
  }
  jyt_fiber_timer_sync_locked(&jyt_fibers);
  pthread_mutex_unlock(&jyt_fibers.timer_mutex);
  return comparisons;
}

static JytFiber *jyt_fiber_timer_pop_if_due(int require_due) {
  pthread_mutex_lock(&jyt_fibers.timer_mutex);
  if (jyt_fibers.sleep_count == 0) {
    pthread_mutex_unlock(&jyt_fibers.timer_mutex);
    return NULL;
  }
  if (require_due && jyt_fibers.sleep_heap[0]->wake_ns > jyt_fiber_clock_ns()) {
    pthread_mutex_unlock(&jyt_fibers.timer_mutex);
    return NULL;
  }
  JytFiber *due = jyt_fiber_timer_remove_at_locked(&jyt_fibers, 0);
  pthread_mutex_unlock(&jyt_fibers.timer_mutex);
  return due;
}

static int jyt_fiber_earliest_wake(unsigned long long *out_wake) {
  unsigned long long wake = atomic_load_explicit(&jyt_fibers.earliest_any_wake_ns, memory_order_acquire);
  if (wake == ULLONG_MAX) return 0;
  *out_wake = wake;
  return 1;
}

/* ---- Global shared netpoller (kqueue / epoll / Windows WSAPoll+IOCP) ------
   All socket-parked actor fibers register in one process-wide netpoller keyed by fd with monotonic
   generation tokens (preventing EV_ONESHOT/close ABA races). Any idle worker polls OS readiness and
   enqueues woken fibers onto the global ready queue, allowing seamless cross-thread fiber migration. */

static size_t jyt_netpoller_hash_fd(int fd) {
  uint32_t x = (uint32_t)fd * 2654435761u;
  return (size_t)(x ^ (x >> 16));
}

static JytNetpollSlot *jyt_netpoller_slot_find_locked(int fd) {
  if (!jyt_netpoller.slots || jyt_netpoller.slot_cap == 0 || fd < 0) return NULL;
  size_t mask = jyt_netpoller.slot_cap - 1;
  size_t idx = jyt_netpoller_hash_fd(fd) & mask;
  for (size_t n = 0; n < jyt_netpoller.slot_cap; n++) {
    JytNetpollSlot *s = &jyt_netpoller.slots[idx];
    if (s->fd == fd) return s;
    if (s->fd == -1) return NULL;
    idx = (idx + 1) & mask;
  }
  return NULL;
}

static JytNetpollSlot *jyt_netpoller_slot_ensure_locked(int fd) {
  JytNetpollSlot *existing = jyt_netpoller_slot_find_locked(fd);
  if (existing) return existing;
  if (jyt_netpoller.slot_cap == 0 || (jyt_netpoller.slot_used + 1) * 4 >= jyt_netpoller.slot_cap * 3) {
    size_t new_cap = jyt_netpoller.slot_cap ? jyt_netpoller.slot_cap * 2 : 64;
    JytNetpollSlot *next = (JytNetpollSlot *)malloc(new_cap * sizeof(JytNetpollSlot));
    if (!next) return NULL;
    for (size_t i = 0; i < new_cap; i++) {
      next[i].fd = -1;
      next[i].rd_token = 0;
      next[i].wr_token = 0;
      next[i].rd_head = next[i].rd_tail = NULL;
      next[i].wr_head = next[i].wr_tail = NULL;
    }
    size_t live = 0;
    size_t mask = new_cap - 1;
    for (size_t i = 0; i < jyt_netpoller.slot_cap; i++) {
      JytNetpollSlot *old = &jyt_netpoller.slots[i];
      if (old->fd < 0 || (!old->rd_head && !old->wr_head)) continue;
      size_t idx = jyt_netpoller_hash_fd(old->fd) & mask;
      while (next[idx].fd >= 0) idx = (idx + 1) & mask;
      next[idx] = *old;
      live++;
    }
    free(jyt_netpoller.slots);
    jyt_netpoller.slots = next;
    jyt_netpoller.slot_cap = new_cap;
    jyt_netpoller.slot_used = live;
  }
  size_t mask = jyt_netpoller.slot_cap - 1;
  size_t idx = jyt_netpoller_hash_fd(fd) & mask;
  JytNetpollSlot *tomb = NULL;
  for (;;) {
    JytNetpollSlot *s = &jyt_netpoller.slots[idx];
    if (s->fd == -1) {
      if (tomb) s = tomb;
      else jyt_netpoller.slot_used++;
      s->fd = fd;
      s->rd_token = 0;
      s->wr_token = 0;
      s->rd_head = s->rd_tail = NULL;
      s->wr_head = s->wr_tail = NULL;
      return s;
    }
    if (s->fd == -2 && !tomb) tomb = s;
    idx = (idx + 1) & mask;
  }
}

static int jyt_netpoller_deadline_before(const JytFiber *a, const JytFiber *b) {
  return a->io_deadline_ns < b->io_deadline_ns ||
         (a->io_deadline_ns == b->io_deadline_ns && a->io_deadline_order < b->io_deadline_order);
}

static void jyt_netpoller_deadline_sync_locked(void) {
  unsigned long long earliest = jyt_netpoller.deadline_count != 0
      ? jyt_netpoller.deadline_heap[0]->io_deadline_ns
      : ULLONG_MAX;
  atomic_store_explicit(&jyt_netpoller.earliest_deadline_ns, earliest, memory_order_seq_cst);
}

static void jyt_netpoller_deadline_sift_down_locked(size_t at, JytFiber *item) {
  for (;;) {
    size_t left = at * 2 + 1;
    if (left >= jyt_netpoller.deadline_count) break;
    size_t smaller = left;
    if (left + 1 < jyt_netpoller.deadline_count &&
        jyt_netpoller_deadline_before(jyt_netpoller.deadline_heap[left + 1], jyt_netpoller.deadline_heap[left])) {
      smaller++;
    }
    if (!jyt_netpoller_deadline_before(jyt_netpoller.deadline_heap[smaller], item)) break;
    jyt_netpoller.deadline_heap[at] = jyt_netpoller.deadline_heap[smaller];
    jyt_netpoller.deadline_heap[at]->io_heap_index = at;
    at = smaller;
  }
  jyt_netpoller.deadline_heap[at] = item;
  item->io_heap_index = at;
}

static int jyt_netpoller_deadline_push_locked(JytFiber *f) {
  if (jyt_netpoller.deadline_count == jyt_netpoller.deadline_cap) {
    size_t cap = jyt_netpoller.deadline_cap ? jyt_netpoller.deadline_cap * 2 : 32;
    if (cap < jyt_netpoller.deadline_cap || cap > SIZE_MAX / sizeof(JytFiber *)) return 0;
    JytFiber **next = (JytFiber **)realloc(jyt_netpoller.deadline_heap, cap * sizeof(JytFiber *));
    if (!next) return 0;
    jyt_netpoller.deadline_heap = next;
    jyt_netpoller.deadline_cap = cap;
  }
  f->io_deadline_order = jyt_netpoller.next_deadline_order++;
  size_t at = jyt_netpoller.deadline_count++;
  while (at != 0) {
    size_t parent = (at - 1) / 2;
    if (!jyt_netpoller_deadline_before(f, jyt_netpoller.deadline_heap[parent])) break;
    jyt_netpoller.deadline_heap[at] = jyt_netpoller.deadline_heap[parent];
    jyt_netpoller.deadline_heap[at]->io_heap_index = at;
    at = parent;
  }
  jyt_netpoller.deadline_heap[at] = f;
  f->io_heap_index = at;
  f->in_io_deadline_heap = 1;
  jyt_netpoller_deadline_sync_locked();
  return 1;
}

static void jyt_netpoller_deadline_remove_locked(JytFiber *f) {
  if (!f || !f->in_io_deadline_heap || jyt_netpoller.deadline_count == 0) return;
  size_t at = f->io_heap_index;
  f->in_io_deadline_heap = 0;
  if (at >= jyt_netpoller.deadline_count) return;
  JytFiber *last = jyt_netpoller.deadline_heap[--jyt_netpoller.deadline_count];
  if (at < jyt_netpoller.deadline_count) {
    if (at > 0 && jyt_netpoller_deadline_before(last, jyt_netpoller.deadline_heap[(at - 1) / 2])) {
      while (at != 0) {
        size_t parent = (at - 1) / 2;
        if (!jyt_netpoller_deadline_before(last, jyt_netpoller.deadline_heap[parent])) break;
        jyt_netpoller.deadline_heap[at] = jyt_netpoller.deadline_heap[parent];
        jyt_netpoller.deadline_heap[at]->io_heap_index = at;
        at = parent;
      }
      jyt_netpoller.deadline_heap[at] = last;
      last->io_heap_index = at;
    } else {
      jyt_netpoller_deadline_sift_down_locked(at, last);
    }
  }
  jyt_netpoller_deadline_sync_locked();
}

static int jyt_netpoller_ensure(void) {
  if (atomic_load_explicit(&jyt_netpoller.poll_fd, memory_order_acquire) >= 0) return 1;
  pthread_mutex_lock(&jyt_netpoller.mutex);
  if (jyt_netpoller.initialized) {
    int ok = atomic_load_explicit(&jyt_netpoller.poll_fd, memory_order_relaxed) >= 0;
    pthread_mutex_unlock(&jyt_netpoller.mutex);
    return ok;
  }
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  int q = kqueue();
  if (q < 0) { pthread_mutex_unlock(&jyt_netpoller.mutex); return 0; }
  (void)fcntl(q, F_SETFD, FD_CLOEXEC);
  struct kevent kev;
  EV_SET(&kev, 1, EVFILT_USER, EV_ADD | EV_CLEAR, 0, 0, NULL);
  if (kevent(q, &kev, 1, NULL, 0, NULL) != 0) {
    close(q);
    pthread_mutex_unlock(&jyt_netpoller.mutex);
    return 0;
  }
  atomic_store_explicit(&jyt_netpoller.poll_fd, q, memory_order_release);
  jyt_netpoller.initialized = 1;
  pthread_mutex_unlock(&jyt_netpoller.mutex);
  return 1;
#elif defined(__linux__)
  int ep = epoll_create1(EPOLL_CLOEXEC);
  if (ep < 0) { pthread_mutex_unlock(&jyt_netpoller.mutex); return 0; }
  int wfd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  if (wfd < 0) { close(ep); pthread_mutex_unlock(&jyt_netpoller.mutex); return 0; }
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  ev.events = EPOLLIN;
  ev.data.u64 = 0;
  if (epoll_ctl(ep, EPOLL_CTL_ADD, wfd, &ev) != 0) {
    close(wfd);
    close(ep);
    pthread_mutex_unlock(&jyt_netpoller.mutex);
    return 0;
  }
  atomic_store_explicit(&jyt_netpoller.wake_fd, wfd, memory_order_release);
  atomic_store_explicit(&jyt_netpoller.poll_fd, ep, memory_order_release);
  jyt_netpoller.initialized = 1;
  pthread_mutex_unlock(&jyt_netpoller.mutex);
  return 1;
#elif defined(_WIN32)
  jyt_netpoller.wake_event = jyt_win_event_create(0, 0);
  (void)jyt_win_runtime_start(&jyt_netpoller.iocp, 0);
  atomic_store_explicit(&jyt_netpoller.poll_fd, 1, memory_order_release);
  jyt_netpoller.initialized = 1;
  pthread_mutex_unlock(&jyt_netpoller.mutex);
  return 1;
#else
  pthread_mutex_unlock(&jyt_netpoller.mutex);
  return 0;
#endif
}

static void jyt_netpoller_wake(void) {
  int pfd = atomic_load_explicit(&jyt_netpoller.poll_fd, memory_order_acquire);
  if (pfd < 0) return;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  struct kevent kev;
  EV_SET(&kev, 1, EVFILT_USER, 0, NOTE_TRIGGER, 0, NULL);
  (void)kevent(pfd, &kev, 1, NULL, 0, NULL);
#elif defined(__linux__)
  int wfd = atomic_load_explicit(&jyt_netpoller.wake_fd, memory_order_acquire);
  if (wfd >= 0) {
    uint64_t one = 1;
    ssize_t wr = write(wfd, &one, sizeof(one));
    (void)wr;
  }
#elif defined(_WIN32)
  if (jyt_netpoller.wake_event) (void)jyt_win_event_set(jyt_netpoller.wake_event);
  if (jyt_netpoller.iocp.completion_port) (void)jyt_win_iocp_post(&jyt_netpoller.iocp, 0, 0, NULL);
#endif
}

static void jyt_netpoller_ready_push_locked(JytFiber *f) {
  f->next = NULL;
  if (jyt_netpoller.ready_tail) jyt_netpoller.ready_tail->next = f;
  else jyt_netpoller.ready_head = f;
  jyt_netpoller.ready_tail = f;
  atomic_fetch_add_explicit(&jyt_netpoller.ready_count, 1, memory_order_seq_cst);
}

static int jyt_netpoller_kernel_arm_locked(JytNetpollSlot *slot, int fd, int want_write) {
  int pfd = atomic_load_explicit(&jyt_netpoller.poll_fd, memory_order_relaxed);
  if (pfd < 0) return 0;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  uint64_t tok = ++jyt_netpoller.next_token;
  if (tok == 0) tok = ++jyt_netpoller.next_token;
  struct kevent kev;
  EV_SET(&kev, (uintptr_t)fd, want_write ? EVFILT_WRITE : EVFILT_READ, EV_ADD | EV_ONESHOT, 0, 0, (void *)(uintptr_t)tok);
  if (kevent(pfd, &kev, 1, NULL, 0, NULL) != 0) return 0;
  if (want_write) slot->wr_token = tok;
  else slot->rd_token = tok;
  return 1;
#elif defined(__linux__)
  int had_other = (slot->rd_head != NULL || slot->wr_head != NULL);
  struct epoll_event ev;
  memset(&ev, 0, sizeof(ev));
  uint32_t events = EPOLLERR | EPOLLHUP | EPOLLONESHOT;
  if (!want_write || slot->rd_head) events |= EPOLLIN;
  if (want_write || slot->wr_head) events |= EPOLLOUT;
  ev.events = events;
  ev.data.u64 = (uint64_t)(uint32_t)fd | (1ULL << 32);
  int op = had_other ? EPOLL_CTL_MOD : EPOLL_CTL_ADD;
  if (epoll_ctl(pfd, op, fd, &ev) != 0) {
    if (op == EPOLL_CTL_ADD && errno == EEXIST) {
      if (epoll_ctl(pfd, EPOLL_CTL_MOD, fd, &ev) != 0) return 0;
    } else {
      return 0;
    }
  }
  return 1;
#elif defined(_WIN32)
  (void)slot; (void)fd; (void)want_write;
  return 1;
#else
  (void)slot; (void)fd; (void)want_write;
  return 0;
#endif
}

static void jyt_netpoller_kernel_disarm_locked(JytNetpollSlot *slot, int fd, int want_write, int kernel_del) {
  int pfd = atomic_load_explicit(&jyt_netpoller.poll_fd, memory_order_relaxed);
  if (pfd < 0) return;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  (void)slot;
  if (kernel_del) {
    struct kevent kev;
    EV_SET(&kev, (uintptr_t)fd, want_write ? EVFILT_WRITE : EVFILT_READ, EV_DELETE, 0, 0, NULL);
    (void)kevent(pfd, &kev, 1, NULL, 0, NULL);
  }
#elif defined(__linux__)
  (void)want_write; (void)kernel_del;
  if (slot && (slot->rd_head || slot->wr_head)) {
    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.events = (slot->rd_head ? EPOLLIN : 0u) | (slot->wr_head ? EPOLLOUT : 0u) | EPOLLERR | EPOLLHUP | EPOLLONESHOT;
    ev.data.u64 = (uint64_t)(uint32_t)fd | (1ULL << 32);
    (void)epoll_ctl(pfd, EPOLL_CTL_MOD, fd, &ev);
  } else {
    (void)epoll_ctl(pfd, EPOLL_CTL_DEL, fd, NULL);
  }
#else
  (void)slot; (void)fd; (void)want_write; (void)kernel_del;
#endif
}

static void jyt_netpoller_unlink_fiber_locked(JytFiber *f, int kernel_del) {
  int fd = f->wait_fd;
  int want_write = f->wait_write;
  if (fd < 0) return;
  JytNetpollSlot *slot = jyt_netpoller_slot_find_locked(fd);
  if (slot) {
    JytFiber **head = want_write ? &slot->wr_head : &slot->rd_head;
    JytFiber **tail = want_write ? &slot->wr_tail : &slot->rd_tail;
    JytFiber *prev = NULL;
    JytFiber *cur = *head;
    while (cur && cur != f) { prev = cur; cur = cur->io_slot_next; }
    if (cur == f) {
      if (prev) prev->io_slot_next = f->io_slot_next;
      else *head = f->io_slot_next;
      if (*tail == f) *tail = prev;
    }
    if (*head == NULL) {
      if (want_write) slot->wr_token = 0;
      else slot->rd_token = 0;
      jyt_netpoller_kernel_disarm_locked(slot, fd, want_write, kernel_del);
    }
    if (!slot->rd_head && !slot->wr_head) slot->fd = -2;
  }
  if (f->in_io_deadline_heap) jyt_netpoller_deadline_remove_locked(f);
  f->wait_fd = -1;
  f->io_slot_next = NULL;
  atomic_fetch_sub_explicit(&jyt_netpoller.wait_count, 1, memory_order_seq_cst);
}

static void jyt_netpoller_arm(JytFiber *f) {
  pthread_mutex_lock(&jyt_netpoller.mutex);
  if (atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire) ||
      (f->actor && atomic_load_explicit(&f->actor->force_stop, memory_order_acquire))) {
    f->wait_fd = -1;
    f->io_result = -1;
    f->io_errno = ECANCELED;
    jyt_netpoller_ready_push_locked(f);
    pthread_mutex_unlock(&jyt_netpoller.mutex);
    jyt_worker_wakep();
    return;
  }
  int fd = f->wait_fd;
  int want_write = f->wait_write;
  JytNetpollSlot *slot = jyt_netpoller_slot_ensure_locked(fd);
  if (!slot) {
    f->wait_fd = -1;
    f->io_result = -2;
    f->io_errno = 0;
    jyt_netpoller_ready_push_locked(f);
    pthread_mutex_unlock(&jyt_netpoller.mutex);
    jyt_worker_wakep();
    return;
  }
  JytFiber **head = want_write ? &slot->wr_head : &slot->rd_head;
  JytFiber **tail = want_write ? &slot->wr_tail : &slot->rd_tail;
  int had_dir = (*head != NULL);
  if (!had_dir) {
    if (!jyt_netpoller_kernel_arm_locked(slot, fd, want_write)) {
      if (!slot->rd_head && !slot->wr_head) slot->fd = -2;
      f->wait_fd = -1;
      f->io_result = -2;
      f->io_errno = 0;
      jyt_netpoller_ready_push_locked(f);
      pthread_mutex_unlock(&jyt_netpoller.mutex);
      jyt_worker_wakep();
      return;
    }
  }
  f->io_slot_next = NULL;
  if (*tail) (*tail)->io_slot_next = f;
  else *head = f;
  *tail = f;
  if (f->io_has_deadline) {
    if (!jyt_netpoller_deadline_push_locked(f)) {
      /* Unlink on OOM and fall back cleanly to poll(). */
      JytFiber *prev = NULL, *cur = *head;
      while (cur && cur != f) { prev = cur; cur = cur->io_slot_next; }
      if (cur == f) {
        if (prev) prev->io_slot_next = f->io_slot_next;
        else *head = f->io_slot_next;
        if (*tail == f) *tail = prev;
      }
      if (*head == NULL) {
        if (want_write) slot->wr_token = 0;
        else slot->rd_token = 0;
        jyt_netpoller_kernel_disarm_locked(slot, fd, want_write, 1);
      }
      if (!slot->rd_head && !slot->wr_head) slot->fd = -2;
      f->wait_fd = -1;
      f->io_result = -2;
      f->io_errno = 0;
      jyt_netpoller_ready_push_locked(f);
      pthread_mutex_unlock(&jyt_netpoller.mutex);
      jyt_worker_wakep();
      return;
    }
  }
  atomic_fetch_add_explicit(&jyt_netpoller.wait_count, 1, memory_order_seq_cst);
  int is_polling = atomic_load_explicit(&jyt_netpoller.polling, memory_order_seq_cst);
  int wake_poller = 0;
  int wake_worker = 0;
  if (is_polling) {
#if defined(_WIN32)
    wake_poller = 1;
#else
    if (f->io_has_deadline &&
        f->io_deadline_ns < atomic_load_explicit(&jyt_netpoller.poll_wake_ns, memory_order_seq_cst)) {
      wake_poller = 1;
    }
#endif
  } else {
    wake_worker = 1;
  }
  pthread_mutex_unlock(&jyt_netpoller.mutex);
  if (wake_poller) jyt_netpoller_wake();
  if (wake_worker) jyt_worker_wakep();
}

static int jyt_netpoller_drain_list_locked(JytFiber *list, int result, int err_code) {
  int woke = 0;
  while (list) {
    JytFiber *next = list->io_slot_next;
    list->io_slot_next = NULL;
    if (list->in_io_deadline_heap) jyt_netpoller_deadline_remove_locked(list);
    list->wait_fd = -1;
    list->io_result = result;
    list->io_errno = err_code;
    atomic_fetch_sub_explicit(&jyt_netpoller.wait_count, 1, memory_order_seq_cst);
    jyt_netpoller_ready_push_locked(list);
    woke++;
    list = next;
  }
  return woke;
}

static int jyt_netpoller_expire_deadlines_locked(void) {
  if (jyt_netpoller.deadline_count == 0) return 0;
  unsigned long long now = jyt_fiber_clock_ns();
  int woke = 0;
  while (jyt_netpoller.deadline_count > 0 && jyt_netpoller.deadline_heap[0]->io_deadline_ns <= now) {
    JytFiber *f = jyt_netpoller.deadline_heap[0];
    jyt_netpoller_unlink_fiber_locked(f, 1);
    f->io_result = 0;
    f->io_errno = 0;
    jyt_netpoller_ready_push_locked(f);
    woke++;
  }
  return woke;
}

static int jyt_netpoller_poll_once(long long timeout_ns) {
  int pfd = atomic_load_explicit(&jyt_netpoller.poll_fd, memory_order_acquire);
  if (pfd < 0 || atomic_load_explicit(&jyt_netpoller.wait_count, memory_order_acquire) == 0) return 0;
  int woke = 0;
#if defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  struct kevent events[32];
  struct timespec ts;
  struct timespec *tsp = NULL;
  if (timeout_ns >= 0) {
    ts.tv_sec = (time_t)(timeout_ns / 1000000000LL);
    ts.tv_nsec = (long)(timeout_ns % 1000000000LL);
    tsp = &ts;
  }
  int n = kevent(pfd, NULL, 0, events, 32, tsp);
  pthread_mutex_lock(&jyt_netpoller.mutex);
  for (int i = 0; i < n; i++) {
    if (events[i].filter == EVFILT_USER) continue;
    int fd = (int)events[i].ident;
    uint64_t tok = (uint64_t)(uintptr_t)events[i].udata;
    JytNetpollSlot *slot = jyt_netpoller_slot_find_locked(fd);
    if (!slot) continue;
    JytFiber *ready_list = NULL;
    if (events[i].filter == EVFILT_READ) {
      if (slot->rd_head && slot->rd_token == tok) {
        ready_list = slot->rd_head;
        slot->rd_head = slot->rd_tail = NULL;
        slot->rd_token = 0;
      }
    } else if (events[i].filter == EVFILT_WRITE) {
      if (slot->wr_head && slot->wr_token == tok) {
        ready_list = slot->wr_head;
        slot->wr_head = slot->wr_tail = NULL;
        slot->wr_token = 0;
      }
    }
    if (!slot->rd_head && !slot->wr_head) slot->fd = -2;
    if (ready_list) woke += jyt_netpoller_drain_list_locked(ready_list, 1, 0);
  }
  woke += jyt_netpoller_expire_deadlines_locked();
  pthread_mutex_unlock(&jyt_netpoller.mutex);
#elif defined(__linux__)
  struct epoll_event events[32];
  int wait_ms = -1;
  if (timeout_ns == 0) wait_ms = 0;
  else if (timeout_ns > 0) {
    long long ms = (timeout_ns + 999999LL) / 1000000LL;
    wait_ms = ms > (long long)INT_MAX ? INT_MAX : (int)ms;
  }
  int n = epoll_wait(pfd, events, 32, wait_ms);
  int wfd = atomic_load_explicit(&jyt_netpoller.wake_fd, memory_order_acquire);
  pthread_mutex_lock(&jyt_netpoller.mutex);
  for (int i = 0; i < n; i++) {
    if (events[i].data.u64 == 0) {
      if (wfd >= 0) {
        uint64_t tmp;
        while (read(wfd, &tmp, sizeof(tmp)) > 0) {}
      }
      continue;
    }
    int fd = (int)(uint32_t)events[i].data.u64;
    JytNetpollSlot *slot = jyt_netpoller_slot_find_locked(fd);
    if (!slot) continue;
    uint32_t rev = events[i].events;
    JytFiber *rd_list = NULL;
    JytFiber *wr_list = NULL;
    if ((rev & (EPOLLIN | EPOLLERR | EPOLLHUP)) && slot->rd_head) {
      rd_list = slot->rd_head;
      slot->rd_head = slot->rd_tail = NULL;
      slot->rd_token = 0;
    }
    if ((rev & (EPOLLOUT | EPOLLERR | EPOLLHUP)) && slot->wr_head) {
      wr_list = slot->wr_head;
      slot->wr_head = slot->wr_tail = NULL;
      slot->wr_token = 0;
    }
    if (slot->rd_head || slot->wr_head) {
      /* EPOLLONESHOT disabled the fd; re-arm the remaining direction. */
      struct epoll_event reev;
      memset(&reev, 0, sizeof(reev));
      reev.events = (slot->rd_head ? EPOLLIN : 0u) | (slot->wr_head ? EPOLLOUT : 0u) | EPOLLERR | EPOLLHUP | EPOLLONESHOT;
      reev.data.u64 = (uint64_t)(uint32_t)fd | (1ULL << 32);
      (void)epoll_ctl(pfd, EPOLL_CTL_MOD, fd, &reev);
    } else {
      (void)epoll_ctl(pfd, EPOLL_CTL_DEL, fd, NULL);
      slot->fd = -2;
    }
    if (rd_list) woke += jyt_netpoller_drain_list_locked(rd_list, 1, 0);
    if (wr_list) woke += jyt_netpoller_drain_list_locked(wr_list, 1, 0);
  }
  woke += jyt_netpoller_expire_deadlines_locked();
  pthread_mutex_unlock(&jyt_netpoller.mutex);
#elif defined(_WIN32)
  JytWinPollFd pfds[64];
  unsigned long nfds = 0;
  pthread_mutex_lock(&jyt_netpoller.mutex);
  for (size_t i = 0; i < jyt_netpoller.slot_cap && nfds < 64; i++) {
    JytNetpollSlot *s = &jyt_netpoller.slots[i];
    if (s->fd < 0 || (!s->rd_head && !s->wr_head)) continue;
    pfds[nfds].fd = (unsigned long long)(uintptr_t)s->fd;
    pfds[nfds].events = (short)((s->rd_head ? JYT_WIN_POLLRDNORM : 0) | (s->wr_head ? JYT_WIN_POLLWRNORM : 0));
    pfds[nfds].revents = 0;
    nfds++;
  }
  pthread_mutex_unlock(&jyt_netpoller.mutex);
  int wait_ms = 0;
  if (timeout_ns < 0) wait_ms = 5;
  else if (timeout_ns > 0) {
    long long ms = (timeout_ns + 999999LL) / 1000000LL;
    wait_ms = ms > 5 ? 5 : (int)ms;
  }
  int n = nfds > 0 ? WSAPoll(pfds, nfds, wait_ms) : 0;
  pthread_mutex_lock(&jyt_netpoller.mutex);
  if (n > 0) {
    for (unsigned long i = 0; i < nfds; i++) {
      short rev = pfds[i].revents;
      if (!rev) continue;
      JytNetpollSlot *slot = jyt_netpoller_slot_find_locked((int)pfds[i].fd);
      if (!slot) continue;
      JytFiber *rd_list = NULL, *wr_list = NULL;
      if ((rev & (JYT_WIN_POLLRDNORM | JYT_WIN_POLLERR | JYT_WIN_POLLHUP | JYT_WIN_POLLNVAL)) && slot->rd_head) {
        rd_list = slot->rd_head; slot->rd_head = slot->rd_tail = NULL;
      }
      if ((rev & (JYT_WIN_POLLWRNORM | JYT_WIN_POLLERR | JYT_WIN_POLLHUP | JYT_WIN_POLLNVAL)) && slot->wr_head) {
        wr_list = slot->wr_head; slot->wr_head = slot->wr_tail = NULL;
      }
      if (!slot->rd_head && !slot->wr_head) slot->fd = -2;
      if (rd_list) woke += jyt_netpoller_drain_list_locked(rd_list, 1, 0);
      if (wr_list) woke += jyt_netpoller_drain_list_locked(wr_list, 1, 0);
    }
  }
  woke += jyt_netpoller_expire_deadlines_locked();
  pthread_mutex_unlock(&jyt_netpoller.mutex);
#else
  (void)timeout_ns;
#endif
  return woke;
}

static int jyt_netpoller_poll_nonblocking(void) {
  if (atomic_load_explicit(&jyt_netpoller.wait_count, memory_order_acquire) == 0) return 0;
  int expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&jyt_netpoller.polling, &expected, 1,
                                               memory_order_acq_rel, memory_order_relaxed)) {
    return 0;
  }
  int woke = jyt_netpoller_poll_once(0);
  atomic_store_explicit(&jyt_netpoller.polling, 0, memory_order_seq_cst);
  if (woke > 1) jyt_worker_wakep();
  return woke;
}

static JytFiber *jyt_netpoller_take_ready(void) {
  if (atomic_load_explicit(&jyt_netpoller.ready_count, memory_order_acquire) == 0) return NULL;
  pthread_mutex_lock(&jyt_netpoller.mutex);
  JytFiber *f = jyt_netpoller.ready_head;
  if (f) {
    jyt_netpoller.ready_head = f->next;
    if (!jyt_netpoller.ready_head) jyt_netpoller.ready_tail = NULL;
    f->next = NULL;
    atomic_fetch_sub_explicit(&jyt_netpoller.ready_count, 1, memory_order_seq_cst);
  }
  size_t rem = atomic_load_explicit(&jyt_netpoller.ready_count, memory_order_relaxed);
  pthread_mutex_unlock(&jyt_netpoller.mutex);
  if (f) {
    /* Acquire-sync with jyt_fiber_post_switch() release store on the parking OS thread. */
    while (atomic_load_explicit(&f->parked, memory_order_acquire) == 0) { jyt_cpu_relax(); }
    atomic_fetch_add_explicit(&jyt_netpoller.total_resumes, 1, memory_order_relaxed);
    if (jyt_current_worker_index != f->parked_worker_index) {
      atomic_fetch_add_explicit(&jyt_netpoller.cross_thread_resumes, 1, memory_order_relaxed);
    }
    if (rem > 0) jyt_worker_wakep();
  }
  return f;
}

JYT_RT_INTERNAL void jyt_netpoller_cancel_fd(int fd) {
  if (fd < 0 || atomic_load_explicit(&jyt_netpoller.wait_count, memory_order_acquire) == 0) return;
  int woke = 0;
  pthread_mutex_lock(&jyt_netpoller.mutex);
  JytNetpollSlot *slot = jyt_netpoller_slot_find_locked(fd);
  if (slot) {
    JytFiber *rd_list = slot->rd_head;
    JytFiber *wr_list = slot->wr_head;
    slot->rd_head = slot->rd_tail = NULL;
    slot->wr_head = slot->wr_tail = NULL;
    slot->rd_token = 0;
    slot->wr_token = 0;
    if (rd_list) jyt_netpoller_kernel_disarm_locked(slot, fd, 0, 1);
    if (wr_list) jyt_netpoller_kernel_disarm_locked(slot, fd, 1, 1);
    slot->fd = -2;
    if (rd_list) woke += jyt_netpoller_drain_list_locked(rd_list, -1, EBADF);
    if (wr_list) woke += jyt_netpoller_drain_list_locked(wr_list, -1, EBADF);
  }
  pthread_mutex_unlock(&jyt_netpoller.mutex);
  if (woke > 0) jyt_worker_wakep();
}

static void jyt_netpoller_cancel_actor(JytActor *actor) {
  if (!actor || atomic_load_explicit(&jyt_netpoller.wait_count, memory_order_acquire) == 0) return;
  int woke = 0;
  pthread_mutex_lock(&jyt_netpoller.mutex);
  for (size_t i = 0; i < jyt_netpoller.slot_cap; i++) {
    JytNetpollSlot *s = &jyt_netpoller.slots[i];
    if (s->fd < 0) continue;
    for (int dir = 0; dir < 2; dir++) {
      JytFiber *cur = dir == 0 ? s->rd_head : s->wr_head;
      while (cur) {
        JytFiber *next = cur->io_slot_next;
        if (cur->actor == actor) {
          jyt_netpoller_unlink_fiber_locked(cur, 1);
          cur->io_result = -1;
          cur->io_errno = ECANCELED;
          jyt_netpoller_ready_push_locked(cur);
          woke++;
        }
        cur = next;
      }
    }
  }
  pthread_mutex_unlock(&jyt_netpoller.mutex);
  if (woke > 0) jyt_worker_wakep();
}

static void jyt_netpoller_cancel_all(void) {
  int woke = 0;
  pthread_mutex_lock(&jyt_netpoller.mutex);
  for (size_t i = 0; i < jyt_netpoller.slot_cap; i++) {
    JytNetpollSlot *s = &jyt_netpoller.slots[i];
    if (s->fd < 0) continue;
    int fd = s->fd;
    JytFiber *rd_list = s->rd_head;
    JytFiber *wr_list = s->wr_head;
    s->rd_head = s->rd_tail = NULL;
    s->wr_head = s->wr_tail = NULL;
    s->rd_token = 0;
    s->wr_token = 0;
    if (rd_list) jyt_netpoller_kernel_disarm_locked(s, fd, 0, 1);
    if (wr_list) jyt_netpoller_kernel_disarm_locked(s, fd, 1, 1);
    s->fd = -2;
    if (rd_list) woke += jyt_netpoller_drain_list_locked(rd_list, -1, ECANCELED);
    if (wr_list) woke += jyt_netpoller_drain_list_locked(wr_list, -1, ECANCELED);
  }
  pthread_mutex_unlock(&jyt_netpoller.mutex);
  if (woke > 0) jyt_netpoller_wake();
}

static void jyt_netpoller_shutdown(void) {
  pthread_mutex_lock(&jyt_netpoller.mutex);
  free(jyt_netpoller.slots);
  jyt_netpoller.slots = NULL;
  jyt_netpoller.slot_cap = jyt_netpoller.slot_used = 0;
  free(jyt_netpoller.deadline_heap);
  jyt_netpoller.deadline_heap = NULL;
  jyt_netpoller.deadline_count = jyt_netpoller.deadline_cap = 0;
  atomic_store_explicit(&jyt_netpoller.earliest_deadline_ns, ULLONG_MAX, memory_order_relaxed);
  atomic_store_explicit(&jyt_netpoller.poll_wake_ns, ULLONG_MAX, memory_order_relaxed);
  jyt_netpoller.ready_head = jyt_netpoller.ready_tail = NULL;
  atomic_store_explicit(&jyt_netpoller.ready_count, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_netpoller.wait_count, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_netpoller.polling, 0, memory_order_relaxed);
#if defined(_WIN32)
  if (jyt_netpoller.wake_event) { jyt_win_handle_close(jyt_netpoller.wake_event); jyt_netpoller.wake_event = NULL; }
  jyt_win_runtime_stop(&jyt_netpoller.iocp);
  atomic_store_explicit(&jyt_netpoller.poll_fd, -1, memory_order_release);
#else
  int wfd = atomic_exchange_explicit(&jyt_netpoller.wake_fd, -1, memory_order_acq_rel);
  int pfd = atomic_exchange_explicit(&jyt_netpoller.poll_fd, -1, memory_order_acq_rel);
  if (wfd >= 0) close(wfd);
  if (pfd >= 0) close(pfd);
#endif
  jyt_netpoller.initialized = 0;
  pthread_mutex_unlock(&jyt_netpoller.mutex);
}

static void jyt_fiber_sync_ready_hint(void) {
  int has = (jyt_fibers.io_ready_head != NULL || jyt_fibers.preempt_head != NULL) ? 1 : 0;
  atomic_store_explicit(&jyt_fibers.local_ready_hint, has, memory_order_release);
}

static void jyt_fiber_io_ready_push(JytFiber *f) {
  f->next = NULL;
  if (jyt_fibers.io_ready_tail) jyt_fibers.io_ready_tail->next = f;
  else jyt_fibers.io_ready_head = f;
  jyt_fibers.io_ready_tail = f;
  jyt_fiber_sync_ready_hint();
}

static int jyt_fiber_due(void) {
  unsigned long long wake = atomic_load_explicit(&jyt_fibers.earliest_any_wake_ns, memory_order_acquire);
  return wake != ULLONG_MAX && wake <= jyt_fiber_clock_ns();
}

static int jyt_fiber_has_ready_or_due(void) {
  if (jyt_fibers.io_ready_head != NULL) return 1;
  if (atomic_load_explicit(&jyt_netpoller.ready_count, memory_order_acquire) != 0) {
    JytFiber *ready = jyt_netpoller_take_ready();
    if (ready) {
      jyt_fiber_io_ready_push(ready);
      return 1;
    }
  }
  if (atomic_load_explicit(&jyt_netpoller.wait_count, memory_order_acquire) != 0 &&
      atomic_load_explicit(&jyt_netpoller.polling, memory_order_acquire) == 0) {
    if (jyt_netpoller_poll_nonblocking() > 0) {
      JytFiber *ready = jyt_netpoller_take_ready();
      if (ready) {
        jyt_fiber_io_ready_push(ready);
        return 1;
      }
    }
  }
  return jyt_fiber_due();
}

static void jyt_worker_disarm_preempt_locked(JytWorkerStart *w, int clear_flag) {
  if (atomic_load_explicit(&w->preempt_armed, memory_order_relaxed)) {
    atomic_store_explicit(&w->preempt_armed, 0, memory_order_release);
    jyt_safepoint_preempt_disarm(w->bound_guard, w->bound_reason, clear_flag);
  }
}

static int jyt_worker_any_due_stealable_timer(size_t exclude_index) {
  size_t count = jyt_worker_pool.thread_count;
  if (count <= 1) return 0;
  if (atomic_load_explicit(&jyt_worker_pool.stealable_sleepers, memory_order_acquire) == 0) return 0;
  unsigned long long now = jyt_fiber_clock_ns();
  for (size_t i = 0; i < count; i++) {
    if (i == exclude_index) continue;
    unsigned long long wake = atomic_load_explicit(&jyt_worker_pool.starts[i].earliest_stealable_wake_ns, memory_order_acquire);
    if (wake <= now) return 1;
  }
  return 0;
}

static int jyt_worker_steal_due_timer(JytWorkerStart *w) {
  size_t count = jyt_worker_pool.thread_count;
  if (count <= 1 || !jyt_fibers.ready) return 0;
  if (atomic_load_explicit(&jyt_worker_pool.stealable_sleepers, memory_order_acquire) == 0) return 0;
  unsigned long long now = jyt_fiber_clock_ns();
  for (size_t step = 0; step < count - 1; step++) {
    size_t victim = (w->index + 1 + step) % count;
    JytWorkerStart *vw = &jyt_worker_pool.starts[victim];
    unsigned long long wake = atomic_load_explicit(&vw->earliest_stealable_wake_ns, memory_order_acquire);
    if (wake > now) continue;
    if (pthread_mutex_trylock(&vw->bind_mutex) != 0) continue;
    JytFiberThread *vft = (JytFiberThread *)vw->bound_fibers;
    JytFiber *stolen = NULL;
    if (vft && pthread_mutex_trylock(&vft->timer_mutex) == 0) {
      size_t best = SIZE_MAX;
      if (vft->sleep_count != 0) {
        JytFiber *top = vft->sleep_heap[0];
        if (top->stack != NULL && top->wait_fd < 0 && top->wake_ns <= now &&
            atomic_load_explicit(&top->parked, memory_order_acquire) == 1) {
          best = 0;
        } else {
          for (size_t i = 0; i < vft->sleep_count; i++) {
            JytFiber *cand = vft->sleep_heap[i];
            if (cand->stack != NULL && cand->wait_fd < 0 && cand->wake_ns <= now &&
                atomic_load_explicit(&cand->parked, memory_order_acquire) == 1) {
              if (best == SIZE_MAX || jyt_fiber_timer_before(cand, vft->sleep_heap[best])) best = i;
            }
          }
        }
      }
      if (best != SIZE_MAX) stolen = jyt_fiber_timer_remove_at_locked(vft, best);
      pthread_mutex_unlock(&vft->timer_mutex);
    }
    pthread_mutex_unlock(&vw->bind_mutex);
    if (stolen) {
      jyt_fiber_io_ready_push(stolen);
      if (jyt_worker_pool.stats_enabled) atomic_fetch_add_explicit(&w->steals, 1, memory_order_relaxed);
      return 1;
    }
  }
  return 0;
}

/* Unmaps spare stacks beyond the keep limit (never the root). Only called by a worker about to park: munmap stalls every thread of the process, so it stays off the path of a burst of wakeups. */
static void jyt_fiber_trim(void) {
  while (jyt_fibers.free_count > JYT_FIBER_FREE_KEEP) {
    JytFiber **link = &jyt_fibers.free;
    while (*link && *link == &jyt_fibers.root) link = &(*link)->next;
    if (!*link) break;
    JytFiber *gone = *link;
    *link = gone->next;
    jyt_fibers.free_count--;
    jyt_fiber_destroy(gone);
  }
  for (JytFiber *f = jyt_fibers.free; f; f = f->next) {
    jyt_fiber_advise_free(f);
  }
}

static void jyt_fiber_park_free(JytFiber *f) {
  f->next = jyt_fibers.free;
  jyt_fibers.free = f;
  jyt_fibers.free_count++;
}

/* From a point between turns: park the running fiber on the free list and resume the earliest ready I/O, due sleeper, or preempted fiber. */
__attribute__((noinline)) static void jyt_fiber_resume_due(void) {
  JytFiber *d = NULL;
  if (jyt_fibers.io_ready_head) {
    d = jyt_fibers.io_ready_head;
    jyt_fibers.io_ready_head = d->next;
    if (!jyt_fibers.io_ready_head) jyt_fibers.io_ready_tail = NULL;
  } else {
    d = jyt_netpoller_take_ready();
    if (!d) d = jyt_fiber_timer_pop_if_due(1);
    if (!d && jyt_fibers.preempt_head) {
      d = jyt_fibers.preempt_head;
      jyt_fibers.preempt_head = d->next;
      if (!jyt_fibers.preempt_head) jyt_fibers.preempt_tail = NULL;
    }
  }
  jyt_fiber_sync_ready_hint();
  if (!d) return;
  d->next = NULL;
  size_t widx = jyt_current_worker_index;
  if (widx < jyt_worker_pool.thread_count) {
    JytWorkerStart *w = &jyt_worker_pool.starts[widx];
    atomic_store_explicit(&w->turn_seq, atomic_load_explicit(&w->turn_seq, memory_order_relaxed) + 1u, memory_order_relaxed);
  }
  JytFiber *self = jyt_fibers.current;
  jyt_fiber_park_free(self);
  jyt_fiber_switch_to(self, d);
  jyt_fiber_clean_turn_state();
}

/* Cooperative 10 ms loop preemption: called from jyt_safepoint_slow when the monitor armed PREEMPT on this worker. */
__attribute__((noinline)) JYT_RT_INTERNAL void jyt_fiber_preempt_yield(void) {
  size_t idx = jyt_current_worker_index;
  if (idx < jyt_worker_pool.thread_count) {
    JytWorkerStart *w = &jyt_worker_pool.starts[idx];
    if (atomic_load_explicit(&w->preempt_armed, memory_order_acquire)) {
      pthread_mutex_lock(&w->bind_mutex);
      jyt_worker_disarm_preempt_locked(w, 0);
      pthread_mutex_unlock(&w->bind_mutex);
    }
  }
  if (!jyt_fibers.ready || !jyt_current_actor || jyt_turn.no_park) return;
  if (idx >= jyt_worker_pool.thread_count) return;
  if (!jyt_worker_any_work() && !jyt_fiber_has_ready_or_due() &&
      jyt_fibers.preempt_head == NULL && !jyt_worker_any_due_stealable_timer(idx)) {
    return;
  }
  JytFiber *next = jyt_fibers.free;
  if (next) {
    jyt_fibers.free = next->next;
    jyt_fibers.free_count--;
  } else {
    next = jyt_fiber_new();
    if (!next) return;
  }
  jyt_outbox_flush();
  jyt_turn_flush_inline_next();
  JytFiber *self = jyt_fibers.current;
  jyt_fiber_save_turn_state(self);
  self->next = NULL;
  if (jyt_fibers.preempt_tail) jyt_fibers.preempt_tail->next = self;
  else jyt_fibers.preempt_head = self;
  jyt_fibers.preempt_tail = self;
  jyt_fiber_sync_ready_hint();
  jyt_fiber_clean_turn_state();
  jyt_fiber_switch_to(self, next);
  jyt_fiber_restore_turn_state(self);
}

/* The sleep itself. Returns 0 when this turn cannot park (not on a worker that owns its slot, fibers off, no memory for a stack); the caller then blocks the thread as before. */
__attribute__((noinline)) JYT_RT_INTERNAL int jyt_fiber_sleep(unsigned long long duration_ns) {
  if (!jyt_fibers.ready || !jyt_current_actor || jyt_turn.no_park) return 0;
  if (jyt_current_worker_index >= jyt_worker_pool.thread_count) return 0;
  if (!jyt_fiber_timer_reserve()) return 0;
  JytFiber *next = jyt_fibers.free;
  if (next) {
    jyt_fibers.free = next->next;
    jyt_fibers.free_count--;
  } else {
    next = jyt_fiber_new();
    if (!next) return 0;
  }
  jyt_outbox_flush();
  jyt_turn_flush_inline_next();
  JytFiber *self = jyt_fibers.current;
  self->wait_fd = -1;
  self->wake_ns = jyt_fiber_clock_ns() + duration_ns;
  self->wake_order = jyt_fibers.next_sleep_order++;
  atomic_store_explicit(&self->parked, 0, memory_order_relaxed);
  jyt_fiber_save_turn_state(self);
  unsigned long long comparisons = jyt_fiber_timer_push(self);
  if (jyt_worker_pool.profile_enabled) {
    atomic_fetch_add_explicit(&jyt_scheduler_profile.fiber_timer_parks, 1, memory_order_relaxed);
    atomic_fetch_add_explicit(&jyt_scheduler_profile.fiber_timer_insert_compares, comparisons, memory_order_relaxed);
  }
  jyt_fiber_clean_turn_state();
  jyt_fibers.just_left = self;
  jyt_fiber_switch_to(self, next);
  jyt_fiber_restore_turn_state(self);
  /* Use self->actor rather than TLS jyt_current_actor: a stolen sleeper resumes on a
   * different OS thread, so a compiler-cached TLS address from before the switch is stale. */
  if (self->actor && atomic_load_explicit(&self->actor->force_stop, memory_order_acquire)) {
    jyt_unit_fail_reason(JYT_UNIT_REASON_STOPPED, 0);
  }
  return 1;
}

/* Parks the current actor turn on the global shared netpoller until `fd` is readable/writable or `timeout_ms`
 * elapses, yielding the OS worker thread immediately. Any free worker may resume this fiber on readiness.
 * Returns 1 when ready, 0 on timeout, -1 on cancel/error, or -2 when this turn cannot park (fallback to poll()). */
__attribute__((noinline)) JYT_RT_INTERNAL int jyt_fiber_wait_fd(int fd, int want_write, long timeout_ms) {
  if (fd < 0 || timeout_ms == 0) return -2;
  if (!jyt_fibers.ready || !jyt_current_actor || jyt_turn.no_park) return -2;
  if (jyt_current_worker_index >= jyt_worker_pool.thread_count) return -2;
  JytFiber *self = jyt_fibers.current;
  if (!self || self->stack == NULL) return -2; /* never migrate the root OS thread stack */
  if (!jyt_netpoller_ensure()) return -2;
  JytFiber *next = jyt_fibers.free;
  if (next) {
    jyt_fibers.free = next->next;
    jyt_fibers.free_count--;
  } else {
    next = jyt_fiber_new();
    if (!next) return -2;
  }
  jyt_outbox_flush();
  jyt_turn_flush_inline_next();
  self->wait_fd = fd;
  self->wait_write = want_write ? 1 : 0;
  self->io_result = 0;
  self->io_errno = 0;
  self->io_pending_arm = 1;
  self->io_has_deadline = timeout_ms > 0 ? 1 : 0;
  self->in_io_deadline_heap = 0;
  self->io_slot_next = NULL;
  self->parked_worker_index = jyt_current_worker_index;
  if (timeout_ms > 0) {
    unsigned long long dur_ns = (unsigned long long)timeout_ms * 1000000ULL;
    self->io_deadline_ns = jyt_fiber_clock_ns() + dur_ns;
  } else {
    self->io_deadline_ns = ULLONG_MAX;
  }
  atomic_store_explicit(&self->parked, 0, memory_order_relaxed);
  jyt_fiber_save_turn_state(self);
  jyt_fiber_clean_turn_state();
  jyt_fibers.just_left = self;
  jyt_fiber_switch_to(self, next);
  jyt_fiber_restore_turn_state(self);
  if (self->io_result < 0 && self->io_errno != 0) jyt_fiber_set_errno_reload(self->io_errno);
  /* Use self->actor rather than TLS jyt_current_actor: fiber may have migrated across OS threads. */
  if (self->actor && atomic_load_explicit(&self->actor->force_stop, memory_order_acquire)) {
    jyt_unit_fail_reason(JYT_UNIT_REASON_STOPPED, 0);
  }
  return self->io_result;
}

static int jyt_worker_slot_loop(void);

/* The slot loop returned (0: shutting down, 1: this thread no longer owns a slot). Local sleeping/ready/preempted turns (and on shutdown, any cancelled global netpoller fibers) are finished first; then the root fiber returns to the thread's main loop. */
__attribute__((noinline)) static int jyt_fiber_leave(void) {
  if (!jyt_fibers.ready) return 1;
  if (atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) {
    if (atomic_load_explicit(&jyt_netpoller.wait_count, memory_order_acquire) != 0) {
      jyt_netpoller_cancel_all();
    }
    if (jyt_fibers.io_ready_head == NULL &&
        atomic_load_explicit(&jyt_netpoller.ready_count, memory_order_acquire) != 0) {
      JytFiber *ready = jyt_netpoller_take_ready();
      if (ready) jyt_fiber_io_ready_push(ready);
    }
  }
  if (jyt_fibers.io_ready_head != NULL || jyt_fibers.preempt_head != NULL ||
      atomic_load_explicit(&jyt_fibers.sleep_count_atomic, memory_order_acquire) != 0) {
    if (jyt_fibers.io_ready_head != NULL || jyt_fibers.preempt_head != NULL || jyt_fiber_due()) {
      jyt_fiber_resume_due();
      return 0;
    }
    long long wait_ns = -1;
    unsigned long long wake = 0;
    if (jyt_fiber_earliest_wake(&wake)) {
      unsigned long long now = jyt_fiber_clock_ns();
      wait_ns = wake > now ? (long long)(wake - now) : 0;
    }
    if (wait_ns > 0) {
      struct timespec req;
      req.tv_sec = (time_t)(wait_ns / 1000000000LL);
      req.tv_nsec = (long)(wait_ns % 1000000000LL);
      while (nanosleep(&req, &req) == -1 && errno == EINTR) { }
    }
    jyt_fiber_resume_due();
    return 0;
  }
  JytFiber *self = jyt_fibers.current;
  if (self == &jyt_fibers.root) return 1;
  /* No sleeper left and this is not the root: the root is parked on the free list; hand the thread back to it. */
  JytFiber **link = &jyt_fibers.free;
  while (*link && *link != &jyt_fibers.root) link = &(*link)->next;
  if (*link) {
    *link = jyt_fibers.root.next;
    jyt_fibers.free_count--;
  }
  jyt_fiber_park_free(self);
  jyt_fiber_switch_to(self, &jyt_fibers.root);
  jyt_fiber_clean_turn_state();
  return 0;
}

__attribute__((noinline)) static void jyt_fiber_set_slot_exit_result(int result) {
  __asm__ __volatile__("" ::: "memory");
  jyt_fibers.slot_exit_result = result;
}

void jyt_fiber_entry_c(JytFiber *self) {
  (void)self;
  jyt_fiber_post_switch();
  jyt_fiber_clean_turn_state();
  for (;;) {
    int result = jyt_worker_slot_loop();
    jyt_fiber_set_slot_exit_result(result);
    (void)jyt_fiber_leave();
  }
}

/* Returns the next actor to run, parking while there is none; NULL means shut down, JYT_FIBER_DUE that a sleeping turn of this thread is due. */
__attribute__((noinline)) static JytActor *jyt_worker_find_runnable(JytWorkerStart *w) {
  size_t count = jyt_worker_pool.thread_count;
  for (;;) {
    if (atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) return NULL;
    JytActor *actor = NULL;
    if (jyt_fiber_has_ready_or_due()) actor = JYT_FIBER_DUE;
    w->tick++;
    /* Fairness: every 61st look starts at the injection queue (and cross-worker due timers) so a busy local queue cannot starve them. */
    if (!actor && w->tick % 61 == 0) {
      actor = jyt_worker_take_injection(w);
      if (!actor && count > 1 && jyt_worker_steal_due_timer(w)) actor = JYT_FIBER_DUE;
    }
    if (!actor) actor = jyt_runq_get(w);
    if (!actor) actor = jyt_worker_take_injection(w);
    if (!actor && count > 1) {
      if (!w->spinning) {
        size_t spinning = atomic_load_explicit(&jyt_worker_pool.nspinning, memory_order_relaxed);
        size_t idle = atomic_load_explicit(&jyt_worker_pool.npidle, memory_order_relaxed);
        /* Go's rule: at most half the busy workers spin, so a burst of idleness cannot turn into a burst of CPU. */
        if (2 * spinning < count - idle && spinning < jyt_worker_pool.max_spinning_workers) {
          w->spinning = 1;
          atomic_fetch_add_explicit(&jyt_worker_pool.nspinning, 1, memory_order_seq_cst);
        }
      }
      if (w->spinning) {
        jyt_worker_set_state(w, JYT_WORKER_SPINNING);
        if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.steal_probe_rounds, 1, memory_order_relaxed);
        size_t limit = w->steal_probe_limit;
        for (int round = 0; round < 4 && !actor; round++) {
          size_t first = (size_t)(jyt_worker_random_next(w) % (count - 1));
          for (size_t probe = 0; probe < limit && !actor; probe++) {
            size_t victim = (w->index + 1 + (first + probe) % (count - 1)) % count;
            actor = jyt_runq_steal(w, victim, round == 3 && atomic_load_explicit(&jyt_worker_pool.starts[victim].state, memory_order_relaxed) != JYT_WORKER_RUNNING);
          }
        }
        if (!actor) actor = jyt_worker_take_injection(w);
      }
      if (!actor && jyt_worker_steal_due_timer(w)) actor = JYT_FIBER_DUE;
    }
    if (!actor && jyt_fibers.preempt_head != NULL) actor = JYT_FIBER_DUE;
    if (actor) {
      jyt_worker_stop_spinning(w);
      jyt_worker_set_state(w, JYT_WORKER_RUNNING);
      if (jyt_worker_pool.stats_enabled && actor != JYT_FIBER_DUE) atomic_fetch_add_explicit(&w->dequeued, 1, memory_order_relaxed);
      return actor;
    }

    /* Nothing found. Announce idleness first, then stop spinning, then look once more: with seq_cst on both sides, an enqueuer either sees this worker as idle (and wakes it) or this final check sees the enqueued work. */
    pthread_mutex_lock(&jyt_worker_pool.mutex);
    if (atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) {
      pthread_mutex_unlock(&jyt_worker_pool.mutex);
      return NULL;
    }
    w->next_idle = jyt_worker_pool.idle_list;
    jyt_worker_pool.idle_list = w;
    w->idle_listed = 1;
    atomic_fetch_add_explicit(&jyt_worker_pool.npidle, 1, memory_order_seq_cst);
    pthread_mutex_unlock(&jyt_worker_pool.mutex);
    if (w->spinning) {
      w->spinning = 0;
      atomic_fetch_sub_explicit(&jyt_worker_pool.nspinning, 1, memory_order_seq_cst);
    }
    if (jyt_worker_any_work() || jyt_fiber_has_ready_or_due() || jyt_fibers.preempt_head != NULL ||
        (count > 1 && jyt_worker_any_due_stealable_timer(w->index))) {
      pthread_mutex_lock(&jyt_worker_pool.mutex);
      if (w->idle_listed) {
        JytWorkerStart **link = &jyt_worker_pool.idle_list;
        while (*link && *link != w) link = &(*link)->next_idle;
        if (*link) *link = w->next_idle;
        w->next_idle = NULL;
        w->idle_listed = 0;
        atomic_fetch_sub_explicit(&jyt_worker_pool.npidle, 1, memory_order_seq_cst);
        pthread_mutex_unlock(&jyt_worker_pool.mutex);
        continue;
      }
      /* A waker already took this worker off the idle list; its notification is on the way, so fall through and collect it. */
      pthread_mutex_unlock(&jyt_worker_pool.mutex);
    }
    if (jyt_fibers.free_count > JYT_FIBER_FREE_KEEP) jyt_fiber_trim();
    jyt_worker_set_state(w, JYT_WORKER_PARKED);
    if (jyt_worker_pool.stats_enabled) atomic_fetch_add_explicit(&jyt_worker_pool.sleep_events, 1, memory_order_relaxed);
    if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.park_events, 1, memory_order_relaxed);
    int timer_due = 0;
    int idle_collected = 0;
    int did_netpoll = 0;
    pthread_mutex_lock(&w->park_mutex);
    while (!w->notified && !atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) {
      if (jyt_fibers.io_ready_head != NULL || jyt_fibers.preempt_head != NULL ||
          atomic_load_explicit(&jyt_netpoller.ready_count, memory_order_seq_cst) != 0) {
        timer_due = 1;
        break;
      }
      if (atomic_load_explicit(&jyt_netpoller.wait_count, memory_order_seq_cst) != 0) {
        int expected_poll = 0;
        if (atomic_compare_exchange_strong_explicit(&jyt_netpoller.polling, &expected_poll, 1,
                                                    memory_order_acq_rel, memory_order_relaxed)) {
          did_netpoll = 1;
          if (w->notified || atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire) ||
              atomic_load_explicit(&jyt_netpoller.ready_count, memory_order_seq_cst) != 0) {
            atomic_store_explicit(&jyt_netpoller.polling, 0, memory_order_seq_cst);
            if (atomic_load_explicit(&jyt_netpoller.ready_count, memory_order_acquire) != 0) timer_due = 1;
            break;
          }
          if (atomic_load_explicit(&jyt_netpoller.wait_count, memory_order_seq_cst) == 0) {
            atomic_store_explicit(&jyt_netpoller.polling, 0, memory_order_seq_cst);
            continue;
          }
          unsigned long long target_wake = ULLONG_MAX;
          unsigned long long local_wake = 0;
          if (jyt_fiber_earliest_wake(&local_wake) && local_wake < target_wake) target_wake = local_wake;
          unsigned long long io_wake = atomic_load_explicit(&jyt_netpoller.earliest_deadline_ns, memory_order_seq_cst);
          if (io_wake < target_wake) target_wake = io_wake;
          atomic_store_explicit(&jyt_netpoller.poll_wake_ns, target_wake, memory_order_seq_cst);
          io_wake = atomic_load_explicit(&jyt_netpoller.earliest_deadline_ns, memory_order_seq_cst);
          if (io_wake < target_wake) {
            target_wake = io_wake;
            atomic_store_explicit(&jyt_netpoller.poll_wake_ns, target_wake, memory_order_seq_cst);
          }
          long long wait_ns = -1;
          if (target_wake != ULLONG_MAX) {
            unsigned long long now = jyt_fiber_clock_ns();
            if (target_wake <= now) {
              wait_ns = 0;
            } else {
              unsigned long long remaining = target_wake - now;
              if (remaining > 1000000ULL) remaining -= remaining / 8;
              wait_ns = (long long)remaining;
            }
          }
          w->park_poll_fd = atomic_load_explicit(&jyt_netpoller.poll_fd, memory_order_acquire);
          w->park_wake_fd = atomic_load_explicit(&jyt_netpoller.wake_fd, memory_order_acquire);
          pthread_mutex_unlock(&w->park_mutex);
          int woke = jyt_netpoller_poll_once(wait_ns);
          atomic_store_explicit(&jyt_netpoller.poll_wake_ns, ULLONG_MAX, memory_order_relaxed);
          atomic_store_explicit(&jyt_netpoller.polling, 0, memory_order_seq_cst);
          if (woke > 1) jyt_worker_wakep();
          pthread_mutex_lock(&w->park_mutex);
          w->park_poll_fd = -1;
          w->park_wake_fd = -1;
          if (jyt_fibers.io_ready_head != NULL || jyt_fiber_due() ||
              atomic_load_explicit(&jyt_netpoller.ready_count, memory_order_acquire) != 0) {
            timer_due = 1;
            break;
          }
          continue;
        }
      }
      unsigned long long wake = 0;
      if (!jyt_fiber_earliest_wake(&wake)) {
        if (!idle_collected) {
          struct timespec idle_dl;
          clock_gettime(CLOCK_REALTIME, &idle_dl);
          unsigned long long ns = (unsigned long long)idle_dl.tv_nsec + 25000000ULL;
          idle_dl.tv_sec += (time_t)(ns / 1000000000ULL);
          idle_dl.tv_nsec = (long)(ns % 1000000000ULL);
          int rc = pthread_cond_timedwait(&w->park_cond, &w->park_mutex, &idle_dl);
          if (rc == ETIMEDOUT && !w->notified && !atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) {
            pthread_mutex_unlock(&w->park_mutex);
            jyt_thread_idle_collect();
            pthread_mutex_lock(&w->park_mutex);
            idle_collected = 1;
          }
          continue;
        }
        pthread_cond_wait(&w->park_cond, &w->park_mutex);
        continue;
      }
      /* A sleeping turn of this thread bounds the park. */
      unsigned long long now = jyt_fiber_clock_ns();
      if (wake <= now) { timer_due = 1; break; }
      /* macOS lets a timed wait run late by a share of its length (timer coalescing), so a long wait is cut into shrinking steps: each one is late by a share of a smaller interval. */
      unsigned long long remaining = wake - now;
      if (remaining > 1000000ULL) remaining -= remaining / 8;
      struct timespec deadline;
      clock_gettime(CLOCK_REALTIME, &deadline);
      unsigned long long ns = (unsigned long long)deadline.tv_nsec + remaining;
      deadline.tv_sec += (time_t)(ns / 1000000000ULL);
      deadline.tv_nsec = (long)(ns % 1000000000ULL);
      pthread_cond_timedwait(&w->park_cond, &w->park_mutex, &deadline);
    }
    if (!timer_due) w->notified = 0;
    pthread_mutex_unlock(&w->park_mutex);
    pthread_mutex_lock(&jyt_worker_pool.mutex);
    if (w->idle_listed) {
      /* Woken by the timer, or by a notification left over from an earlier timer wake, not by a waker taking this worker off the idle list: leave it ourselves, or the next park would link this worker in twice. */
      JytWorkerStart **link = &jyt_worker_pool.idle_list;
      while (*link && *link != w) link = &(*link)->next_idle;
      if (*link) *link = w->next_idle;
      w->next_idle = NULL;
      w->idle_listed = 0;
      atomic_fetch_sub_explicit(&jyt_worker_pool.npidle, 1, memory_order_seq_cst);
    }
    if (w->woken_spinning) {
      w->woken_spinning = 0;
      w->spinning = 1; /* the waker already counted this worker in nspinning */
    }
    pthread_mutex_unlock(&jyt_worker_pool.mutex);
    jyt_worker_set_state(w, w->spinning ? JYT_WORKER_SPINNING : JYT_WORKER_RUNNING);
    if (did_netpoll &&
        !atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire) &&
        atomic_load_explicit(&jyt_netpoller.wait_count, memory_order_seq_cst) != 0 &&
        atomic_load_explicit(&jyt_netpoller.polling, memory_order_seq_cst) == 0) {
      jyt_worker_wakep();
    }
  }
}

/* Tells senders how far behind this actor is and whether a turn of it is running (see backlog_level). */
static inline void jyt_actor_publish_backlog(JytActor *actor, size_t backlog, int running) {
  size_t units = backlog >> 6;
  unsigned char level = (unsigned char)((units > 127 ? 127 : units) | (running ? 0x80u : 0u));
  if (atomic_load_explicit(&actor->backlog_level, memory_order_relaxed) != level) atomic_store_explicit(&actor->backlog_level, level, memory_order_relaxed);
}

/* Puts `head..tail` back in front of whatever arrived during the turn, so per-sender order is unchanged. Caller holds the actor lock. */
static void jyt_actor_mailbox_prepend_locked(JytActor *actor, JytMessage *head, JytMessage *tail) {
  if (!head) return;
  tail->next = actor->head;
  if (!actor->head) actor->tail = tail;
  actor->head = head;
}

/* ---- C8: the mailbox ceiling (design 20261029-607-actors-jobs-delivery-design.md, section 3) ----
 * A receiver whose backlog passes its ceiling ends with reason `budget: mailbox_ceiling`; its links, monitors and
 * supervisor act, and its queued mail is released with it. Senders never see an error, and the send path pays
 * nothing: the receiver checks when it takes its mail (each turn start and each budget refill), as Erlang checks
 * max_heap_size when the receiving process collects. Only actors given their own ceiling are in the side table;
 * a backlog at or below the least ceiling in force needs no lookup. */
#define JYT_MAILBOX_CEILING_DEFAULT ((size_t)1048576)
typedef struct { unsigned long pid; size_t ceiling; } JytMailboxCeiling;
static pthread_mutex_t jyt_mailbox_ceiling_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytMailboxCeiling *jyt_mailbox_ceilings = NULL;
static size_t jyt_mailbox_ceiling_used = 0;
static size_t jyt_mailbox_ceiling_capacity = 0;
static _Atomic size_t jyt_mailbox_ceiling_entries = 0;
static _Atomic size_t jyt_mailbox_ceiling_floor = JYT_MAILBOX_CEILING_DEFAULT;

static void jyt_mailbox_ceiling_floor_locked(void) {
  size_t floor = JYT_MAILBOX_CEILING_DEFAULT;
  for (size_t i = 0; i < jyt_mailbox_ceiling_used; i++) if (jyt_mailbox_ceilings[i].ceiling < floor) floor = jyt_mailbox_ceilings[i].ceiling;
  atomic_store_explicit(&jyt_mailbox_ceiling_entries, jyt_mailbox_ceiling_used, memory_order_relaxed);
  atomic_store_explicit(&jyt_mailbox_ceiling_floor, floor, memory_order_relaxed);
}

static void jyt_mailbox_ceiling_forget(unsigned long pid) {
  if (atomic_load_explicit(&jyt_mailbox_ceiling_entries, memory_order_relaxed) == 0) return;
  pthread_mutex_lock(&jyt_mailbox_ceiling_mutex);
  for (size_t i = 0; i < jyt_mailbox_ceiling_used; i++) {
    if (jyt_mailbox_ceilings[i].pid != pid) continue;
    jyt_mailbox_ceilings[i] = jyt_mailbox_ceilings[--jyt_mailbox_ceiling_used];
    jyt_mailbox_ceiling_floor_locked();
    break;
  }
  pthread_mutex_unlock(&jyt_mailbox_ceiling_mutex);
}

void jyt_actor_set_mailbox_ceiling(JytValue actor_value, long ceiling) {
  if (actor_value.kind != JYT_ACTOR || !actor_value.as.actor_value) return;
  unsigned long pid = actor_value.as.actor_value->pid;
  if (ceiling < 1) { jyt_mailbox_ceiling_forget(pid); return; }
  pthread_mutex_lock(&jyt_mailbox_ceiling_mutex);
  size_t at = 0;
  while (at < jyt_mailbox_ceiling_used && jyt_mailbox_ceilings[at].pid != pid) at++;
  if (at == jyt_mailbox_ceiling_used) {
    if (jyt_mailbox_ceiling_used == jyt_mailbox_ceiling_capacity) {
      jyt_mailbox_ceiling_capacity = jyt_mailbox_ceiling_capacity ? jyt_mailbox_ceiling_capacity * 2 : 8;
      jyt_mailbox_ceilings = (JytMailboxCeiling *)jyt_xrealloc(jyt_mailbox_ceilings, jyt_mailbox_ceiling_capacity * sizeof(JytMailboxCeiling));
    }
    jyt_mailbox_ceiling_used++;
  }
  jyt_mailbox_ceilings[at].pid = pid;
  jyt_mailbox_ceilings[at].ceiling = (size_t)ceiling;
  jyt_mailbox_ceiling_floor_locked();
  pthread_mutex_unlock(&jyt_mailbox_ceiling_mutex);
}

void jyt_llvm_actor_set_mailbox_ceiling(JytValue *actor, JytValue *ceiling) {
  if (!ceiling || ceiling->kind != JYT_INT || ceiling->as.int_value < 1) {
    jyt_runtime_error("spawn mailbox_ceiling must be an Int of at least 1");
    return;
  }
  if (actor) jyt_actor_set_mailbox_ceiling(*actor, ceiling->as.int_value);
}

/* 1 when `backlog` queued messages pass this actor's ceiling, which is then stored in *ceiling. */
static inline int jyt_mailbox_over_ceiling(JytActor *actor, size_t backlog, size_t *ceiling) {
  if (backlog <= atomic_load_explicit(&jyt_mailbox_ceiling_floor, memory_order_relaxed)) return 0;
  size_t found = JYT_MAILBOX_CEILING_DEFAULT;
  if (atomic_load_explicit(&jyt_mailbox_ceiling_entries, memory_order_relaxed) != 0) {
    pthread_mutex_lock(&jyt_mailbox_ceiling_mutex);
    for (size_t i = 0; i < jyt_mailbox_ceiling_used; i++) {
      if (jyt_mailbox_ceilings[i].pid == actor->pid) { found = jyt_mailbox_ceilings[i].ceiling; break; }
    }
    pthread_mutex_unlock(&jyt_mailbox_ceiling_mutex);
  }
  *ceiling = found;
  return backlog > found;
}

/* Reports a receiver past its ceiling and gives it the reason `budget: mailbox_ceiling`. Caller holds the actor lock. */
static void jyt_actor_mark_over_ceiling_locked(JytActor *actor, size_t backlog, size_t ceiling) {
  char reason[128];
  snprintf(reason, sizeof(reason), "budget: mailbox_ceiling (%zu queued, ceiling %zu)", backlog, ceiling);
  if (jyt_runtime_error_silence_depth == 0) {
    jyt_stdout_flush_before_diagnostic();
    fprintf(stderr, "hey: actor %s (pid %lu) passed its mailbox ceiling of %zu\n", jyt_actor_name_text(actor), actor->pid, ceiling);
    fflush(stderr);
  }
  actor->stopping = 1;
  if (!actor->exit_reason || !*actor->exit_reason) jyt_actor_set_exit_reason_locked(actor, reason);
}

/* Ends a pooled receiver past its ceiling. Its mail is already back on the actor and is released with it. */
static void jyt_actor_exit_over_ceiling(JytActor *actor, size_t backlog, size_t ceiling) {
  jyt_actor_lock(actor);
  if (actor->exited) { jyt_actor_unlock(actor); return; }
  unsigned long pid = actor->pid;
  jyt_actor_mark_over_ceiling_locked(actor, backlog, ceiling);
  actor->exited = 1;
  jyt_inbox_close(actor);
  char *reason_copy = jyt_strdup(actor->exit_reason ? actor->exit_reason : "budget: mailbox_ceiling");
  atomic_store_explicit(&actor->scheduled, 0, memory_order_seq_cst);
  jyt_actor_wake_all(actor);
  jyt_actor_unlock(actor);
  jyt_alloc_count_published(JYT_SHARD_ACTOR_UNSCHEDULES);
  jyt_mailbox_ceiling_forget(pid);
  jyt_monitor_notify_exit(pid, reason_copy);
  jyt_link_propagate_exit(pid, reason_copy);
  free(reason_copy);
  jyt_actor_finish(actor);
  jyt_actor_unref(actor);
}

/* One scheduling turn: detach the whole mailbox under one lock acquisition, run up to the budget, return the rest. */
/* A runtime error stopped this actor's unit of work: the actor ends with reason "<kind>: <message>", and
 * jyt_actor_exit_self delivers what the turn already sent, then tells monitors and links. Only this
 * actor ends (Erlang actor failure-isolation semantics). */
__attribute__((noinline)) static void jyt_actor_fail_self(JytActor *actor) {
  char *reason = jyt_runtime_failure_reason();
  if (jyt_runtime_error_silence_depth == 0) {
    jyt_stdout_flush_before_diagnostic();
    fprintf(stderr, "hey: actor %s (pid %lu) stopped by a runtime error\n", jyt_actor_name_text(actor), actor->pid);
    fflush(stderr);
  }
  jyt_actor_lock(actor);
  if (!actor->exited) jyt_actor_set_exit_reason_locked(actor, reason);
  int already_exited = actor->exited;
  jyt_actor_unlock(actor);
  free(reason);
  jyt_turn.batching = 0;
  jyt_turn_flush_inline_next();
  if (!already_exited) jyt_actor_exit_self(actor);
}

/* One actor step or body as its own unit of work; returns 1 when a runtime error ended the actor. Kept out
 * of the turn loop so no local of the loop is live across the mark (the setjmp rule). */
static int jyt_actor_run_contained(JytActor *actor, JytValue message, JytValue *boxed) {
  JytActor *volatile self = actor;
  unsigned long long turn_budget_ns = atomic_load_explicit(&jyt_worker_pool.turn_timeout_ns, memory_order_relaxed);
  void *volatile deadline = turn_budget_ns ? jyt_unit_deadline_begin(turn_budget_ns) : NULL;
  JytRuntimeRecovery recovery;
  jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    jyt_unit_deadline_end(deadline);
    int failed_why = jyt_unit_failed_reason;
    jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
    if (failed_why == JYT_UNIT_REASON_STOPPED) {
      jyt_actor_lock(self);
      if (!self->exited && (!self->exit_reason || !*self->exit_reason)) {
        jyt_actor_set_exit_reason_locked(self, "stopped");
      }
      int already_exited = self->exited;
      jyt_actor_unlock(self);
      jyt_turn.batching = 0;
      jyt_turn_flush_inline_next();
      if (!already_exited) jyt_actor_exit_self(self);
      return 1;
    }
    if (failed_why == JYT_UNIT_REASON_TIMEOUT) {
      if (jyt_runtime_error_silence_depth == 0) {
        jyt_stdout_flush_before_diagnostic();
        fprintf(stderr, "hey: actor %s (pid %lu) exceeded turn budget; stopping actor\n",
                jyt_actor_name_text(self), self->pid);
        fflush(stderr);
      }
      jyt_actor_lock(self);
      if (!self->exited) jyt_actor_set_exit_reason_locked(self, "error: actor turn budget exceeded");
      int already_exited = self->exited;
      jyt_actor_unlock(self);
      jyt_turn.batching = 0;
      jyt_turn_flush_inline_next();
      if (!already_exited) jyt_actor_exit_self(self);
      return 1;
    }
    jyt_actor_fail_self(self);
    return 1;
  }
  switch (actor->model) {
    /* The step owns the boxed message. A zero result ends the actor the way an exit statement does. */
    case JYT_ACTOR_MODEL_POOLED_RECORD: if (!((JytRecordActorStepFn)actor->step)(boxed)) jyt_actor_exit_self(actor); break;
    case JYT_ACTOR_MODEL_POOLED_SUPERVISOR: ((JytSupervisorStepFn)actor->step)(actor, actor->arg, message); break;
    default: if (boxed) jyt_llvm_release_value_ptr(boxed); jyt_value_release(message); break;
  }
  jyt_runtime_recovery_pop(&recovery, 0);
  jyt_unit_deadline_end(deadline);
  return 0;
}

/* noinline TLS reloads with compiler barrier: a sleeping fiber stolen by another worker resumes on that worker's
 * OS thread, so ThinLTO/FunctionAttrs must not deduce readonly/readnone or reuse a TLS pointer cached before
 * jyt_actor_run_contained(). */
__attribute__((noinline)) static size_t jyt_current_worker_index_reload(void) {
  __asm__ __volatile__("" ::: "memory");
  return jyt_current_worker_index;
}
__attribute__((noinline)) static int *jyt_current_actor_exited_ptr_reload(void) {
  __asm__ __volatile__("" ::: "memory");
  return &jyt_current_actor_exited;
}
__attribute__((noinline)) static void jyt_current_actor_clear_reload(void) {
  __asm__ __volatile__("" ::: "memory");
  jyt_current_actor = NULL;
}

/* Amortized recovery-frame batch execution for inline <=16B mailbox batches on pooled record actors. */
static int jyt_actor_run_batch_contained(
    JytActor *actor,
    JytMsgBatch *batch,
    unsigned int max_steps,
    size_t expected_worker,
    JytValue **reusable_box_io,
    unsigned int *ran_out,
    int *exited_out,
    int *migrated_out) {
  JytActor *volatile self = actor;
  JytMsgBatch *volatile vbatch = batch;
  JytValue *volatile active_box = NULL;
  JytValue *volatile cached_box = reusable_box_io ? *reusable_box_io : NULL;
  unsigned int volatile ran = 0u;
  int volatile exited = 0;
  int volatile migrated = 0;
  int use_reuse = (reusable_box_io != NULL && !jyt_alloc_stats_enabled && !jyt_worker_pool.profile_enabled);
  JytRuntimeRecovery recovery;
  jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    if (active_box) {
      JytValue *ab = active_box;
      active_box = NULL;
      jyt_llvm_release_value_ptr(ab);
    }
    if (reusable_box_io) *reusable_box_io = cached_box;
    *ran_out = ran;
    *exited_out = 1;
    *migrated_out = (jyt_current_worker_index_reload() != expected_worker) ? 1 : 0;
    int failed_why = jyt_unit_failed_reason;
    jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
    if (failed_why == JYT_UNIT_REASON_STOPPED) {
      jyt_actor_lock(self);
      if (!self->exited && (!self->exit_reason || !*self->exit_reason)) {
        jyt_actor_set_exit_reason_locked(self, "stopped");
      }
      int already_exited = self->exited;
      jyt_actor_unlock(self);
      jyt_turn.batching = 0;
      jyt_turn_flush_inline_next();
      if (!already_exited) jyt_actor_exit_self(self);
      return 1;
    }
    if (failed_why == JYT_UNIT_REASON_TIMEOUT) {
      if (jyt_runtime_error_silence_depth == 0) {
        jyt_stdout_flush_before_diagnostic();
        fprintf(stderr, "hey: actor %s (pid %lu) exceeded turn budget; stopping actor\n",
                jyt_actor_name_text(self), self->pid);
        fflush(stderr);
      }
      jyt_actor_lock(self);
      if (!self->exited) jyt_actor_set_exit_reason_locked(self, "error: actor turn budget exceeded");
      int already_exited = self->exited;
      jyt_actor_unlock(self);
      jyt_turn.batching = 0;
      jyt_turn_flush_inline_next();
      if (!already_exited) jyt_actor_exit_self(self);
      return 1;
    }
    jyt_actor_fail_self(self);
    return 1;
  }
  JytTurnState *turn = &jyt_turn;
  int *actor_exited_ptr = &jyt_current_actor_exited;
  while (vbatch->hdr.batch_head < vbatch->hdr.batch_count && ran < max_steps) {
    JytValue mv = jyt_inline_msg_unpack(&vbatch->slots[vbatch->hdr.batch_head++]);
    if (jyt_worker_pool.profile_enabled) {
      atomic_fetch_add_explicit(&jyt_scheduler_profile.mailbox_dequeues, 1, memory_order_relaxed);
    }
    if (jyt_violate_box_isolation_enabled) jyt_box_isolation_violation_touch();
    unsigned long long turn_started_ns = jyt_worker_pool.profile_enabled ? jyt_now_ns() : 0;
    turn->batching = 1;
    JytValue *boxed = NULL;
    int borrowed_reuse = 0;
    if (use_reuse && mv.kind == JYT_INT) {
      if ((uint64_t)(mv.as.int_value - (-1024L)) < 4096ULL) {
        boxed = jyt_llvm_box_int(mv.as.int_value);
      } else {
        if (!cached_box) cached_box = jyt_llvm_box_value(jyt_nil());
        JytValue *rb = cached_box;
        cached_box = NULL;
        rb->kind = JYT_INT;
        rb->as.int_value = mv.as.int_value;
        __atomic_store_n(&rb->box_refs, 1u, __ATOMIC_RELAXED);
        active_box = rb;
        boxed = rb;
        borrowed_reuse = 1;
      }
    } else if (use_reuse) {
      if (!cached_box) cached_box = jyt_llvm_box_value(jyt_nil());
      JytValue *rb = cached_box;
      cached_box = NULL;
      *rb = mv;
      __atomic_store_n(&rb->box_refs, 1u, __ATOMIC_RELAXED);
      active_box = rb;
      boxed = rb;
      borrowed_reuse = 1;
    } else {
      boxed = jyt_llvm_box_value(mv);
    }
    long keep = ((JytRecordActorStepFn)self->step)(boxed);
    if (borrowed_reuse) {
      JytValue *rb = active_box;
      active_box = NULL;
      if (__atomic_load_n(&rb->box_refs, __ATOMIC_ACQUIRE) == 0u) {
        JytKind rk = rb->kind;
        if (rk != JYT_INT && rk != JYT_FLOAT && rk != JYT_BOOL && rk != JYT_NIL) {
          jyt_value_release(*rb);
          rb->kind = JYT_NIL;
        }
        cached_box = rb;
      } else {
        jyt_llvm_release_value_ptr(rb);
      }
    }
    if (!keep) jyt_actor_exit_self(self);
    size_t cur_worker = jyt_current_worker_index_reload();
    if (__builtin_expect(cur_worker != expected_worker, 0)) {
      turn = jyt_turn_ptr_reload();
      actor_exited_ptr = jyt_current_actor_exited_ptr_reload();
      migrated = 1;
    }
    turn->batching = 0;
    if (turn->dest) jyt_outbox_flush_slow();
    ran++;
    if (jyt_worker_pool.profile_enabled) {
      atomic_fetch_add_explicit(&jyt_scheduler_profile.actor_turns, 1, memory_order_relaxed);
      atomic_fetch_add_explicit(&jyt_scheduler_profile.actor_turn_runtime_ns, jyt_now_ns() - turn_started_ns, memory_order_relaxed);
    }
    if (*actor_exited_ptr) {
      exited = 1;
      break;
    }
    if (migrated) break;
    if (vbatch->hdr.batch_head < vbatch->hdr.batch_count && ran < max_steps) jyt_turn_flush_inline_next();
  }
  jyt_runtime_recovery_pop(&recovery, 0);
  if (reusable_box_io) *reusable_box_io = cached_box;
  *ran_out = ran;
  *exited_out = exited;
  *migrated_out = migrated;
  return 0;
}

__attribute__((noinline)) static void jyt_worker_run_actor(JytWorkerStart *w, JytActor *actor) {
  atomic_store_explicit(&w->turn_seq, atomic_load_explicit(&w->turn_seq, memory_order_relaxed) + 1u, memory_order_relaxed);
  jyt_turn.runnext_held_sends = 0;
  jyt_turn.unrun_dest = NULL;
  jyt_actor_lock_profiled(actor, &jyt_scheduler_profile.mailbox_lock_wait_ns, &jyt_scheduler_profile.mailbox_lock_acquires);
  if (actor->exited) {
    /* Scheduled by a send that raced with the actor's exit; the mail is released with the actor. */
    atomic_store_explicit(&actor->scheduled, 0, memory_order_seq_cst);
    jyt_alloc_count_published(JYT_SHARD_ACTOR_UNSCHEDULES);
    jyt_actor_wake_all(actor);
    jyt_actor_unlock(actor);
    jyt_actor_finish(actor);
    jyt_actor_unref(actor);
    return;
  }
  size_t total = actor->head ? actor->head->backlog : 0;
  total += jyt_inbox_drain_locked(actor);
  JytMessage *node = actor->head;
  JytMessage *last = actor->tail;
  actor->head = NULL;
  actor->tail = NULL;
  if (!node) {
    jyt_actor_publish_backlog(actor, 0, 0);
    int dropped = jyt_actor_go_idle_locked(actor);
    jyt_actor_unlock(actor);
    if (dropped) jyt_actor_unref(actor);
    return;
  }
  size_t ceiling = 0;
  if (jyt_mailbox_over_ceiling(actor, total, &ceiling)) {
    jyt_actor_mailbox_prepend_locked(actor, node, last);
    jyt_actor_unlock(actor);
    jyt_actor_exit_over_ceiling(actor, total, ceiling);
    return;
  }
  jyt_actor_publish_backlog(actor, total, 1);
  jyt_actor_unlock(actor);
  /* There is queued work behind this turn and possibly an idle worker: let a spinner pick it up rather than wait for this turn to end. */
  if (jyt_runq_has_work(w->index)) jyt_worker_wakep();

  jyt_current_actor = actor;
  jyt_current_actor_exited = 0;
  atomic_store_explicit(&w->running_actor, actor, memory_order_release);
  /* The turn's thread-locals, addressed once: on Darwin each thread-local access is a call, and a turn never changes threads (a sleeping turn resumes on the thread that parked it). */
  JytTurnState *turn = &jyt_turn;
  int *exited = &jyt_current_actor_exited;
  unsigned int ran = 0;
  unsigned int budget = JYT_ACTOR_TURN_BUDGET;
  JytMessage *done_head = NULL;
  JytMessage *done_tail = NULL;
  unsigned int done_nodes = 0;
  JytValue *reusable_box = NULL;
  for (;;) {
    if (!node) break;
    if (ran >= budget) {
      /* Budget spent. With nothing else waiting on this worker or in the injection queue, giving the core up would only hand it back: carry on, and tell senders how far behind this actor still is. */
      if (jyt_current_worker_index_reload() != w->index || jyt_runq_has_work(w->index) || atomic_load_explicit(&jyt_worker_pool.injection.depth, memory_order_relaxed) != 0) break;
      budget += JYT_ACTOR_TURN_BUDGET;
      /* The handled nodes go back now, not at the end of a turn that may run for millions of messages. */
      if (done_head) {
        jyt_message_recycle_chain(done_head, done_tail, done_nodes);
        done_head = NULL;
        done_tail = NULL;
        done_nodes = 0;
      }
      /* Also take what arrived during the turn, behind what is left, so the backlog senders see counts it: published from the detached list alone, it fell to nothing while millions waited in the inbox, and senders were never held back. */
      jyt_actor_lock(actor);
      total += jyt_inbox_drain_locked(actor);
      if (actor->head) {
        last->next = actor->head;
        last = actor->tail;
        actor->head = NULL;
        actor->tail = NULL;
      }
      jyt_actor_unlock(actor);
      if (jyt_mailbox_over_ceiling(actor, total > ran ? total - ran : 0, &ceiling)) {
        if (reusable_box) { jyt_box_cell_retire(reusable_box); reusable_box = NULL; }
        jyt_current_actor = NULL;
        jyt_actor_lock(actor);
        jyt_actor_mailbox_prepend_locked(actor, node, last);
        jyt_actor_unlock(actor);
        jyt_actor_exit_over_ceiling(actor, total - ran, ceiling);
        return;
      }
      jyt_actor_publish_backlog(actor, total > ran ? total - ran : 0, 1);
    }
    if (node->batch_count > 0u) {
      jyt_turn_flush_inline_next();
      JytMessage *next = node->next;
      if (actor->model == JYT_ACTOR_MODEL_POOLED_RECORD && actor->step &&
          atomic_load_explicit(&jyt_worker_pool.turn_timeout_ns, memory_order_relaxed) == 0ULL) {
        unsigned int batch_ran = 0u;
        int batch_exited = 0;
        int batch_migrated = 0;
        (void)jyt_actor_run_batch_contained(
            actor, (JytMsgBatch *)node, budget - ran, w->index,
            &reusable_box, &batch_ran, &batch_exited, &batch_migrated);
        ran += batch_ran;
        if (node->batch_head >= node->batch_count) {
          node->next = NULL;
          jyt_msg_batch_recycle((JytMsgBatch *)node);
          node = next;
        }
        if (batch_migrated) {
          turn = jyt_turn_ptr_reload();
          exited = jyt_current_actor_exited_ptr_reload();
          break;
        }
        if (batch_exited || *exited) break;
        continue;
      }
      /* Supervisor, inert actor, or turn-budgeted record actor receiving a batch: unpack one message per iteration. */
      JytValue mv = jyt_inline_msg_unpack(&((JytMsgBatch *)node)->slots[node->batch_head++]);
      if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.mailbox_dequeues, 1, memory_order_relaxed);
      if (jyt_violate_box_isolation_enabled) jyt_box_isolation_violation_touch();
      unsigned long long turn_started_ns = jyt_worker_pool.profile_enabled ? jyt_now_ns() : 0;
      turn->batching = 1;
      if (actor->model == JYT_ACTOR_MODEL_POOLED_RECORD && actor->step) {
        jyt_actor_run_contained(actor, jyt_nil(), jyt_llvm_box_value(mv));
      } else if (actor->model == JYT_ACTOR_MODEL_POOLED_SUPERVISOR && actor->step) {
        jyt_actor_run_contained(actor, mv, NULL);
      } else {
        jyt_value_release(mv);
      }
      size_t cur_worker = jyt_current_worker_index_reload();
      if (__builtin_expect(cur_worker != w->index, 0)) {
        turn = jyt_turn_ptr_reload();
        exited = jyt_current_actor_exited_ptr_reload();
      }
      turn->batching = 0;
      if (turn->dest) jyt_outbox_flush_slow();
      ran++;
      if (jyt_worker_pool.profile_enabled) {
        atomic_fetch_add_explicit(&jyt_scheduler_profile.actor_turns, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(&jyt_scheduler_profile.actor_turn_runtime_ns, jyt_now_ns() - turn_started_ns, memory_order_relaxed);
      }
      if (node->batch_head >= node->batch_count) {
        node->next = NULL;
        jyt_msg_batch_recycle((JytMsgBatch *)node);
        node = next;
      }
      if (*exited) break;
      if (cur_worker != w->index) break;
      continue;
    }
    JytMessage *next = node->next;
    jyt_turn_flush_inline_next();
    node->next = NULL;
    if (jyt_worker_pool.profile_enabled) atomic_fetch_add_explicit(&jyt_scheduler_profile.mailbox_dequeues, 1, memory_order_relaxed);
    if (jyt_value_is_stop(node->value) && actor->model != JYT_ACTOR_MODEL_POOLED_SUPERVISOR) {
      if (reusable_box) { jyt_box_cell_retire(reusable_box); reusable_box = NULL; }
      jyt_current_actor = NULL;
      jyt_actor_lock(actor);
      jyt_actor_mailbox_prepend_locked(actor, next, last);
      unsigned long pid = actor->pid;
      actor->stopping = 1;
      actor->exited = 1;
      jyt_inbox_close(actor);
      if (!actor->exit_reason || !*actor->exit_reason) jyt_actor_set_exit_reason_locked(actor, "stopped");
      char *reason_copy = jyt_strdup(actor->exit_reason ? actor->exit_reason : "stopped");
      atomic_store_explicit(&actor->scheduled, 0, memory_order_seq_cst);
      jyt_alloc_count_published(JYT_SHARD_ACTOR_UNSCHEDULES);
      jyt_actor_wake_all(actor);
      jyt_actor_unlock(actor);
      jyt_monitor_notify_exit(pid, reason_copy);
      jyt_link_propagate_exit(pid, reason_copy);
      free(reason_copy);
      jyt_value_release(node->value);
      jyt_message_recycle(node);
      if (done_head) jyt_message_recycle_chain(done_head, done_tail, done_nodes);
      jyt_actor_finish(actor);
      jyt_actor_unref(actor);
      jyt_turn_flush_inline_next();
      return;
    }
    /* Receive half, outside the lock: inside it the unlock/lock pair would order the two touches and TSAN would report nothing. */
    if (jyt_violate_box_isolation_enabled) jyt_box_isolation_violation_touch();
    unsigned long long turn_started_ns = jyt_worker_pool.profile_enabled ? jyt_now_ns() : 0;
    turn->batching = 1;
    if (actor->model == JYT_ACTOR_MODEL_POOLED_RECORD && actor->step) {
      JytValue *boxed = jyt_llvm_box_value(node->value);
      node->value = jyt_nil();
      jyt_actor_run_contained(actor, jyt_nil(), boxed);
    } else if (actor->model == JYT_ACTOR_MODEL_POOLED_SUPERVISOR && actor->step) {
      jyt_actor_run_contained(actor, node->value, NULL);
    } else {
      jyt_value_release(node->value);
    }
    size_t cur_worker = jyt_current_worker_index_reload();
    if (__builtin_expect(cur_worker != w->index, 0)) {
      turn = jyt_turn_ptr_reload();
      exited = jyt_current_actor_exited_ptr_reload();
    }
    turn->batching = 0;
    if (turn->dest) jyt_outbox_flush_slow();
    node->next = done_head;
    done_head = node;
    if (!done_tail) done_tail = node;
    done_nodes++;
    ran++;
    if (jyt_worker_pool.profile_enabled) {
      atomic_fetch_add_explicit(&jyt_scheduler_profile.actor_turns, 1, memory_order_relaxed);
      atomic_fetch_add_explicit(&jyt_scheduler_profile.actor_turn_runtime_ns, jyt_now_ns() - turn_started_ns, memory_order_relaxed);
    }
    node = next;
    if (*exited) break;
    if (cur_worker != w->index) break; /* this thread blocked/handed off or migrated via timer steal */
  }
  if (reusable_box) { jyt_box_cell_retire(reusable_box); reusable_box = NULL; }
  jyt_current_actor_clear_reload();
  if (done_head) jyt_message_recycle_chain(done_head, done_tail, done_nodes);
  size_t end_worker = jyt_current_worker_index_reload();
  int owns_slot = end_worker == w->index;
  if (end_worker < jyt_worker_pool.thread_count) {
    JytWorkerStart *ew = &jyt_worker_pool.starts[end_worker];
    atomic_store_explicit(&ew->running_actor, NULL, memory_order_release);
    if (atomic_load_explicit(&ew->stop_armed, memory_order_acquire)) {
      pthread_mutex_lock(&ew->bind_mutex);
      if (atomic_exchange_explicit(&ew->stop_armed, 0, memory_order_acq_rel)) {
        jyt_safepoint_interrupt_disarm(ew->bound_reason, JYT_UNIT_REASON_STOPPED, 1);
      }
      pthread_mutex_unlock(&ew->bind_mutex);
    }
    if (jyt_worker_pool.stats_enabled) atomic_fetch_add_explicit(&ew->processed, ran, memory_order_relaxed);
  }

  jyt_actor_lock(actor);
  jyt_actor_mailbox_prepend_locked(actor, node, last);
  size_t remaining = node && total > ran ? total - ran : 0;
  if (node) node->backlog = remaining > UINT_MAX ? UINT_MAX : (unsigned int)remaining;
  jyt_actor_publish_backlog(actor, remaining, 0);
  int ended = 0, dropped = 0;
  if (actor->exited) {
    atomic_store_explicit(&actor->scheduled, 0, memory_order_seq_cst);
    jyt_alloc_count_published(JYT_SHARD_ACTOR_UNSCHEDULES);
    jyt_actor_wake_all(actor);
    ended = 1;
  } else if (actor->head || jyt_inbox_has_mail(actor)) {
    /* Budget spent or new mail: back of this worker's queue, behind everyone already waiting. */
    if (end_worker >= jyt_worker_pool.thread_count) {
      jyt_worker_injection_push(&actor, 1);
      jyt_worker_wakep();
    } else {
      /* Wake a spinner only when something else waits here too; alone, this actor simply runs again on this worker. */
      int others = jyt_runq_has_work(end_worker);
      jyt_runq_put(end_worker, actor, 0);
      if (others) jyt_worker_wakep();
    }
  } else {
    dropped = jyt_actor_go_idle_locked(actor);
  }
  jyt_actor_unlock(actor);
  if (ended) jyt_actor_finish(actor);
  if (ended || dropped) jyt_actor_unref(actor);
  /* L-ACT-36 M1.3: execute an idle pooled receiver inline (depth <= 4) inside its own recovery boundary.
   * Always reload TLS via jyt_turn_ptr_reload() in case this fiber migrated threads across a sleep! */
  JytTurnState *end_turn = jyt_turn_ptr_reload();
  JytActor *next_inline = end_turn->inline_next;
  if (next_inline) {
    end_turn->inline_next = NULL;
    if (owns_slot && jyt_current_worker_index_reload() == w->index &&
        end_turn->inline_turn_depth < JYT_INLINE_TURN_MAX_DEPTH &&
        !atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) {
      end_turn->inline_turn_depth++;
      atomic_fetch_add_explicit(&jyt_worker_pool.inline_turns, 1, memory_order_relaxed);
      jyt_worker_run_actor(w, next_inline);
      jyt_turn_ptr_reload()->inline_turn_depth--;
    } else {
      jyt_worker_pool_enqueue_actor(next_inline);
    }
  }
}

JYT_RT_INTERNAL void jyt_message_cache_flush(void);

/* The slot loop every fiber of a worker thread runs: the slot is read from the thread each time round, since a turn may give it away. Returns 0 at shutdown, 1 when this thread no longer owns a slot. */
__attribute__((noinline)) static int jyt_worker_slot_loop(void) {
  for (;;) {
    size_t index = jyt_current_worker_index_reload();
    if (index >= jyt_worker_pool.thread_count) return 1;
    JytWorkerStart *start = &jyt_worker_pool.starts[index];
    JytActor *actor = jyt_worker_find_runnable(start);
    if (actor == JYT_FIBER_DUE) {
      jyt_fiber_resume_due();
      continue;
    }
    if (!actor) return 0;
    jyt_worker_run_actor(start, actor);
    jyt_turn_flush_inline_next();
  }
}

static void jyt_worker_bind_thread(JytWorkerStart *w) {
  pthread_mutex_lock(&w->bind_mutex);
  pthread_mutex_lock(&jyt_fibers.timer_mutex);
  w->bound_fibers = &jyt_fibers;
  w->bound_guard = &jyt_unit_guard;
  w->bound_reason = &jyt_unit_reason;
  jyt_fibers.bound_slot = w;
  jyt_fiber_timer_sync_locked(&jyt_fibers);
  pthread_mutex_unlock(&jyt_fibers.timer_mutex);
  pthread_mutex_unlock(&w->bind_mutex);
}

static void jyt_worker_unbind_thread(JytWorkerStart *w) {
  pthread_mutex_lock(&w->bind_mutex);
  if (w->bound_fibers == &jyt_fibers) {
    jyt_worker_disarm_preempt_locked(w, 1);
    if (atomic_exchange_explicit(&w->stop_armed, 0, memory_order_acq_rel)) {
      jyt_safepoint_interrupt_disarm(w->bound_reason, JYT_UNIT_REASON_STOPPED, 1);
    }
    atomic_store_explicit(&w->running_actor, NULL, memory_order_release);
    pthread_mutex_lock(&jyt_fibers.timer_mutex);
    jyt_fibers.bound_slot = NULL;
    pthread_mutex_unlock(&jyt_fibers.timer_mutex);
    w->bound_fibers = NULL;
    w->bound_guard = NULL;
    w->bound_reason = NULL;
    atomic_store_explicit(&w->earliest_stealable_wake_ns, ULLONG_MAX, memory_order_release);
    atomic_store_explicit(&w->earliest_any_wake_ns, ULLONG_MAX, memory_order_release);
  }
  pthread_mutex_unlock(&w->bind_mutex);
}

/* Runs worker slot `start` on this thread, from its root fiber. Returns 0 at shutdown, 1 when this thread handed the slot to another thread while blocked. */
static int jyt_worker_run_slot(JytWorkerStart *start) {
  jyt_current_worker_index = start->index;
  jyt_worker_bind_thread(start);
  if (jyt_fibers.ready && jyt_fibers.current == &jyt_fibers.root) {
    JytFiber *runner = jyt_fibers.free;
    if (runner) {
      jyt_fibers.free = runner->next;
      jyt_fibers.free_count--;
    } else {
      runner = jyt_fiber_new();
    }
    if (runner) {
      jyt_fibers.slot_exit_result = 0;
      jyt_fiber_switch_to(&jyt_fibers.root, runner);
      int result = jyt_fibers.slot_exit_result;
      jyt_worker_unbind_thread(start);
      return result;
    }
  }
  for (;;) {
    int result = jyt_worker_slot_loop();
    if (jyt_fiber_leave()) {
      jyt_worker_unbind_thread(start);
      return result;
    }
  }
}

static void *jyt_worker_thread_main(void *arg) {
  jyt_safepoint_thread_start();
  JytWorkerThread *self = (JytWorkerThread *)arg;
  /* Do NOT reuse worker_index as the shard id: Web.serve numbers its own workers from 0 too. See the JytAllocShard block. */
  jyt_alloc_shard_bind_thread();
  jyt_fiber_thread_init();
  for (;;) {
    pthread_mutex_lock(&self->mutex);
    while (!self->has_assignment && !atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) {
      pthread_cond_wait(&self->cond, &self->mutex);
    }
    int assigned = self->has_assignment;
    size_t index = self->assigned;
    self->has_assignment = 0;
    pthread_mutex_unlock(&self->mutex);
    if (!assigned) break;
    if (jyt_worker_run_slot(&jyt_worker_pool.starts[index]) == 0) break;
    /* Slot given away while blocked: wait as a spare, or end this thread when enough spares already wait. */
    pthread_mutex_lock(&jyt_worker_pool.mutex);
    if (atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire) || jyt_worker_pool.spare_count >= jyt_worker_pool.thread_count) {
      jyt_worker_pool.live_threads--;
      pthread_mutex_unlock(&jyt_worker_pool.mutex);
      break;
    }
    self->next_spare = jyt_worker_pool.spare_threads;
    jyt_worker_pool.spare_threads = self;
    jyt_worker_pool.spare_count++;
    pthread_mutex_unlock(&jyt_worker_pool.mutex);
  }
  jyt_fiber_thread_finish();
  jyt_message_cache_flush();
  jyt_current_worker_index = SIZE_MAX;
  return NULL;
}

/* Caller holds the pool mutex. */
static JytWorkerThread *jyt_worker_thread_new_locked(void) {
  JytWorkerThread *t = (JytWorkerThread *)jyt_xmalloc(sizeof(JytWorkerThread));
  pthread_mutex_init(&t->mutex, NULL);
  pthread_cond_init(&t->cond, NULL);
  t->assigned = SIZE_MAX;
  t->has_assignment = 0;
  t->next_spare = NULL;
  t->next_all = jyt_worker_pool.all_threads;
  jyt_worker_pool.all_threads = t;
  jyt_worker_pool.thread_total++;
  jyt_worker_pool.live_threads++;
  return t;
}

/* Called by an actor's code just before it blocks the thread (sleep). If this thread carries a worker slot, the slot moves to a spare thread so the core keeps running other actors; this thread finishes the current turn without a slot. Returns 1 when the slot was handed off. */
JYT_RT_INTERNAL int jyt_worker_handoff_before_blocking(void) {
  size_t index = jyt_current_worker_index;
  if (index >= jyt_worker_pool.thread_count) return 0;
  pthread_mutex_lock(&jyt_worker_pool.mutex);
  if (!jyt_worker_pool.started || atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) {
    pthread_mutex_unlock(&jyt_worker_pool.mutex);
    return 0;
  }
  JytWorkerThread *t = jyt_worker_pool.spare_threads;
  int fresh = 0;
  if (t) {
    jyt_worker_pool.spare_threads = t->next_spare;
    t->next_spare = NULL;
    jyt_worker_pool.spare_count--;
  } else if (jyt_worker_pool.live_threads < jyt_worker_pool.max_threads) {
    t = jyt_worker_thread_new_locked();
    fresh = 1;
  } else {
    /* At the thread ceiling: block holding the slot, as every worker did before handoff existed. */
    pthread_mutex_unlock(&jyt_worker_pool.mutex);
    return 0;
  }
  jyt_worker_unbind_thread(&jyt_worker_pool.starts[index]);
  pthread_mutex_lock(&t->mutex);
  t->assigned = index;
  t->has_assignment = 1;
  pthread_mutex_unlock(&t->mutex);
  jyt_current_worker_index = SIZE_MAX;
  if (fresh) {
    atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
    if (pthread_create(&t->thread, jyt_default_worker_thread_attr(0), jyt_worker_thread_main, t) != 0) { fprintf(stderr, "hey: failed to start worker thread\n"); abort(); }
  } else {
    pthread_mutex_lock(&t->mutex);
    pthread_cond_signal(&t->cond);
    pthread_mutex_unlock(&t->mutex);
  }
  pthread_mutex_unlock(&jyt_worker_pool.mutex);
  atomic_fetch_add_explicit(&jyt_worker_pool.handoffs, 1, memory_order_relaxed);
  return 1;
}

/* Owner only: move runnext and the whole ring to the injection queue, where any worker can take them. */
static void jyt_worker_spill_local(size_t index) {
  JytRunQueue *q = jyt_runq(index);
  JytActor **batch = (JytActor **)jyt_xmalloc(sizeof(JytActor *) * (JYT_RUNQ_SIZE + 1));
  size_t n = 0;
  JytActor *next = atomic_exchange_explicit(&q->runnext, NULL, memory_order_acq_rel);
  if (next) batch[n++] = next;
  for (;;) {
    unsigned int h = atomic_load_explicit(&q->head, memory_order_acquire);
    unsigned int t = atomic_load_explicit(&q->tail, memory_order_relaxed);
    if (t == h) break;
    JytActor *actor = atomic_load_explicit(&q->buf[h % JYT_RUNQ_SIZE], memory_order_relaxed);
    if (atomic_compare_exchange_weak_explicit(&q->head, &h, h + 1, memory_order_release, memory_order_relaxed)) batch[n++] = actor;
  }
  if (n) jyt_worker_injection_push(batch, n);
  free(batch);
  if (n) jyt_worker_wakep();
}

/* Called by runtime code just before it blocks the thread inside an actor turn (sleep, stop or join of another actor, a call awaiting its reply, a job result, a stream drain). The work queued on this worker slot must stay runnable: the slot moves to a spare thread, or, at the thread ceiling, its queued actors move to the injection queue and a parked worker is woken. Without this, an actor this thread just made ready sits in its runnext while every other worker sleeps, and a wait on that actor lasts until the monitor thread notices. */
JYT_RT_INTERNAL void jyt_worker_before_blocking(void) {
  jyt_outbox_flush();
  jyt_turn_flush_inline_next();
  jyt_turn.batching = 0; /* the rest of this message may run without the slot; its sends go out directly */
  size_t index = jyt_current_worker_index;
  if (index >= jyt_worker_pool.thread_count) return;
  if (jyt_worker_handoff_before_blocking()) return;
  jyt_worker_spill_local(index);
}

/* The monitor thread: the liveness net under runnext (the Go runtime's sysmon in miniature). Every tick it looks at each worker; one that is still in the same turn it was in a tick ago while actors wait in its runnext or ring has those actors moved to the injection queue, and a parked worker is woken to run them. A turn that blocks without calling jyt_worker_before_blocking, or computes for long after a send, therefore delays the actors behind it by about one tick, never forever. The tick is short while workers are busy and backs off while the pool is idle, so an idle program wakes it a few dozen times a second. */
#define JYT_MONITOR_BUSY_TICK_NS 1000000ULL
#define JYT_MONITOR_IDLE_TICK_NS 50000000ULL
#define JYT_PREEMPT_SLICE_DEFAULT_NS 10000000ULL

static unsigned long long jyt_preempt_slice_ns(void) {
  const char *env = jyt_getenv_canon("JAYOTEE_PREEMPT_MS", "JYT_PREEMPT_MS", NULL);
  if (!env || !*env) env = jyt_getenv_canon("JAYOTEE_PREEMPT", "JYT_PREEMPT", "JYT_PREEMPT_MS");
  if (!env || !*env) env = getenv("JYT_PREEMPT");
  if (!env || !*env) return JYT_PREEMPT_SLICE_DEFAULT_NS;
  long ms = strtol(env, NULL, 10);
  if (ms <= 0) return 0ULL;
  if (ms > 10000) ms = 10000;
  return (unsigned long long)ms * 1000000ULL;
}

static unsigned long long jyt_hog_warn_ns(void) {
  const char *env = getenv("JYT_ACTOR_HOG_WARN_MS");
  if (!env || !*env) return 5000ULL * 1000000ULL;
  char *end = NULL;
  long ms = strtol(env, &end, 10);
  if (end == env || ms <= 0) return 0ULL;
  return (unsigned long long)ms * 1000000ULL;
}

JYT_RT_INTERNAL void *jyt_worker_monitor_main(void *arg) {
  (void)arg;
  size_t count = jyt_worker_pool.thread_count;
  unsigned int *last_seq = (unsigned int *)calloc(count ? count : 1, sizeof(unsigned int));
  unsigned int *hog_warned_seq = (unsigned int *)calloc(count ? count : 1, sizeof(unsigned int));
  unsigned long long *same_seq_since = (unsigned long long *)calloc(count ? count : 1, sizeof(unsigned long long));
  unsigned long long tick = JYT_MONITOR_BUSY_TICK_NS;
  unsigned long long preempt_slice = jyt_preempt_slice_ns();
  unsigned long long hog_warn = jyt_hog_warn_ns();
  if (!last_seq || !hog_warned_seq || !same_seq_since) { free(last_seq); free(hog_warned_seq); free(same_seq_since); return NULL; }
  for (size_t i = 0; i < count; i++) {
    last_seq[i] = atomic_load_explicit(&jyt_worker_pool.starts[i].turn_seq, memory_order_relaxed) - 1u;
    hog_warned_seq[i] = last_seq[i];
  }
  pthread_mutex_lock(&jyt_worker_pool.monitor_mutex);
  while (!atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) {
    struct timespec deadline;
    clock_gettime(CLOCK_REALTIME, &deadline);
    unsigned long long ns = (unsigned long long)deadline.tv_nsec + tick;
    deadline.tv_sec += (time_t)(ns / 1000000000ULL);
    deadline.tv_nsec = (long)(ns % 1000000000ULL);
    pthread_cond_timedwait(&jyt_worker_pool.monitor_cond, &jyt_worker_pool.monitor_mutex, &deadline);
    if (atomic_load_explicit(&jyt_worker_pool.shutting_down, memory_order_acquire)) break;
    pthread_mutex_unlock(&jyt_worker_pool.monitor_mutex);
    unsigned long long now = jyt_fiber_clock_ns();
    int busy = 0;
    int rescued = 0;
    for (size_t i = 0; i < count; i++) {
      JytWorkerStart *w = &jyt_worker_pool.starts[i];
      unsigned int seq = atomic_load_explicit(&w->turn_seq, memory_order_relaxed);
      int running = atomic_load_explicit(&w->state, memory_order_relaxed) == JYT_WORKER_RUNNING;
      if (running) {
        busy = 1;
        if (seq != last_seq[i] || same_seq_since[i] == 0) {
          same_seq_since[i] = now;
          if (atomic_load_explicit(&w->preempt_armed, memory_order_acquire)) {
            pthread_mutex_lock(&w->bind_mutex);
            jyt_worker_disarm_preempt_locked(w, 1);
            pthread_mutex_unlock(&w->bind_mutex);
          }
        } else {
          if (count > 1 && jyt_runq_has_work(i)) {
            JytActor *next = atomic_exchange_explicit(&jyt_runq(i)->runnext, NULL, memory_order_acq_rel);
            if (next) {
              jyt_worker_injection_push(&next, 1);
              atomic_fetch_add_explicit(&jyt_worker_pool.monitor_rescues, 1, memory_order_relaxed);
            }
            rescued = 1; /* ring entries are stealable as they are; a spinner only has to be awake */
          }
          if (preempt_slice > 0 && now >= same_seq_since[i] && now - same_seq_since[i] >= preempt_slice) {
            if (!atomic_load_explicit(&w->preempt_armed, memory_order_acquire)) {
              pthread_mutex_lock(&w->bind_mutex);
              JytFiberThread *ft = (JytFiberThread *)w->bound_fibers;
              int waiting = jyt_runq_has_work(i) ||
                            atomic_load_explicit(&jyt_worker_pool.injection.depth, memory_order_relaxed) != 0 ||
                            atomic_load_explicit(&w->earliest_any_wake_ns, memory_order_acquire) <= now ||
                            (ft && atomic_load_explicit(&ft->local_ready_hint, memory_order_acquire) != 0) ||
                            atomic_load_explicit(&jyt_netpoller.ready_count, memory_order_acquire) != 0;
              if (waiting && !atomic_load_explicit(&w->preempt_armed, memory_order_relaxed) && w->bound_guard && w->bound_reason) {
                if (jyt_safepoint_preempt_arm(w->bound_guard, w->bound_reason)) {
                  atomic_store_explicit(&w->preempt_armed, 1, memory_order_release);
                }
              }
              pthread_mutex_unlock(&w->bind_mutex);
            }
          }
          if (hog_warn > 0 && now >= same_seq_since[i] && now - same_seq_since[i] >= hog_warn && hog_warned_seq[i] != seq) {
            hog_warned_seq[i] = seq;
            atomic_fetch_add_explicit(&jyt_worker_pool.hog_warnings, 1, memory_order_relaxed);
            if (jyt_runtime_error_silence_depth == 0) {
              fprintf(stderr, "hey: actor turn hogging worker %zu for >=%llums; evicting runqueue\n",
                      i, hog_warn / 1000000ULL);
              fflush(stderr);
            }
            if (count > 1) {
              JytActor *next = atomic_exchange_explicit(&jyt_runq(i)->runnext, NULL, memory_order_acq_rel);
              if (next) {
                jyt_worker_injection_push(&next, 1);
                rescued = 1;
              }
            }
            if (!atomic_load_explicit(&w->preempt_armed, memory_order_acquire)) {
              pthread_mutex_lock(&w->bind_mutex);
              if (!atomic_load_explicit(&w->preempt_armed, memory_order_relaxed) && w->bound_guard && w->bound_reason) {
                if (jyt_safepoint_preempt_arm(w->bound_guard, w->bound_reason)) {
                  atomic_store_explicit(&w->preempt_armed, 1, memory_order_release);
                }
              }
              pthread_mutex_unlock(&w->bind_mutex);
            }
          }
        }
      } else {
        same_seq_since[i] = 0;
        if (atomic_load_explicit(&w->preempt_armed, memory_order_acquire)) {
          pthread_mutex_lock(&w->bind_mutex);
          jyt_worker_disarm_preempt_locked(w, 1);
          pthread_mutex_unlock(&w->bind_mutex);
        }
      }
      if (count > 1 && atomic_load_explicit(&w->earliest_stealable_wake_ns, memory_order_acquire) <= now) {
        rescued = 1;
      }
      last_seq[i] = seq;
    }
    if (atomic_load_explicit(&jyt_netpoller.wait_count, memory_order_acquire) != 0 &&
        atomic_load_explicit(&jyt_netpoller.polling, memory_order_acquire) == 0) {
      if (jyt_netpoller_poll_nonblocking() > 0) rescued = 1;
    }
    if (atomic_load_explicit(&jyt_netpoller.ready_count, memory_order_acquire) != 0) rescued = 1;
    if (rescued) jyt_worker_wakep();
    tick = busy ? JYT_MONITOR_BUSY_TICK_NS : (tick * 2 > JYT_MONITOR_IDLE_TICK_NS ? JYT_MONITOR_IDLE_TICK_NS : tick * 2);
    pthread_mutex_lock(&jyt_worker_pool.monitor_mutex);
  }
  pthread_mutex_unlock(&jyt_worker_pool.monitor_mutex);
  free(same_seq_since);
  free(hog_warned_seq);
  free(last_seq);
  return NULL;
}

JYT_RT_INTERNAL size_t jyt_default_worker_count(void) {
  const char *env = getenv("JYT_WORKERS");
  if (env && *env) {
    long n = strtol(env, NULL, 10);
    if (n > 0) return (size_t)n;
  }
#ifdef _SC_NPROCESSORS_ONLN
  long cpus = sysconf(_SC_NPROCESSORS_ONLN);
  if (cpus > 0) return (size_t)cpus;
#endif
  return 4;
}

static int jyt_scheduler_env_ready = 0;

JYT_RT_INTERNAL void jyt_scheduler_env_init(void) {
  const char *scheduler_stats_env = getenv("JYT_SCHEDULER_STATS");
  const char *scheduler_profile_env = getenv("JYT_SCHEDULER_PROFILE");
  jyt_worker_pool.profile_enabled = scheduler_profile_env && scheduler_profile_env[0] != '\0' && strcmp(scheduler_profile_env, "0") != 0;
  jyt_scheduler_profile_enabled = jyt_worker_pool.profile_enabled;
  jyt_worker_pool.stats_enabled = jyt_worker_pool.profile_enabled || (scheduler_stats_env && scheduler_stats_env[0] != '\0' && strcmp(scheduler_stats_env, "0") != 0);
  jyt_scheduler_profile_reset();
  jyt_scheduler_env_ready = 1;
}

static void jyt_worker_pool_start(void) {
  jyt_rt_actors_ensure_init();
  pthread_mutex_lock(&jyt_worker_pool.mutex);
  if (jyt_worker_pool.started) { pthread_mutex_unlock(&jyt_worker_pool.mutex); return; }
  size_t count = jyt_default_worker_count();
  jyt_worker_pool.all_threads = NULL;
  jyt_worker_pool.spare_threads = NULL;
  jyt_worker_pool.thread_total = 0;
  jyt_worker_pool.live_threads = 0;
  jyt_worker_pool.spare_count = 0;
  atomic_store_explicit(&jyt_worker_pool.handoffs, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.inline_turns, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.hog_warnings, 0, memory_order_relaxed);
  {
    const char *turn_env = getenv("JYT_ACTOR_TURN_TIMEOUT_MS");
    unsigned long long turn_ns = 0ULL;
    if (turn_env && *turn_env) {
      char *end = NULL;
      long ms = strtol(turn_env, &end, 10);
      if (end && *end == '\0' && ms > 0) turn_ns = (unsigned long long)ms * 1000000ULL;
    }
    atomic_store_explicit(&jyt_worker_pool.turn_timeout_ns, turn_ns, memory_order_relaxed);
  }
  {
    const char *cap_env = getenv("JYT_MAX_BLOCKING_THREADS");
    long cap = cap_env && *cap_env ? strtol(cap_env, NULL, 10) : 512;
    if (cap < 0) cap = 0;
    jyt_worker_pool.max_threads = count + (size_t)cap;
  }
  void *starts = NULL;
  if (posix_memalign(&starts, JYT_RUNQ_LINE, sizeof(JytWorkerStart) * count) != 0 || !starts) { fprintf(stderr, "hey: out of memory for worker slots\n"); abort(); }
  jyt_worker_pool.starts = (JytWorkerStart *)starts;
  size_t runq_bytes = sizeof(JytRunQueue) * count;
  void *runqs = NULL;
  if (posix_memalign(&runqs, JYT_RUNQ_LINE, runq_bytes) != 0 || !runqs) { fprintf(stderr, "hey: out of memory for worker run queues\n"); abort(); }
  memset(runqs, 0, runq_bytes);
  jyt_worker_pool.runqs = (JytRunQueue *)runqs;
  atomic_store_explicit(&jyt_worker_pool.shutting_down, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.next_queue, 0, memory_order_relaxed);
  jyt_worker_pool.idle_list = NULL;
  atomic_store_explicit(&jyt_worker_pool.npidle, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.nspinning, 0, memory_order_relaxed);
  jyt_worker_pool.max_spinning_workers = count <= 1 ? 0 : (count / 2 > 0 ? count / 2 : 1);
  atomic_store_explicit(&jyt_worker_pool.running_workers, count, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.spinning_workers, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.parked_workers, 0, memory_order_relaxed);
  pthread_mutex_init(&jyt_worker_pool.injection.mutex, NULL);
  jyt_worker_pool.injection.items = NULL;
  jyt_worker_pool.injection.capacity = 0;
  jyt_worker_pool.injection.first = 0;
  atomic_init(&jyt_worker_pool.injection.depth, 0);
  jyt_worker_pool.injection.enqueued = 0;
  jyt_worker_pool.injection.dequeued = 0;
  jyt_worker_pool.injection.steals = 0;
  if (!jyt_scheduler_env_ready) jyt_scheduler_env_init();
  atomic_store_explicit(&jyt_worker_pool.max_ready_depth, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.sleep_events, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.wake_signals, 0, memory_order_relaxed);
  for (size_t i = 0; i < count; i++) {
    JytWorkerStart *w = &jyt_worker_pool.starts[i];
    w->index = i;
    w->rng_state = 0x9e3779b97f4a7c15ULL ^ ((unsigned long long)i + 1ULL) * 0xbf58476d1ce4e5b9ULL;
    w->failed_probe_rounds = 0;
    w->tick = 0;
    w->runnext_streak = 0;
    w->steal_probe_limit = jyt_worker_steal_probe_limit(count);
    atomic_init(&w->state, JYT_WORKER_RUNNING);
    atomic_init(&w->processed, 0);
    atomic_init(&w->enqueued, 0);
    atomic_init(&w->dequeued, 0);
    atomic_init(&w->steals, 0);
    pthread_mutex_init(&w->park_mutex, NULL);
    pthread_cond_init(&w->park_cond, NULL);
    w->notified = 0;
    w->spinning = 0;
    w->woken_spinning = 0;
    w->idle_listed = 0;
    w->park_poll_fd = -1;
    w->park_wake_fd = -1;
    w->next_idle = NULL;
    pthread_mutex_init(&w->bind_mutex, NULL);
    w->bound_fibers = NULL;
    w->bound_guard = NULL;
    w->bound_reason = NULL;
    atomic_init(&w->preempt_armed, 0);
    atomic_init(&w->earliest_stealable_wake_ns, ULLONG_MAX);
    atomic_init(&w->earliest_any_wake_ns, ULLONG_MAX);
  }
  (void)jyt_fibers_enabled(); /* settle the fiber switch before any worker thread reads it */
  /* Publish the count only once every queue exists: enqueuers read it without the pool mutex. */
  jyt_worker_pool.thread_count = count;
  jyt_worker_pool.started = 1;
  atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
  for (size_t i = 0; i < count; i++) {
    JytWorkerThread *t = jyt_worker_thread_new_locked();
    t->assigned = i;
    t->has_assignment = 1;
    int error = pthread_create(&t->thread, jyt_default_worker_thread_attr(0), jyt_worker_thread_main, t);
    if (error != 0) { fprintf(stderr, "hey: failed to start worker thread\n"); abort(); }
  }
  pthread_mutex_init(&jyt_worker_pool.monitor_mutex, NULL);
  pthread_cond_init(&jyt_worker_pool.monitor_cond, NULL);
  atomic_store_explicit(&jyt_worker_pool.monitor_rescues, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.stealable_sleepers, 0, memory_order_relaxed);
  jyt_worker_pool.monitor_started = count >= 1 && pthread_create(&jyt_worker_pool.monitor_thread, NULL, jyt_worker_monitor_main, NULL) == 0;
  pthread_mutex_unlock(&jyt_worker_pool.mutex);
}

JYT_RT_INTERNAL void jyt_worker_pool_shutdown(void) {
  pthread_mutex_lock(&jyt_worker_pool.mutex);
  if (!jyt_worker_pool.started) { pthread_mutex_unlock(&jyt_worker_pool.mutex); return; }
  atomic_store_explicit(&jyt_worker_pool.shutting_down, 1, memory_order_release);
  size_t count = jyt_worker_pool.thread_count;
  pthread_mutex_unlock(&jyt_worker_pool.mutex);
  jyt_netpoller_cancel_all();
  jyt_netpoller_wake();
  for (size_t i = 0; i < count; i++) {
    JytWorkerStart *w = &jyt_worker_pool.starts[i];
    pthread_mutex_lock(&w->park_mutex);
    w->notified = 1;
    pthread_cond_signal(&w->park_cond);
    int wake_poller = (w->park_poll_fd >= 0);
    pthread_mutex_unlock(&w->park_mutex);
    if (wake_poller) jyt_netpoller_wake();
  }
  if (jyt_worker_pool.monitor_started) {
    pthread_mutex_lock(&jyt_worker_pool.monitor_mutex);
    pthread_cond_signal(&jyt_worker_pool.monitor_cond);
    pthread_mutex_unlock(&jyt_worker_pool.monitor_mutex);
    pthread_join(jyt_worker_pool.monitor_thread, NULL);
    jyt_worker_pool.monitor_started = 0;
  }
  pthread_mutex_destroy(&jyt_worker_pool.monitor_mutex);
  pthread_cond_destroy(&jyt_worker_pool.monitor_cond);
  pthread_mutex_lock(&jyt_worker_pool.mutex);
  JytWorkerThread *threads = jyt_worker_pool.all_threads;
  jyt_worker_pool.all_threads = NULL;
  jyt_worker_pool.spare_threads = NULL;
  pthread_mutex_unlock(&jyt_worker_pool.mutex);
  for (JytWorkerThread *t = threads; t; t = t->next_all) {
    pthread_mutex_lock(&t->mutex);
    pthread_cond_signal(&t->cond);
    pthread_mutex_unlock(&t->mutex);
  }
  while (threads) {
    JytWorkerThread *next = threads->next_all;
    pthread_join(threads->thread, NULL);
    pthread_mutex_destroy(&threads->mutex);
    pthread_cond_destroy(&threads->cond);
    free(threads);
    threads = next;
  }
  jyt_netpoller_shutdown();
  pthread_mutex_lock(&jyt_worker_pool.mutex);
  for (size_t i = 0; i < count; i++) {
    pthread_mutex_destroy(&jyt_worker_pool.starts[i].park_mutex);
    pthread_cond_destroy(&jyt_worker_pool.starts[i].park_cond);
    pthread_mutex_destroy(&jyt_worker_pool.starts[i].bind_mutex);
  }
  pthread_mutex_destroy(&jyt_worker_pool.injection.mutex);
  free(jyt_worker_pool.starts);
  free(jyt_worker_pool.runqs);
  jyt_worker_pool.thread_total = 0;
  jyt_worker_pool.live_threads = 0;
  jyt_worker_pool.spare_count = 0;
  jyt_worker_pool.starts = NULL;
  jyt_worker_pool.runqs = NULL;
  jyt_worker_pool.thread_count = 0;
  jyt_worker_pool.started = 0;
  atomic_store_explicit(&jyt_worker_pool.shutting_down, 0, memory_order_relaxed);
  jyt_worker_pool.idle_list = NULL;
  atomic_store_explicit(&jyt_worker_pool.npidle, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.nspinning, 0, memory_order_relaxed);
  jyt_worker_pool.max_spinning_workers = 0;
  atomic_store_explicit(&jyt_worker_pool.running_workers, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.spinning_workers, 0, memory_order_relaxed);
  atomic_store_explicit(&jyt_worker_pool.parked_workers, 0, memory_order_relaxed);
  free(jyt_worker_pool.injection.items);
  jyt_worker_pool.injection.items = NULL;
  jyt_worker_pool.injection.capacity = 0;
  jyt_worker_pool.injection.first = 0;
  atomic_store_explicit(&jyt_worker_pool.injection.depth, 0, memory_order_relaxed);
  jyt_worker_pool.stats_enabled = 0;
  jyt_worker_pool.profile_enabled = 0;
  jyt_scheduler_profile_enabled = 0;
  jyt_scheduler_env_ready = 0;
  pthread_mutex_unlock(&jyt_worker_pool.mutex);
}

/* Backpressure for an unbounded mailbox. A sender to an actor whose backlog is past the high mark, while a turn of that actor is running on some worker, waits briefly for it to fall to the low mark. The receiver then works through messages still warm in cache and recycles their nodes back to the senders, instead of chasing an ever-longer list of freshly allocated ones (Pony mutes such senders; a full Go channel blocks them). The wait spins briefly, then yields the core (on a loaded machine a spinning sender would take the core the receiver needs), is bounded at 200 microseconds, and only happens while a turn of the receiver is running, so it never deadlocks and costs nothing when the receiver keeps up. */
#define JYT_BACKLOG_HIGH_UNITS 32u  /* in the units of backlog_level */
#define JYT_BACKLOG_LOW_UNITS 8u
#define JYT_BACKPRESSURE_SPIN_NS 200000ULL

/* A cheap monotonic clock for bounding spins; CLOCK_MONOTONIC costs several times more on macOS. */
static inline unsigned long long jyt_spin_clock_ns(void) {
#if defined(__APPLE__)
  return clock_gettime_nsec_np(CLOCK_UPTIME_RAW);
#else
  return jyt_now_ns();
#endif
}

static void jyt_send_backpressure(JytActor *actor) {
  if (jyt_current_actor == actor) return;
  if (jyt_worker_pool.stats_enabled) atomic_fetch_add_explicit(&jyt_worker_pool.backpressure_waits, 1, memory_order_relaxed);
  unsigned long long started = jyt_spin_clock_ns();
  for (unsigned int round = 1;; round++) {
    if (round > 8) sched_yield(); else for (int i = 0; i < 32; i++) jyt_cpu_relax();
    if (atomic_load_explicit(&actor->backlog_level, memory_order_relaxed) < (0x80u | JYT_BACKLOG_LOW_UNITS)) return;
    if ((round & 15u) == 0 && jyt_spin_clock_ns() - started > JYT_BACKPRESSURE_SPIN_NS) return;
  }
}

/* Fan-in starvation. Backpressure above waits only while a turn of the receiver is running. When as many senders as workers each send from one long handler, every worker can be inside a sender's turn while the receiver waits in a run queue: no turn of it runs, its backlog is never published, nothing holds the senders back, and the undelivered messages pile up for as long as the senders keep going.
   A sender that has delivered this many messages to a receiver that was queued but not running every time stops, as a turn about to block does: it flushes its outbox (so per-sender order holds), gives its worker slot to a spare thread (jyt_worker_before_blocking), and waits for a turn of the receiver to start, then lets the ordinary backpressure apply. No actor runs inline on the sender's stack, so actor turns stay non-reentrant. The wait is bounded, so a receiver that never runs (blocked, or waiting on this very sender) delays the sender and never deadlocks it. */
#define JYT_UNRUN_SEND_LIMIT (JYT_BACKLOG_HIGH_UNITS * 64u)
#define JYT_UNRUN_WAIT_NS 20000000ULL

static void jyt_send_wait_for_unrun_receiver(JytActor *actor) {
  jyt_worker_before_blocking();
  unsigned long long started = jyt_spin_clock_ns();
  unsigned long long pause_ns = 20000ULL;
  for (;;) {
    if (atomic_load_explicit(&actor->backlog_level, memory_order_relaxed) & 0x80u) break;
    if (!atomic_load_explicit(&actor->scheduled, memory_order_seq_cst)) break;
    if (atomic_load_explicit(&actor->inbox, memory_order_acquire) == JYT_INBOX_CLOSED) return;
    if (jyt_spin_clock_ns() - started > JYT_UNRUN_WAIT_NS) return;
    struct timespec pause = { 0, (long)pause_ns };
    nanosleep(&pause, NULL);
    if (pause_ns < 1000000ULL) pause_ns *= 2;
  }
  if (atomic_load_explicit(&actor->backlog_level, memory_order_relaxed) >= (0x80u | JYT_BACKLOG_HIGH_UNITS)) jyt_send_backpressure(actor);
}

JYT_RT_INTERNAL void jyt_send_note_unrun(JytActor *actor, unsigned int count) {
  if (jyt_turn.unrun_dest != actor) {
    jyt_turn.unrun_dest = actor;
    jyt_turn.unrun_sent = 0;
  }
  jyt_turn.unrun_sent += count;
  if (jyt_turn.unrun_sent < JYT_UNRUN_SEND_LIMIT) return;
  jyt_turn.unrun_sent = 0;
  if (jyt_current_actor == actor) return;
  if (!atomic_load_explicit(&actor->scheduled, memory_order_seq_cst)) return;
  if (jyt_worker_pool.stats_enabled) atomic_fetch_add_explicit(&jyt_worker_pool.unrun_receiver_waits, 1, memory_order_relaxed);
  jyt_send_wait_for_unrun_receiver(actor);
}

/* Publishes a chain of `count` messages to a pooled actor and schedules it; releases the chain when the actor has exited. */
static void jyt_actor_deliver_chain(JytActor *actor, JytMessage *newest, JytMessage *oldest, unsigned int count) {
  if (!jyt_inbox_push_chain(actor, newest, oldest)) {
    JytMessage *m = newest;
    while (m) {
      JytMessage *next = jyt_inbox_next(m);
      jyt_message_release_and_recycle(m);
      m = next;
    }
    return;
  }
  if (jyt_worker_pool.profile_enabled) {
    atomic_fetch_add_explicit(&jyt_scheduler_profile.mailbox_enqueues, count, memory_order_relaxed);
    atomic_fetch_add_explicit(&jyt_scheduler_profile.mailbox_chain_publishes, 1, memory_order_relaxed);
  }
  jyt_actor_schedule_after_push(actor);
  unsigned char level = atomic_load_explicit(&actor->backlog_level, memory_order_relaxed);
  if (level & 0x80u) {
    jyt_turn.unrun_dest = NULL;
    if (level >= (0x80u | JYT_BACKLOG_HIGH_UNITS)) jyt_send_backpressure(actor);
  } else {
    jyt_send_note_unrun(actor, count);
  }
}

JYT_RT_INTERNAL void jyt_turn_flush_sends(void) {
  if (jyt_turn.dest) jyt_outbox_flush_slow();
  jyt_turn_flush_inline_next();
}

__attribute__((noinline)) static void jyt_outbox_flush_slow(void) {
  JytTurnState box = jyt_turn;
  jyt_turn.dest = NULL;
  jyt_turn.newest = NULL;
  jyt_turn.oldest = NULL;
  jyt_turn.count = 0;
  if (box.dest) { jyt_actor_deliver_chain(box.dest, box.newest, box.oldest, box.count); jyt_actor_unref(box.dest); }
}

__attribute__((noinline)) JYT_RT_INTERNAL void jyt_actor_enqueue_take(JytActor *actor, JytValue message) {
  if (!actor) { jyt_value_release(message); return; }
  if (actor->model == JYT_ACTOR_MODEL_REMOTE_PROXY) {
    jyt_outbox_flush();
    jyt_dist_proxy_send_take(actor, message);
    return;
  }
  /* Actor-owned-IO: reject an accidental (unarmed) raw governed io-handle up front, independent of actor
     liveness, so the programmer error always surfaces. An ARMED handle is NOT taken yet -- the structural
     take is deferred to the committed insertion below, so a failed enqueue leaves the sender's socket valid. */
  if (jyt_io_handle_is_governed_value(message) && !jyt_io_handle_is_transfer_armed(message)) {
    jyt_value_release(message);
    jyt_runtime_error("a socket/io-handle cannot cross an actor boundary by send; use Io.into_actor to transfer ownership explicitly");
    return;
  }
  if (JYT_ACTOR_IS_POOLED(actor) && !jyt_io_handle_is_governed_value(message)) {
    /* The common path: no lock. A message to an exited actor is released here, as before. */
    if (atomic_load_explicit(&actor->inbox, memory_order_acquire) == JYT_INBOX_CLOSED) {
      jyt_value_release(message);
      return;
    }
    JytValue isolated = jyt_value_isolate_owned(message);
    if (jyt_turn.batching && !jyt_value_is_stop(isolated)) {
      /* Inside an actor turn: pack <=16B messages into a contiguous JytMsgBatch so 64 sends share 1 node and 1 atomic exchange. */
      if (jyt_turn.dest != actor) {
        jyt_outbox_flush();
        atomic_fetch_add_explicit(&actor->refs, 1, memory_order_relaxed);
        jyt_turn.dest = actor;
      }
      /* Use a compact 48 B single JytMessage for the first send in a turn (optimal for 1-send ping-pong/ring),
       * then promote to a 64-slot inline <=16B JytMsgBatch on consecutive sends to the same actor (fan-in/burst). */
      JytMessage *cur = jyt_turn.newest;
      if (cur != NULL && jyt_inline_msg_can_pack(isolated)) {
        JytMsgBatch *batch = (cur->batch_count > 0u && cur->batch_count < JYT_MSG_BATCH_CAP)
            ? (JytMsgBatch *)cur
            : NULL;
        if (!batch) {
          batch = jyt_msg_batch_alloc();
          __atomic_store_n(&batch->hdr.next, cur, __ATOMIC_RELAXED);
          jyt_turn.newest = &batch->hdr;
        }
        jyt_inline_msg_pack(&batch->slots[batch->hdr.batch_count++], isolated);
      } else {
        JytMessage *node = jyt_message_alloc();
        node->value = isolated;
        __atomic_store_n(&node->next, cur, __ATOMIC_RELAXED);
        if (!cur) jyt_turn.oldest = node;
        jyt_turn.newest = node;
      }
      jyt_runnext_note_send();
      if (++jyt_turn.count >= JYT_OUTBOX_LIMIT) jyt_outbox_flush_slow();
    } else {
      JytMessage *node = jyt_message_alloc();
      node->value = isolated;
      jyt_outbox_flush();
      jyt_actor_deliver_chain(actor, node, node, 1);
    }
  } else {
    JytMessage *node = jyt_message_alloc();
    node->value = jyt_nil();
    node->next = NULL;
    jyt_outbox_flush();
    /* A thread-model receiver may be parked, and an armed io-handle must only be taken once insertion is certain: both go under the lock, which also keeps the inbox from closing in between. */
    jyt_actor_lock_profiled(actor, &jyt_scheduler_profile.mailbox_lock_wait_ns, &jyt_scheduler_profile.mailbox_lock_acquires);
    if (actor->joined || actor->exited || atomic_load_explicit(&actor->inbox, memory_order_acquire) == JYT_INBOX_CLOSED) {
      jyt_actor_unlock(actor);
      /* Enqueue FAILED: an armed governed handle was never taken. Disarm it (so a later accidental send still
         rejects) and release the message; the sender keeps a valid, usable, unpoisoned socket. */
      jyt_io_handle_disarm_transfer(message);
      jyt_value_release(message);
      jyt_message_recycle(node);
      return;
    }
    /* Committed to insertion: NOW isolate. For an armed governed io-handle this is the structural TAKE + source
       poison (I5 (b): the same isolating copy keeps the plain `refs` field sound under copy-on-write for JSON/array). */
    node->value = jyt_value_isolate_owned(message);
    jyt_inbox_push(actor, node);
    if (jyt_worker_pool.profile_enabled) {
      atomic_fetch_add_explicit(&jyt_scheduler_profile.mailbox_enqueues, 1, memory_order_relaxed);
      atomic_fetch_add_explicit(&jyt_scheduler_profile.mailbox_chain_publishes, 1, memory_order_relaxed);
    }
    if (JYT_ACTOR_IS_POOLED(actor)) jyt_actor_schedule_after_push(actor);
    else jyt_actor_wake_all(actor);
    jyt_actor_unlock(actor);
  }
  /* Send half; see the receive half in jyt_worker_run_actor for why it sits outside the lock. */
  if (jyt_violate_box_isolation_enabled) jyt_box_isolation_violation_touch();
}

JYT_RT_INTERNAL void jyt_actor_enqueue(JytActor *actor, JytValue message) {
  jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_SEND_CLONES, 1);
  jyt_actor_enqueue_take(actor, jyt_value_clone(message));
}


/* Safe under the lock: inbox nodes only leave the inbox through a lock holder, and pushes only add above the node read here. Messages a worker has taken for its current turn are not counted. */
static long jyt_actor_mailbox_depth_locked(JytActor *actor) {
  long depth = 0;
  for (JytMessage *m = actor->head; m; m = m->next)
    depth += m->batch_count ? (long)(m->batch_count - m->batch_head) : 1;
  JytMessage *top = atomic_load_explicit(&actor->inbox, memory_order_acquire);
  /* A link still being written ends the count early; the number is a snapshot either way. */
  for (JytMessage *m = top; m && m != JYT_INBOX_CLOSED && m != JYT_INBOX_LINK_PENDING; m = __atomic_load_n(&m->next, __ATOMIC_ACQUIRE))
    depth += m->batch_count ? (long)(m->batch_count - m->batch_head) : 1;
  return depth;
}

static const char *jyt_actor_status_locked(JytActor *actor) {
  if (actor->joined) return "joined";
  if (actor->exited) return "exited";
  if (actor->stopping) return "stopping";
  return "running";
}

/* Calibrated primitive costs (607 design 7c). Controls are written as multiples of these, so they stay
   correct as Hey gets faster and on any machine: `latency_target_ns: 1000 * Cost.job_item_ns()`.
   The values come from the calibration cache that `hey calibrate` writes for this toolchain build and
   this machine; until it exists they are the built-in medians, and `source` says which. The table is read
   once per process and never changes while it runs. */
typedef struct {
  long values[5];
  int calibrated;
  char *cache_path;
} JytCostTable;

static const char *const jyt_cost_names[5] = {"function_call_ns", "actor_message_ns", "pool_item_ns", "job_item_ns", "stream_element_ns"};
/* Built-in medians: owner E's suite and owner G's programs on the reference Mac (design 7c and 7d). */
static const long jyt_cost_builtin[5] = {1, 1040, 1260, 71000, 77000};
static JytCostTable jyt_costs;
static pthread_once_t jyt_costs_once = PTHREAD_ONCE_INIT;

/* Letters, digits, '.', '_' and '-' are kept; every other byte becomes '_', so the key is one path segment. */
static void jyt_cost_key_append(char *out, size_t cap, const char *part) {
  size_t at = strlen(out);
  if (at && at + 1 < cap) out[at++] = '-';
  for (const unsigned char *p = (const unsigned char *)part; *p && at + 1 < cap; p++) {
    unsigned char c = *p;
    out[at++] = (isalnum(c) || c == '.' || c == '_' || c == '-') ? (char)c : '_';
  }
  out[at] = '\0';
}

/* The machine half of the cache key: CPU model, core count and operating-system release. */
static void jyt_cost_machine_key(char *out, size_t cap) {
  out[0] = '\0';
  char model[256] = "unknown-cpu";
#if defined(__APPLE__)
  size_t size = sizeof(model);
  if (sysctlbyname("machdep.cpu.brand_string", model, &size, NULL, 0) != 0) snprintf(model, sizeof(model), "unknown-cpu");
#else
  FILE *info = fopen("/proc/cpuinfo", "r");
  if (info) {
    char line[512];
    while (fgets(line, sizeof(line), info)) {
      if (strncmp(line, "model name", 10) == 0) {
        char *colon = strchr(line, ':');
        if (colon) {
          colon++;
          while (*colon == ' ') colon++;
          colon[strcspn(colon, "\n")] = '\0';
          snprintf(model, sizeof(model), "%s", colon);
        }
        break;
      }
    }
    fclose(info);
  }
#endif
  jyt_cost_key_append(out, cap, model);
  char cores[32];
  snprintf(cores, sizeof(cores), "%ldcores", (long)sysconf(_SC_NPROCESSORS_ONLN));
  jyt_cost_key_append(out, cap, cores);
  struct utsname system_name;
  if (uname(&system_name) == 0) {
    jyt_cost_key_append(out, cap, system_name.sysname);
    jyt_cost_key_append(out, cap, system_name.release);
  }
}

/* <cache home>/calibration/<toolchain build id>/<machine key>.json. The cache home is JYT_CACHE_HOME
   when set, else the platform cache directory ($XDG_CACHE_HOME, ~/Library/Caches or ~/.cache) + /Hey. */
static char *jyt_cost_cache_path(void) {
  char home[4096];
  const char *cache_home = jyt_getenv_canon("JAYOTEE_CACHE_HOME", "JYT_CACHE_HOME", NULL);
  if (!cache_home || !*cache_home) cache_home = jyt_getenv_canon("JAYOTEE_CACHE_DIR", "JYT_CACHE_DIR", "JYT_CACHE_HOME");
  if (!cache_home || !*cache_home) cache_home = getenv("JYT_CACHE_DIR");
  if (cache_home && *cache_home) {
    snprintf(home, sizeof(home), "%s", cache_home);
  } else {
    const char *xdg = getenv("XDG_CACHE_HOME");
    const char *user = getenv("HOME");
    if (xdg && *xdg) snprintf(home, sizeof(home), "%s/Hey", xdg);
#if defined(__APPLE__)
    else snprintf(home, sizeof(home), "%s/Library/Caches/Hey", user && *user ? user : "/tmp");
#else
    else snprintf(home, sizeof(home), "%s/.cache/Hey", user && *user ? user : "/tmp");
#endif
  }
  char machine[512];
  jyt_cost_machine_key(machine, sizeof(machine));
  size_t length = strlen(home) + strlen(jyt_stdlib_archive_abi_id) + strlen(machine) + 32;
  char *path = (char *)jyt_xmalloc(length);
  snprintf(path, length, "%s/calibration/%s/%s.json", home, jyt_stdlib_archive_abi_id, machine);
  return path;
}

static void jyt_costs_load(void) {
  for (int i = 0; i < 5; i++) jyt_costs.values[i] = jyt_cost_builtin[i];
  jyt_costs.calibrated = 0;
  jyt_costs.cache_path = jyt_cost_cache_path();
  FILE *file = fopen(jyt_costs.cache_path, "rb");
  if (!file) return;
  char text[4096];
  size_t length = fread(text, 1, sizeof(text) - 1, file);
  fclose(file);
  text[length] = '\0';
  /* Parse flat {"function_call_ns":N,...} written by `hey calibrate`; ignore damaged files as a whole. */
  const char *p = text;
  while (*p && isspace((unsigned char)*p)) p++;
  if (*p != '{') return;
  p++;
  long read[5] = {0, 0, 0, 0, 0};
  int seen[5] = {0, 0, 0, 0, 0};
  for (;;) {
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == '}') { p++; break; }
    if (*p != '"') return;
    const char *kstart = ++p;
    while (*p && *p != '"' && *p != '\\') p++;
    if (*p != '"') return;
    size_t klen = (size_t)(p - kstart);
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p != ':') return;
    p++;
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p < '1' || *p > '9') return;
    errno = 0;
    char *end = NULL;
    long val = strtol(p, &end, 10);
    if (errno != 0 || end == p || val <= 0) return;
    p = end;
    for (int i = 0; i < 5; i++) {
      if (strlen(jyt_cost_names[i]) == klen && memcmp(kstart, jyt_cost_names[i], klen) == 0) {
        read[i] = val;
        seen[i] = 1;
      }
    }
    while (*p && isspace((unsigned char)*p)) p++;
    if (*p == ',') { p++; continue; }
    if (*p == '}') { p++; break; }
    return;
  }
  while (*p && isspace((unsigned char)*p)) p++;
  if (*p != '\0') return;
  for (int i = 0; i < 5; i++) {
    if (!seen[i]) return;
  }
  for (int i = 0; i < 5; i++) jyt_costs.values[i] = read[i];
  jyt_costs.calibrated = 1;
}

enum { JYT_COST_FUNCTION_CALL, JYT_COST_ACTOR_MESSAGE, JYT_COST_POOL_ITEM, JYT_COST_JOB_ITEM, JYT_COST_STREAM_ELEMENT };

JYT_RT_INTERNAL long jyt_cost_ns(int which) {
  pthread_once(&jyt_costs_once, jyt_costs_load);
  return jyt_costs.values[which];
}

JytValue jyt_cost_table_value(void) {
  pthread_once(&jyt_costs_once, jyt_costs_load);
  JytJsonObject *object = jyt_json_object_new();
  for (int i = 0; i < 5; i++) jyt_json_object_set_take(object, jyt_cost_names[i], jyt_int(jyt_costs.values[i]));
  jyt_json_object_set_take(object, "source", jyt_string(jyt_costs.calibrated ? "calibrated" : "built-in"));
  jyt_json_object_set_take(object, "cache_path", jyt_string(jyt_costs.cache_path));
  return jyt_json_value_take(object);
}

JytValue jyt_scheduler_info_value(void) {
  JytJsonObject *object = jyt_json_object_new();
  pthread_mutex_lock(&jyt_worker_pool.mutex);
  int started = jyt_worker_pool.started;
  size_t workers = jyt_worker_pool.thread_count;
  size_t sleeping_workers = atomic_load_explicit(&jyt_worker_pool.npidle, memory_order_relaxed);
  size_t running_workers = atomic_load_explicit(&jyt_worker_pool.running_workers, memory_order_relaxed);
  size_t spinning_workers = atomic_load_explicit(&jyt_worker_pool.spinning_workers, memory_order_relaxed);
  size_t parked_workers = atomic_load_explicit(&jyt_worker_pool.parked_workers, memory_order_relaxed);
  size_t max_spinning_workers = jyt_worker_pool.max_spinning_workers;
  unsigned long long sleep_events = atomic_load_explicit(&jyt_worker_pool.sleep_events, memory_order_relaxed);
  unsigned long long wake_signals = atomic_load_explicit(&jyt_worker_pool.wake_signals, memory_order_relaxed);
  jyt_json_object_set_take(object, "started", jyt_bool(started));
  jyt_json_object_set_take(object, "workers", jyt_int((long)workers));
  unsigned long long enqueued = 0;
  unsigned long long dequeued = 0;
  unsigned long long steals = 0;
  unsigned long long processed = 0;
  unsigned long long ready = 0;
  unsigned long long injection_enqueued = 0;
  unsigned long long injection_dequeued = 0;
  size_t injection_depth = 0;
  if (started) {
    JytWorkerQueue *injection = &jyt_worker_pool.injection;
    pthread_mutex_lock(&injection->mutex);
    injection_enqueued = injection->enqueued;
    injection_dequeued = injection->dequeued;
    injection_depth = atomic_load_explicit(&injection->depth, memory_order_relaxed);
    pthread_mutex_unlock(&injection->mutex);
    ready += injection_depth;
  }
  for (size_t i = 0; i < workers; i++) {
    JytWorkerStart *w = &jyt_worker_pool.starts[i];
    JytRunQueue *q = jyt_runq(i);
    unsigned int h = atomic_load_explicit(&q->head, memory_order_acquire);
    unsigned int t = atomic_load_explicit(&q->tail, memory_order_acquire);
    ready += (unsigned long long)(t - h) + (atomic_load_explicit(&q->runnext, memory_order_acquire) ? 1 : 0);
    enqueued += atomic_load_explicit(&w->enqueued, memory_order_relaxed);
    dequeued += atomic_load_explicit(&w->dequeued, memory_order_relaxed);
    steals += atomic_load_explicit(&w->steals, memory_order_relaxed);
    processed += atomic_load_explicit(&w->processed, memory_order_relaxed);
  }
  pthread_mutex_unlock(&jyt_worker_pool.mutex);
  unsigned long long max_ready = atomic_load_explicit(&jyt_worker_pool.max_ready_depth, memory_order_relaxed);
  if (ready > max_ready) max_ready = ready;
  jyt_json_object_set_take(object, "ready", jyt_int((long)ready));
  jyt_json_object_set_take(object, "max_ready", jyt_int((long)max_ready));
  jyt_json_object_set_take(object, "enqueued", jyt_int((long)enqueued));
  jyt_json_object_set_take(object, "dequeued", jyt_int((long)dequeued));
  jyt_json_object_set_take(object, "processed", jyt_int((long)processed));
  jyt_json_object_set_take(object, "steals", jyt_int((long)steals));
  jyt_json_object_set_take(object, "sleeping_workers", jyt_int((long)sleeping_workers));
  jyt_json_object_set_take(object, "running_workers", jyt_int((long)running_workers));
  jyt_json_object_set_take(object, "spinning_workers", jyt_int((long)spinning_workers));
  jyt_json_object_set_take(object, "parked_workers", jyt_int((long)parked_workers));
  jyt_json_object_set_take(object, "max_spinning_workers", jyt_int((long)max_spinning_workers));
  jyt_json_object_set_take(object, "injection_depth", jyt_int((long)injection_depth));
  jyt_json_object_set_take(object, "injection_enqueued", jyt_int((long)injection_enqueued));
  jyt_json_object_set_take(object, "injection_dequeued", jyt_int((long)injection_dequeued));
  jyt_json_object_set_take(object, "sleep_events", jyt_int((long)sleep_events));
  jyt_json_object_set_take(object, "wake_signals", jyt_int((long)wake_signals));
  jyt_json_object_set_take(object, "scheduler_generation", jyt_int(3));
  jyt_json_object_set_take(object, "queue_model", jyt_string("lock-free-worker-run-queues-with-runnext-and-global-injection"));
  jyt_json_object_set_take(object, "steal_policy", jyt_string("bounded-random-half-stealing-by-spinning-workers"));
  jyt_json_object_set_take(object, "turn_budget", jyt_int((long)JYT_ACTOR_TURN_BUDGET));
  jyt_json_object_set_take(object, "blocking_handoffs", jyt_int((long)atomic_load_explicit(&jyt_worker_pool.handoffs, memory_order_relaxed)));
  jyt_json_object_set_take(object, "monitor_rescues", jyt_int((long)atomic_load_explicit(&jyt_worker_pool.monitor_rescues, memory_order_relaxed)));
  jyt_json_object_set_take(object, "backpressure_waits", jyt_int((long)atomic_load_explicit(&jyt_worker_pool.backpressure_waits, memory_order_relaxed)));
  jyt_json_object_set_take(object, "unrun_receiver_waits", jyt_int((long)atomic_load_explicit(&jyt_worker_pool.unrun_receiver_waits, memory_order_relaxed)));
  jyt_json_object_set_take(object, "steal_probe_limit", jyt_int((long)jyt_worker_steal_probe_limit(workers)));
  jyt_json_object_set_take(object, "profile_enabled", jyt_bool(jyt_worker_pool.profile_enabled));
  JytJsonObject *profile = jyt_json_object_new();
  jyt_json_object_set_take(profile, "registry_lock_wait_ns", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.registry_lock_wait_ns, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "registry_lock_acquires", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.registry_lock_acquires, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "registry_nodes_scanned", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.registry_nodes_scanned, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "mailbox_lock_wait_ns", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.mailbox_lock_wait_ns, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "mailbox_lock_acquires", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.mailbox_lock_acquires, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "mailbox_enqueues", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.mailbox_enqueues, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "mailbox_chain_publishes", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.mailbox_chain_publishes, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "fiber_timer_parks", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.fiber_timer_parks, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "fiber_timer_insert_compares", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.fiber_timer_insert_compares, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "mailbox_dequeues", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.mailbox_dequeues, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "message_pool_lock_wait_ns", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.message_pool_lock_wait_ns, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "message_pool_lock_acquires", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.message_pool_lock_acquires, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "message_allocations", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.message_allocations, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "message_reuses", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.message_reuses, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "message_returns", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.message_returns, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "queue_lock_wait_ns", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.queue_lock_wait_ns, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "queue_lock_acquires", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.queue_lock_acquires, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "local_queue_pops", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.local_queue_pops, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "steal_attempts", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.steal_attempts, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "steal_lock_attempts", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.steal_lock_attempts, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "steal_empty_skips", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.steal_empty_skips, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "steal_successes", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.steal_successes, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "steal_probe_rounds", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.steal_probe_rounds, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "steal_full_sweeps", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.steal_full_sweeps, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "steal_batches", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.steal_batches, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "stolen_actors", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.stolen_actors, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "injection_enqueues", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.injection_enqueues, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "injection_drains", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.injection_drains, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "injection_actors", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.injection_actors, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "park_events", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.park_events, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "yield_events", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.yield_events, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "state_transitions", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.state_transitions, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "actor_turns", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.actor_turns, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "actor_turn_runtime_ns", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.actor_turn_runtime_ns, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "value_clone_calls", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.value_clone_calls, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "value_release_calls", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.value_release_calls, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "deep_value_clones", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.deep_value_clones, memory_order_relaxed)));
  jyt_json_object_set_take(profile, "refcount_value_clones", jyt_int((long)atomic_load_explicit(&jyt_scheduler_profile.refcount_value_clones, memory_order_relaxed)));
  jyt_json_object_set_take(object, "profile", jyt_json_value_take(profile));
  jyt_json_object_set_take(object, "costs", jyt_cost_table_value());
  return jyt_json_value_take(object);
}

JYT_RT_INTERNAL void jyt_scheduler_report_if_enabled(void) {
  if (!jyt_worker_pool.stats_enabled) return;
  JytValue stats = jyt_scheduler_info_value();
  char *text = jyt_value_to_owned_cstr(stats);
  fprintf(stderr, "%s %s\n", jyt_worker_pool.profile_enabled ? "JYT_SCHEDULER_PROFILE" : "JYT_SCHEDULER_STATS", text);
  free(text);
  jyt_value_release(stats);
}

/* Writes pid's supervisor facts into `object`, insertion-ordered (`full` = actor_info's block); takes the leaf supervisor-state mutex under the caller's locks. */
static void jyt_supervisor_state_emit_locked(JytJsonObject *object, unsigned long pid, int full) {
  pthread_mutex_lock(&jyt_supervisor_states_mutex);
  JytSupervisorState *state = jyt_supervisor_state_find_locked(pid);
  if (!state) {
    pthread_mutex_unlock(&jyt_supervisor_states_mutex);
    return;
  }
  jyt_json_object_set_take(object, "supervisor", jyt_bool(1));
  jyt_json_object_set_take(object, "strategy", jyt_string("one_for_one"));
  jyt_json_object_set_take(object, "child", jyt_string(state->child_name ? state->child_name : "unknown"));
  jyt_json_object_set_take(object, "child_pid", jyt_int((long)state->child_pid));
  if (full) {
    jyt_json_object_set_take(object, "last_event", jyt_string(state->last_event ? state->last_event : "unknown"));
    jyt_json_object_set_take(object, "last_reason", jyt_string(state->last_reason ? state->last_reason : "unknown"));
  }
  jyt_json_object_set_take(object, "restarts", jyt_int(state->restarts));
  if (full) {
    jyt_json_object_set_take(object, "max_restarts", jyt_int(state->max_restarts));
    jyt_json_object_set_take(object, "restart_window_ms", jyt_int(state->restart_window_ms));
    jyt_json_object_set_take(object, "restart_window_count", jyt_int(state->window_restarts));
  }
  pthread_mutex_unlock(&jyt_supervisor_states_mutex);
}

JytValue jyt_actor_info_value(JytValue actor_value) {
  if (actor_value.kind != JYT_ACTOR || !actor_value.as.actor_value) {
    jyt_runtime_error("actor_info expects an actor");
    jyt_value_release(actor_value);
    return jyt_nil();
  }
  JytActor *actor = actor_value.as.actor_value;
  JytJsonObject *object = jyt_json_object_new();
  jyt_actor_lock(actor);
  jyt_json_object_set_take(object, "pid", jyt_int((long)actor->pid));
  jyt_json_object_set_take(object, "name", jyt_string(jyt_actor_name_text(actor)));
  jyt_json_object_set_take(object, "status", jyt_string(jyt_actor_status_locked(actor)));
  jyt_json_object_set_take(object, "mailbox", jyt_int(jyt_actor_mailbox_depth_locked(actor)));
  jyt_json_object_set_take(object, "exit_reason", jyt_string(actor->exit_reason ? actor->exit_reason : ""));
  unsigned long info_pid = actor->pid;
  jyt_supervisor_state_emit_locked(object, info_pid, 1);
  jyt_actor_unlock(actor);
  jyt_json_object_set_take(object, "linked_pids", jyt_json_array_value_take(jyt_actor_linked_pids_array(info_pid)));
  if (actor->model == JYT_ACTOR_MODEL_REMOTE_PROXY) jyt_dist_proxy_emit_info(actor, object);
  jyt_value_release(actor_value);
  return jyt_json_value_take(object);
}

JytValue jyt_actor_pid_value(JytValue actor_value) {
  if (actor_value.kind != JYT_ACTOR || !actor_value.as.actor_value) {
    jyt_runtime_error("pid expects an actor");
    jyt_value_release(actor_value);
    return jyt_nil();
  }
  long pid = (long)actor_value.as.actor_value->pid;
  jyt_value_release(actor_value);
  return jyt_int(pid);
}

JytValue jyt_actor_by_pid_value(JytValue pid_value) {
  if (pid_value.kind != JYT_INT) {
    jyt_value_release(pid_value);
    return jyt_nil();
  }
  unsigned long pid = (unsigned long)pid_value.as.int_value;
  JytActor *actor = jyt_actor_registry_find(pid);
  int usable = 0;
  if (actor) {
    jyt_actor_lock(actor);
    usable = !actor->joined;
    jyt_actor_unlock(actor);
  }
  JytValue result = usable ? jyt_actor_value(actor) : jyt_nil();
  jyt_actor_unref(actor);
  jyt_value_release(pid_value);
  return result;
}

/* Waiters are owned by external caller stacks. Removal and reply delivery share
   one mutex, so a late reply cannot touch an expired stack or retained payload.
   IDs never repeat; overload fails before enqueueing. No request is retried. */
typedef struct JytActorCallWaiter {
  long id;
  JytActor *target;
  int ready;
  JytValue value;
  pthread_cond_t condition;
  struct JytActorCallWaiter *next;
} JytActorCallWaiter;

static pthread_mutex_t jyt_actor_calls_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytActorCallWaiter *jyt_actor_calls = NULL;
static size_t jyt_actor_calls_count = 0;
static long jyt_actor_call_next_id = 1;

JytValue jyt_actor_call_value(JytValue target_value, JytValue body, JytValue timeout_value) {
  const char *code = NULL;
  JytActor *target = NULL;
  long timeout_ms = timeout_value.kind == JYT_INT ? timeout_value.as.int_value : 0;
  if (jyt_current_actor) code = "actor_call_from_actor";
  else if (timeout_ms < 1 || timeout_ms > 3600000) code = "invalid_timeout";
  else {
    if (target_value.kind == JYT_ACTOR) { target = target_value.as.actor_value; if (target) atomic_fetch_add_explicit(&target->refs, 1, memory_order_relaxed); }
    else if (target_value.kind == JYT_INT && target_value.as.int_value > 0)
      target = jyt_actor_registry_find((unsigned long)target_value.as.int_value);
    if (target) {
      jyt_actor_lock(target);
      int live = !target->joined && !target->exited && !target->stopping;
      jyt_actor_unlock(target);
      if (!live) { jyt_actor_unref(target); target = NULL; }
    }
    if (!target) code = "actor_unavailable";
  }
  jyt_value_release(target_value);
  jyt_value_release(timeout_value);
  if (code) {
    jyt_value_release(body);
    return jyt_result_error_cstr(code, code);
  }
  if (target->model == JYT_ACTOR_MODEL_REMOTE_PROXY) {
    JytValue remote_res = jyt_dist_proxy_call(target, body, timeout_ms);
    jyt_actor_unref(target);
    return remote_res;
  }

  JytActorCallWaiter waiter = {0};
  waiter.target = target;
  waiter.value = jyt_nil();
  pthread_condattr_t attr;
  pthread_condattr_init(&attr);
#if !defined(__APPLE__)
  pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
#endif
  pthread_cond_init(&waiter.condition, &attr);
  pthread_condattr_destroy(&attr);
  unsigned long long deadline = jyt_now_ns() + (unsigned long long)timeout_ms * 1000000ULL;
  pthread_mutex_lock(&jyt_actor_calls_mutex);
  if (jyt_actor_calls_count >= 1024 || jyt_actor_call_next_id == LONG_MAX) {
    pthread_mutex_unlock(&jyt_actor_calls_mutex);
    pthread_cond_destroy(&waiter.condition);
    jyt_value_release(body);
    jyt_actor_unref(target);
    return jyt_result_error_cstr("actor_call_overloaded", "local actor call capacity exhausted");
  }
  waiter.id = jyt_actor_call_next_id++;
  waiter.next = jyt_actor_calls;
  jyt_actor_calls = &waiter;
  jyt_actor_calls_count++;
  pthread_mutex_unlock(&jyt_actor_calls_mutex);

  JytJsonObject *envelope = jyt_json_object_new();
  jyt_json_object_set_take(envelope, "kind", jyt_string("actor_call"));
  jyt_json_object_set_take(envelope, "reply_id", jyt_int(waiter.id));
  jyt_json_object_set_take(envelope, "body", body);
  jyt_actor_enqueue_take(target, jyt_json_value_take(envelope));
  jyt_actor_unref(target);

  /* The target may have landed in this worker's runnext: it can only run if this thread gives up the slot before waiting for its reply. */
  jyt_worker_before_blocking();
  pthread_mutex_lock(&jyt_actor_calls_mutex);
  while (!waiter.ready) {
    unsigned long long now = jyt_now_ns();
    if (now >= deadline) break;
    struct timespec until;
#if defined(__APPLE__)
    unsigned long long remaining = deadline - now;
    until.tv_sec = (time_t)(remaining / 1000000000ULL);
    until.tv_nsec = (long)(remaining % 1000000000ULL);
    int rc = pthread_cond_timedwait_relative_np(&waiter.condition, &jyt_actor_calls_mutex, &until);
#else
    until.tv_sec = (time_t)(deadline / 1000000000ULL);
    until.tv_nsec = (long)(deadline % 1000000000ULL);
    int rc = pthread_cond_timedwait(&waiter.condition, &jyt_actor_calls_mutex, &until);
#endif
    if (rc != 0 && rc != ETIMEDOUT && rc != EINTR) break;
  }
  JytActorCallWaiter **link = &jyt_actor_calls;
  while (*link != &waiter) link = &(*link)->next;
  *link = waiter.next;
  jyt_actor_calls_count--;
  pthread_mutex_unlock(&jyt_actor_calls_mutex);
  pthread_cond_destroy(&waiter.condition);
  if (waiter.ready) return jyt_result_ok_take(waiter.value);
  return jyt_result_error_cstr("actor_call_timeout", "deadline expired; operation outcome is unknown");
}

JytValue jyt_actor_reply_value(JytValue reply_id, JytValue value) {
  int delivered = 0;
  pthread_mutex_lock(&jyt_actor_calls_mutex);
  if (reply_id.kind == JYT_INT && jyt_current_actor) {
    for (JytActorCallWaiter *waiter = jyt_actor_calls; waiter; waiter = waiter->next) {
      if (waiter->id == reply_id.as.int_value && waiter->target == jyt_current_actor && !waiter->ready) {
        waiter->value = jyt_value_isolate_owned(value);
        value = jyt_nil();
        waiter->ready = 1;
        delivered = 1;
        pthread_cond_signal(&waiter->condition);
        break;
      }
    }
  }
  pthread_mutex_unlock(&jyt_actor_calls_mutex);
  jyt_value_release(reply_id);
  jyt_value_release(value);
  return jyt_bool(delivered);
}

JytValue *jyt_llvm_actor_call_value(JytValue *target, JytValue *body, JytValue *timeout) {
  return jyt_llvm_box_value(jyt_actor_call_value(target ? jyt_value_clone(*target) : jyt_nil(), body ? jyt_value_clone(*body) : jyt_nil(), timeout ? jyt_value_clone(*timeout) : jyt_nil()));
}

JytValue *jyt_llvm_actor_reply_value(JytValue *id, JytValue *value) {
  return jyt_llvm_box_value(jyt_actor_reply_value(id ? jyt_value_clone(*id) : jyt_nil(), value ? jyt_value_clone(*value) : jyt_nil()));
}

JytValue *jyt_llvm_actor_by_pid_value_i64(long pid) {
  return jyt_llvm_box_value(jyt_actor_by_pid_value(jyt_int(pid)));
}

/* jyt_actor_enqueue_by_pid BORROWS *message (enqueue takes the one clone); do not clone here. array_appends is the honest witness, not send_clones. */
long jyt_llvm_actor_send_pid_i64(long pid, JytValue *message) {
  if (pid <= 0) return 0;
  return jyt_actor_enqueue_by_pid((unsigned long)pid, message ? *message : jyt_nil()) ? 1 : 0;
}

/* L-ACT-36 Gap A: last-use move variant of send_pid. Always guards message->box_refs before stealing. */
long jyt_llvm_actor_send_pid_take_i64(long pid, JytValue *message) {
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(message);
  JytValue stolen = jyt_nil();
  if (message) {
    if (__builtin_expect(__atomic_load_n(&message->box_refs, __ATOMIC_ACQUIRE) != 0u, 0)) {
      stolen = jyt_value_clone(*message);
      jyt_llvm_release_value_ptr(message);
    } else {
      stolen = *message;
      message->kind = JYT_NIL;
      jyt_box_cell_retire(message);
    }
  }
  if (pid <= 0) {
    jyt_value_release(stolen);
    return 0;
  }
  return jyt_actor_enqueue_by_pid_take((unsigned long)pid, stolen) ? 1 : 0;
}

JYT_RT_INTERNAL int jyt_object_kind_is(JytValue object, const char *expected) {
  if (object.kind != JYT_JSON) return 0;
  JytValue kind = jyt_json_get_key_borrowed(&object, "kind");
  int ok = kind.kind == JYT_STRING && jyt_string_value_compare_cstr(&kind, expected ? expected : "") == 0;
  jyt_value_release(kind);
  return ok;
}

JytValue *jyt_llvm_string_range_value(const char *value, size_t length) {
  return jyt_llvm_box_value(jyt_string_from_range(value, length));
}

JytValue *jyt_llvm_int_value(int64_t value) {
  return jyt_llvm_box_int(value);
}


/* A record-MIR actor: slots are its `count` borrowed spawn arguments followed by `state_count` nil state
 * slots. With state, the init message is queued before the handle is returned, so the step runs the state
 * initialisers in the actor's own unit of work before any other message. */
/* Spawn a record actor whose slots are `parameters` owned argument values, then `states` nil states; an
 * actor with state is sent the init message that runs its initialisers. */
JYT_RT_INTERNAL JytValue jyt_actor_spawn_record_owned(const char *name, JytRecordActorStepFn step, size_t states, size_t parameters, JytValue *owned) {
  size_t slots = parameters + states;
  JytValue *values = slots ? (JytValue *)jyt_xmalloc(sizeof(JytValue) * slots) : NULL;
  for (size_t i = 0; i < slots; i++) values[i] = i < parameters ? owned[i] : jyt_nil();
  JytValue actor = jyt_actor_spawn_pooled_llvm_values_internal(name ? name : "actor", JYT_ACTOR_MODEL_POOLED_RECORD, (void *)step, slots, values);
  free(values);
  if (states && actor.kind == JYT_ACTOR && actor.as.actor_value) {
    JytValue init;
    memset(&init, 0, sizeof(init));
    init.kind = JYT_STOP;
    init.as.int_value = JYT_STOP_ACTOR_INIT;
    jyt_actor_enqueue(actor.as.actor_value, init);
  }
  return actor;
}

JytValue *jyt_llvm_actor_spawn_record_values(const char *name, JytRecordActorStepFn step, int64_t state_count, int64_t count, JytValue **args) {
  size_t parameters = count > 0 ? (size_t)count : 0;
  JytValue *owned = parameters ? (JytValue *)jyt_xmalloc(sizeof(JytValue) * parameters) : NULL;
  for (size_t i = 0; i < parameters; i++) {
    if (args && args[i]) {
      JYT_VALUE_SEMANTICS_VIOLATION_SITE(args[i]);  /* falsification-site actor-spawn-arg */
      owned[i] = jyt_value_clone(*args[i]);
    } else {
      owned[i] = jyt_nil();
    }
  }
  JytValue actor = jyt_actor_spawn_record_owned(name, step, state_count > 0 ? (size_t)state_count : 0, parameters, owned);
  free(owned);
  return jyt_llvm_box_value(actor);
}

JytValue *jyt_llvm_actor_spawn_definition_values(JytValue *definition, int64_t count, JytValue **args) {
  if (!definition || definition->kind != JYT_ACTOR_DEFINITION || !definition->as.callable_value) {
    jyt_runtime_error("spawn requires an actor definition");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytCallable *actor_def = definition->as.callable_value;
  if (!actor_def->actor_step) {
    jyt_runtime_error("unknown actor definition");
    return jyt_llvm_box_value(jyt_nil());
  }
  if (count != (int64_t)actor_def->arity) {
    char message[192];
    snprintf(message, sizeof(message), "actor %s expects %ld arguments",
             actor_def->name ? actor_def->name : "", actor_def->arity);
    jyt_runtime_error(message);
    return jyt_llvm_box_value(jyt_nil());
  }
  return jyt_llvm_actor_spawn_record_values(actor_def->name ? actor_def->name : "",
                                            actor_def->actor_step,
                                            actor_def->actor_state_count,
                                            count,
                                            args);
}

/* A Value the compiler typed Actor (an indexed element) is checked once here and returned as an owned box. */
JytValue *jyt_llvm_checked_actor_value(JytValue *value) {
  JytValue viewed = value ? *value : jyt_nil();
  if (viewed.kind != JYT_ACTOR) jyt_runtime_error("type mismatch: expected an Actor value");
  return jyt_llvm_box_value(jyt_value_clone(viewed));
}

JytValue *jyt_llvm_checked_callable_value(JytValue *value) {
  JytValue viewed = value ? *value : jyt_nil();
  if (viewed.kind != JYT_CALLABLE) jyt_runtime_error("type mismatch: expected a Callable value");
  return jyt_llvm_box_value(jyt_value_clone(viewed));
}

JytValue *jyt_llvm_checked_nil_value(JytValue *value) {
  JytValue viewed = value ? *value : jyt_nil();
  if (viewed.kind != JYT_NIL) jyt_runtime_error("type mismatch: expected nil");
  return jyt_llvm_box_value(jyt_nil());
}

/* The running record actor's slot `index`: an owned clone. Only that actor's turn reaches its slots. */
__attribute__((noinline)) JytValue *jyt_llvm_actor_slot_value(int64_t index) {
  JytActor *self = jyt_current_actor;
  if (!self || self->model != JYT_ACTOR_MODEL_POOLED_RECORD || index < 0) jyt_runtime_error("actor slot read outside its actor turn");
  return jyt_llvm_box_value(jyt_actor_arg_clone(self->arg, (size_t)index));
}

/* Borrows `value`; the slot keeps its own reference. */
/* The running record actor's state slot `index`, moved out for the turn: the turn's state is then the payload's
 * only owner, so an in-place update does not copy it. The turn stores the state back before it continues; a turn
 * that fails or exits ends the actor, whose slots are not read again. */
__attribute__((noinline)) JytValue *jyt_llvm_actor_slot_take(int64_t index) {
  JytActor *self = jyt_current_actor;
  if (!self || self->model != JYT_ACTOR_MODEL_POOLED_RECORD || index < 0) jyt_runtime_error("actor slot read outside its actor turn");
  return jyt_llvm_box_value(jyt_actor_arg_take(self->arg, (size_t)index));
}

__attribute__((noinline)) void jyt_llvm_actor_slot_store(int64_t index, JytValue *value) {
  JytActor *self = jyt_current_actor;
  if (!self || self->model != JYT_ACTOR_MODEL_POOLED_RECORD || index < 0) { jyt_runtime_error("actor slot write outside its actor turn"); return; }
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(value);  /* falsification-site actor-slot-store */
  jyt_actor_arg_set(self->arg, (size_t)index, value ? jyt_region_promote_value(*value) : jyt_nil());
}


/* Preserve tagged validation at the generic callable boundary. The canonical
 * builtin owns formatting and diagnostics; this ABI borrows caller carriers. */
JytValue *jyt_llvm_format_fixed_value(JytValue *value, JytValue *scale) {
  JytValue vv = value ? *value : jyt_nil();
  JytValue sv = scale ? *scale : jyt_nil();
  if (vv.kind == JYT_INT && sv.kind == JYT_INT && sv.as.int_value >= 0 && sv.as.int_value <= 9) {
    return jyt_llvm_box_value(jyt_string_from_str_owned(
        jyt_llvm_format_fixed_str((int64_t)vv.as.int_value, (int64_t)sv.as.int_value)));
  }
  return jyt_llvm_box_value(jyt_format_fixed_builtin(
      value ? jyt_value_clone(*value) : jyt_nil(),
      scale ? jyt_value_clone(*scale) : jyt_nil()));
}

long jyt_llvm_actor_value_is_stop(JytValue *value) {
  return value && jyt_value_is_stop(*value) ? 1 : 0;
}

long jyt_llvm_actor_value_is_init(JytValue *value) {
  return value && value->kind == JYT_STOP && value->as.int_value == JYT_STOP_ACTOR_INIT ? 1 : 0;
}

void jyt_llvm_actor_send_value_ptr(JytValue *actor, JytValue *message) {
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(message);  /* falsification-site actor-send-payload */
  if (__builtin_expect(actor && actor->kind == JYT_ACTOR && actor->as.actor_value != NULL, 1)) {
    JytActor *target = actor->as.actor_value;
    if (__builtin_expect(message != NULL &&
                         (message->kind == JYT_INT || message->kind == JYT_FLOAT ||
                          message->kind == JYT_BOOL || message->kind == JYT_NIL), 1)) {
      if (__builtin_expect(jyt_turn.batching && jyt_turn.dest == target &&
                           target->model != JYT_ACTOR_MODEL_REMOTE_PROXY, 1)) {
        JytMessage *cur = jyt_turn.newest;
        if (__builtin_expect(cur != NULL && cur->batch_count > 0u && cur->batch_count < JYT_MSG_BATCH_CAP, 1)) {
          JytMsgBatch *batch = (JytMsgBatch *)cur;
          jyt_inline_msg_pack(&batch->slots[cur->batch_count++], *message);
          jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_SEND_MOVES, 1);
          jyt_runnext_note_send();
          if (__builtin_expect(++jyt_turn.count >= JYT_OUTBOX_LIMIT, 0)) jyt_outbox_flush_slow();
          if (__builtin_expect(jyt_violate_box_isolation_enabled, 0)) jyt_box_isolation_violation_touch();
          return;
        }
      }
      jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_SEND_MOVES, 1);
      jyt_actor_enqueue_take(target, *message);
      return;
    }
    JytValue message_value = message ? jyt_value_clone(*message) : jyt_nil();
    jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_SEND_MOVES, 1);
    jyt_actor_enqueue_take(target, message_value);
    return;
  }
  JytValue message_value = message ? jyt_value_clone(*message) : jyt_nil();
  JytValue actor_value = actor ? jyt_value_clone(*actor) : jyt_nil();
  jyt_actor_send_move_value(actor_value, message_value);
  jyt_value_release(actor_value);
}

/* L-ACT-36 Gap A: compiled last-use unique-owner move on OP_ACTOR_SEND.
 * Consumes `message` (borrows `actor`). Soundness Invariant #1: ALWAYS checks message->box_refs
 * before stealing `*message` so shared/immortal boxes are never mutated or retired early. */
void jyt_llvm_actor_send_take_value_ptr(JytValue *actor, JytValue *message) {
  JYT_VALUE_SEMANTICS_VIOLATION_SITE(message);  /* falsification-site actor-send-payload */
  JytValue stolen = jyt_nil();
  if (message) {
    if (__builtin_expect(__atomic_load_n(&message->box_refs, __ATOMIC_ACQUIRE) != 0u, 0)) {
      stolen = jyt_value_clone(*message);
      jyt_llvm_release_value_ptr(message);
    } else {
      stolen = *message;
      message->kind = JYT_NIL;
      jyt_box_cell_retire(message);
    }
  }
  if (__builtin_expect(actor && actor->kind == JYT_ACTOR && actor->as.actor_value != NULL, 1)) {
    JytActor *target = actor->as.actor_value;
    if (__builtin_expect(stolen.kind == JYT_INT || stolen.kind == JYT_FLOAT ||
                         stolen.kind == JYT_BOOL || stolen.kind == JYT_NIL, 1)) {
      if (__builtin_expect(jyt_turn.batching && jyt_turn.dest == target &&
                           target->model != JYT_ACTOR_MODEL_REMOTE_PROXY, 1)) {
        JytMessage *cur = jyt_turn.newest;
        if (__builtin_expect(cur != NULL && cur->batch_count > 0u && cur->batch_count < JYT_MSG_BATCH_CAP, 1)) {
          JytMsgBatch *batch = (JytMsgBatch *)cur;
          jyt_inline_msg_pack(&batch->slots[cur->batch_count++], stolen);
          jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_SEND_MOVES, 1);
          jyt_runnext_note_send();
          if (__builtin_expect(++jyt_turn.count >= JYT_OUTBOX_LIMIT, 0)) jyt_outbox_flush_slow();
          if (__builtin_expect(jyt_violate_box_isolation_enabled, 0)) jyt_box_isolation_violation_touch();
          return;
        }
      }
    }
    jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_SEND_MOVES, 1);
    jyt_actor_enqueue_take(target, stolen);
    return;
  }
  jyt_value_release(stolen);
  jyt_runtime_error("send target is not an actor");
}

void jyt_llvm_actor_stop_value_ptr(JytValue *actor) {
  JytValue actor_value = actor ? jyt_value_clone(*actor) : jyt_nil();
  jyt_actor_stop_value(actor_value);
  jyt_value_release(actor_value);
}

void jyt_llvm_actor_join_value_ptr(JytValue *actor) {
  JytValue actor_value = actor ? jyt_value_clone(*actor) : jyt_nil();
  jyt_actor_join_value(actor_value);
  jyt_value_release(actor_value);
}

JytValue *jyt_llvm_actor_link_value(JytValue *left, JytValue *right) {
  JytValue l = left ? jyt_value_clone(*left) : jyt_nil();
  JytValue r = right ? jyt_value_clone(*right) : jyt_nil();
  return jyt_llvm_box_value(jyt_actor_link_values(l, r));
}

JytValue *jyt_llvm_actor_monitor_value_ptr(JytValue *actor) {
  JytValue a = actor ? jyt_value_clone(*actor) : jyt_nil();
  return jyt_llvm_box_value(jyt_actor_monitor_value(a));
}

JytValue *jyt_llvm_actor_monitor_to_value(JytValue *watcher, JytValue *target) {
  JytValue w = watcher ? jyt_value_clone(*watcher) : jyt_nil();
  JytValue t = target ? jyt_value_clone(*target) : jyt_nil();
  return jyt_llvm_box_value(jyt_actor_monitor_to_values(w, t));
}

JytValue *jyt_llvm_actor_monitor_info_value(JytValue *monitor_id) {
  JytValue id = monitor_id ? jyt_value_clone(*monitor_id) : jyt_nil();
  return jyt_llvm_box_value(jyt_actor_monitor_info_value(id));
}

JytValue *jyt_llvm_actor_info_value(JytValue *actor) {
  JytValue a = actor ? jyt_value_clone(*actor) : jyt_nil();
  return jyt_llvm_box_value(jyt_actor_info_value(a));
}

/* The sleep statement borrows its operand. Keep the existing numeric-kind
   validation and fractional-millisecond semantics rather than using the
   intentionally lenient to_i/to_f conversion operations. */
void jyt_llvm_sleep_value(JytValue *value) {
  JytValue viewed = value ? *value : jyt_nil();
  jyt_sleep_ms(viewed);
}

JytValue jyt_actor_link_values(JytValue left, JytValue right) {
  if (left.kind != JYT_ACTOR || !left.as.actor_value || right.kind != JYT_ACTOR || !right.as.actor_value) {
    jyt_runtime_error("link expects two actors");
    jyt_value_release(left);
    jyt_value_release(right);
    return jyt_bool(0);
  }
  unsigned long left_pid = left.as.actor_value->pid;
  unsigned long right_pid = right.as.actor_value->pid;
  if (left_pid == right_pid) {
    jyt_value_release(left);
    jyt_value_release(right);
    return jyt_bool(1);
  }
  pthread_mutex_lock(&jyt_link_monitor_mutex);
  for (JytActorLink *link = jyt_actor_links; link; link = link->next) {
    if ((link->left_pid == left_pid && link->right_pid == right_pid) || (link->left_pid == right_pid && link->right_pid == left_pid)) {
      pthread_mutex_unlock(&jyt_link_monitor_mutex);
      jyt_value_release(left);
      jyt_value_release(right);
      return jyt_bool(1);
    }
  }
  JytActorLink *link = (JytActorLink *)jyt_xmalloc(sizeof(JytActorLink));
  link->left_pid = left_pid;
  link->right_pid = right_pid;
  link->next = jyt_actor_links;
  jyt_actor_links = link;
  pthread_mutex_unlock(&jyt_link_monitor_mutex);
  if (left.as.actor_value->model == JYT_ACTOR_MODEL_REMOTE_PROXY ||
      right.as.actor_value->model == JYT_ACTOR_MODEL_REMOTE_PROXY) {
    jyt_dist_proxy_note_link(left.as.actor_value, right.as.actor_value);
  }
  jyt_value_release(left);
  jyt_value_release(right);
  return jyt_bool(1);
}

JytValue jyt_actor_monitor_value(JytValue actor_value) {
  if (actor_value.kind != JYT_ACTOR || !actor_value.as.actor_value) {
    jyt_runtime_error("monitor expects an actor");
    jyt_value_release(actor_value);
    return jyt_nil();
  }
  JytActor *actor = actor_value.as.actor_value;
  jyt_actor_lock(actor);
  unsigned long target_pid = actor->pid;
  char *target_name = jyt_strdup(jyt_actor_name_text(actor));
  int exited = actor->exited || actor->joined;
  char *reason = jyt_strdup(actor->exit_reason ? actor->exit_reason : (exited ? "exited" : "running"));
  jyt_actor_unlock(actor);

  pthread_mutex_lock(&jyt_link_monitor_mutex);
  JytMonitorEntry *entry = (JytMonitorEntry *)jyt_xmalloc(sizeof(JytMonitorEntry));
  entry->id = jyt_next_monitor_id++;
  entry->target_pid = target_pid;
  entry->watcher_pid = 0;
  entry->target_name = target_name;
  entry->event = jyt_strdup(exited ? "exit" : "monitoring");
  entry->reason = reason;
  entry->delivered = 0;
  entry->next = jyt_monitor_entries;
  jyt_monitor_entries = entry;
  unsigned long id = entry->id;
  pthread_mutex_unlock(&jyt_link_monitor_mutex);
  if (actor->model == JYT_ACTOR_MODEL_REMOTE_PROXY && !exited) {
    jyt_dist_proxy_note_monitor(actor, 0, id);
  }
  jyt_value_release(actor_value);
  return jyt_int((long)id);
}

JytValue jyt_actor_monitor_to_values(JytValue watcher_value, JytValue target_value) {
  if (watcher_value.kind != JYT_ACTOR || !watcher_value.as.actor_value || target_value.kind != JYT_ACTOR || !target_value.as.actor_value) {
    jyt_runtime_error("monitor_to expects watcher actor and target actor");
    jyt_value_release(watcher_value);
    jyt_value_release(target_value);
    return jyt_nil();
  }
  JytActor *watcher = watcher_value.as.actor_value;
  JytActor *target = target_value.as.actor_value;
  jyt_actor_lock(watcher);
  unsigned long watcher_pid = watcher->pid;
  jyt_actor_unlock(watcher);
  jyt_actor_lock(target);
  unsigned long target_pid = target->pid;
  char *target_name = jyt_strdup(jyt_actor_name_text(target));
  int exited = target->exited || target->joined;
  char *reason = jyt_strdup(target->exit_reason ? target->exit_reason : (exited ? "exited" : "running"));
  jyt_actor_unlock(target);

  pthread_mutex_lock(&jyt_link_monitor_mutex);
  JytMonitorEntry *entry = (JytMonitorEntry *)jyt_xmalloc(sizeof(JytMonitorEntry));
  entry->id = jyt_next_monitor_id++;
  entry->target_pid = target_pid;
  entry->watcher_pid = watcher_pid;
  entry->target_name = target_name;
  entry->event = jyt_strdup(exited ? "exit" : "monitoring");
  entry->reason = reason;
  entry->delivered = 0;
  entry->next = jyt_monitor_entries;
  jyt_monitor_entries = entry;
  unsigned long id = entry->id;
  JytValue immediate = jyt_nil();
  if (exited) {
    immediate = jyt_monitor_event_value(entry);
    entry->delivered = 1;
  }
  pthread_mutex_unlock(&jyt_link_monitor_mutex);
  if (immediate.kind != JYT_NIL) {
    jyt_actor_enqueue_by_pid(watcher_pid, immediate);
    jyt_value_release(immediate);
  } else if (target->model == JYT_ACTOR_MODEL_REMOTE_PROXY) {
    jyt_dist_proxy_note_monitor(target, watcher_pid, id);
  }
  jyt_value_release(watcher_value);
  jyt_value_release(target_value);
  return jyt_int((long)id);
}


JytValue jyt_actor_monitor_info_value(JytValue monitor_id) {
  if (monitor_id.kind != JYT_INT) {
    jyt_runtime_error("monitor_info expects a monitor id");
    jyt_value_release(monitor_id);
    return jyt_nil();
  }
  unsigned long id = (unsigned long)monitor_id.as.int_value;
  JytJsonObject *object = jyt_json_object_new();
  pthread_mutex_lock(&jyt_link_monitor_mutex);
  JytMonitorEntry *found = NULL;
  for (JytMonitorEntry *entry = jyt_monitor_entries; entry; entry = entry->next) {
    if (entry->id == id) { found = entry; break; }
  }
  if (found) {
    jyt_json_object_set_take(object, "monitor_id", jyt_int((long)found->id));
    jyt_json_object_set_take(object, "target_pid", jyt_int((long)found->target_pid));
    jyt_json_object_set_take(object, "watcher_pid", jyt_int((long)found->watcher_pid));
    jyt_json_object_set_take(object, "target_name", jyt_string(found->target_name));
    jyt_json_object_set_take(object, "event", jyt_string(found->event));
    jyt_json_object_set_take(object, "reason", jyt_string(found->reason));
    jyt_json_object_set_take(object, "delivered", jyt_bool(found->delivered));
  } else {
    jyt_json_object_set_take(object, "monitor_id", jyt_int((long)id));
    jyt_json_object_set_take(object, "event", jyt_string("unknown"));
    jyt_json_object_set_take(object, "reason", jyt_string("unknown_monitor"));
  }
  pthread_mutex_unlock(&jyt_link_monitor_mutex);
  jyt_value_release(monitor_id);
  return jyt_json_value_take(object);
}

JYT_RT_INTERNAL void jyt_actor_mark_system_hidden(JytValue actor_val) {
  if (actor_val.kind == JYT_ACTOR && actor_val.as.actor_value) {
    actor_val.as.actor_value->system_hidden = 1;
  }
}

JytValue jyt_actor_registry_json(void) {
  JytJsonArray *array = jyt_json_array_new();
  size_t actor_count = 0;
  JytActor **actors = jyt_actor_registry_snapshot(&actor_count);
  for (size_t index = 0; index < actor_count; index++) {
    JytActor *actor = actors[index];
    if (actor->system_hidden) {
      jyt_actor_unref(actor);
      continue;
    }
    JytJsonObject *object = jyt_json_object_new();
    jyt_actor_lock(actor);
    jyt_json_object_set_take(object, "pid", jyt_int((long)actor->pid));
    jyt_json_object_set_take(object, "name", jyt_string(jyt_actor_name_text(actor)));
    jyt_json_object_set_take(object, "status", jyt_string(jyt_actor_status_locked(actor)));
    jyt_json_object_set_take(object, "mailbox", jyt_int(jyt_actor_mailbox_depth_locked(actor)));
    jyt_json_object_set_take(object, "exit_reason", jyt_string(actor->exit_reason ? actor->exit_reason : ""));
    unsigned long registry_pid = actor->pid;
    jyt_supervisor_state_emit_locked(object, registry_pid, 0);
    jyt_actor_unlock(actor);
    jyt_json_object_set_take(object, "linked_pids", jyt_json_array_value_take(jyt_actor_linked_pids_array(registry_pid)));
    jyt_json_array_append_take(array, jyt_json_value_take(object));
    jyt_actor_unref(actor);
  }
  free(actors);
  return jyt_json_array_value_take(array);
}

JytValue jyt_process_tree_value(void) {
  JytJsonObject *object = jyt_json_object_new();
  jyt_json_object_set_take(object, "actors", jyt_actor_registry_json());
  jyt_json_object_set_take(object, "scheduler", jyt_scheduler_info_value());
  return jyt_json_value_take(object);
}

static JytActor *jyt_actor_new(const char *name, JytActorModel model, void *step, void *arg) {
  /* A child may be handed a receiver this turn already wrote to; the earlier mail must reach it first. */
  jyt_outbox_flush();
  JytActor *actor = (JytActor *)jyt_xmalloc(sizeof(JytActor));
  memset(actor, 0, sizeof(*actor));
  actor->pid = atomic_fetch_add_explicit(&jyt_next_actor_pid, 1, memory_order_relaxed);
  actor->name_id = jyt_actor_name_intern(name);
  atomic_init(&actor->inbox, NULL);
  actor->head = NULL;
  actor->tail = NULL;
  actor->exit_reason = NULL;
  actor->step = step;
  actor->arg = arg;
  actor->next_actor = NULL;
  actor->joined = 0;
  actor->stopping = 0;
  actor->exited = 0;
  atomic_init(&actor->scheduled, 0);
  atomic_init(&actor->backlog_level, 0);
  actor->model = (unsigned char)model;
  actor->system_hidden = 0;
  atomic_store_explicit(&actor->lock, 0u, memory_order_relaxed);
  actor->finished = 0;
  atomic_init(&actor->refs, 1u);
  return actor;
}




JYT_RT_INTERNAL int jyt_value_is_actor_init(JytValue value) {
  return value.kind == JYT_STOP && value.as.int_value == JYT_STOP_ACTOR_INIT;
}


JYT_RT_INTERNAL JytValue jyt_actor_spawn_pooled_llvm_values_internal(const char *name, int model, void *step, size_t count, JytValue values[]) {
  jyt_worker_pool_start();
  /* A parameterless spawn allocates no JytActorArgs (NULL means "no arguments" everywhere); footprint gated by test/gate_actor_footprint.sh against Pony's ~240 B. */
  JytActorArgs *args = NULL;
  if (count) {
    args = (JytActorArgs *)jyt_xmalloc(sizeof(JytActorArgs));
    args->count = count;
    args->values = (JytValue *)jyt_xmalloc(sizeof(JytValue) * count);
  }
  /* I5 (b): spawn arguments are read by the actor's own thread, so they take the same isolating copy as a mailbox message. See jyt_actor_enqueue_take. */
  for (size_t i = 0; i < count; i++) args->values[i] = jyt_value_isolate_owned(values[i]);

  JytActor *actor = jyt_actor_new(name, (JytActorModel)model, step, args);
  jyt_actor_registry_add(actor);
  return jyt_actor_value(actor);
}

void jyt_actor_send_value(JytValue actor, JytValue message) {
  if (actor.kind != JYT_ACTOR || !actor.as.actor_value) {
    jyt_runtime_error("send target is not an actor");
    return;
  }
  jyt_actor_enqueue(actor.as.actor_value, message);
}

void jyt_actor_send_move_value(JytValue actor, JytValue message) {
  if (actor.kind != JYT_ACTOR || !actor.as.actor_value) {
    jyt_value_release(message);
    jyt_runtime_error("send target is not an actor");
    return;
  }
  jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_SEND_MOVES, 1);
  jyt_actor_enqueue_take(actor.as.actor_value, message);
}

JYT_RT_INTERNAL void jyt_actor_release_joined_payload(JytActor *actor) {
  jyt_inbox_close(actor);
  JytMessage *message = actor->head;
  actor->head = NULL;
  actor->tail = NULL;
  while (message) {
    JytMessage *next = message->next;
    jyt_message_release_and_recycle(message);
    message = next;
  }
  if (actor->model == JYT_ACTOR_MODEL_POOLED_SUPERVISOR && actor->arg) {
    jyt_supervisor_spec_release(actor->arg);
    actor->arg = NULL;
  } else if (JYT_ACTOR_IS_POOLED(actor) && actor->arg) {
    jyt_actor_args_release(actor->arg);
    actor->arg = NULL;
  }
}

/* Exactly once, after the actor has exited and no turn of it is running: it leaves the registry and its links, and
 * its mail and arguments are released. Its record lives on while Actor values refer to it, and answers for it. */
static void jyt_actor_finish(JytActor *actor) {
  jyt_actor_lock(actor);
  if (actor->finished || !actor->exited) { jyt_actor_unlock(actor); return; }
  actor->finished = 1;
  jyt_actor_unlock(actor);
  jyt_mailbox_ceiling_forget(actor->pid);
  jyt_actor_registry_remove(actor);
  jyt_actor_links_remove_pid(actor->pid);
  jyt_actor_lock(actor);
  JytMessage *mail = NULL;
  jyt_inbox_close(actor);
  mail = actor->head;
  actor->head = NULL;
  actor->tail = NULL;
  void *arg = JYT_ACTOR_IS_POOLED(actor) ? actor->arg : NULL;
  if (arg) actor->arg = NULL;
  jyt_actor_unlock(actor);
  while (mail) {
    JytMessage *next = mail->next;
    jyt_message_release_and_recycle(mail);
    mail = next;
  }
  if (arg) {
    if (actor->model == JYT_ACTOR_MODEL_POOLED_SUPERVISOR) jyt_supervisor_spec_release(arg);
    else jyt_actor_args_release(arg);
  }
  /* The live reference. */
  jyt_actor_unref(actor);
}

JYT_RT_INTERNAL void jyt_actor_free_joined(JytActor *actor) {
  jyt_actor_finish(actor);
}

static unsigned long long jyt_actor_stop_grace_ns(void) {
  const char *env = getenv("JYT_ACTOR_STOP_GRACE_MS");
  if (!env || !*env) return 5000ULL * 1000000ULL;
  char *end = NULL;
  long ms = strtol(env, &end, 10);
  if (end == env || ms < 0) return 5000ULL * 1000000ULL;
  return (unsigned long long)ms * 1000000ULL;
}

static void jyt_actor_interrupt_running(JytActor *actor) {
  if (!actor) return;
  atomic_store_explicit(&actor->force_stop, 1, memory_order_release);
  jyt_netpoller_cancel_actor(actor);
  size_t count = jyt_worker_pool.thread_count;
  if (!jyt_worker_pool.started || !jyt_worker_pool.starts || count == 0) return;
  for (size_t i = 0; i < count; i++) {
    JytWorkerStart *w = &jyt_worker_pool.starts[i];
    pthread_mutex_lock(&w->bind_mutex);
    if (atomic_load_explicit(&w->running_actor, memory_order_acquire) == actor &&
        w->bound_guard && w->bound_reason) {
      if (!atomic_exchange_explicit(&w->stop_armed, 1, memory_order_acq_rel)) {
        (void)jyt_safepoint_interrupt_arm(w->bound_guard, w->bound_reason, JYT_UNIT_REASON_STOPPED);
      }
    }
    JytFiberThread *ft = (JytFiberThread *)w->bound_fibers;
    int woke_sleep = 0;
    if (ft && ft->timer_mutex_ready) {
      pthread_mutex_lock(&ft->timer_mutex);
      for (size_t s = 0; s < ft->sleep_count; s++) {
        if (ft->sleep_heap[s] && ft->sleep_heap[s]->actor == actor) {
          ft->sleep_heap[s]->wake_ns = 0;
          woke_sleep = 1;
        }
      }
      if (woke_sleep) {
        /* Rebuild min-heap order so wake_ns == 0 bubbles to index 0. */
        for (size_t s = ft->sleep_count / 2; s > 0; s--) {
          jyt_fiber_timer_sift_down_locked(ft, s - 1, ft->sleep_heap[s - 1]);
        }
        jyt_fiber_timer_sync_locked(ft);
      }
      pthread_mutex_unlock(&ft->timer_mutex);
    }
    pthread_mutex_unlock(&w->bind_mutex);
    if (woke_sleep) {
      pthread_mutex_lock(&w->park_mutex);
      w->notified = 1;
      pthread_cond_signal(&w->park_cond);
      pthread_mutex_unlock(&w->park_mutex);
    }
  }
}

void jyt_actor_stop_value
(JytValue actor_value) {
  if (actor_value.kind == JYT_NIL) return;
  if (actor_value.kind != JYT_ACTOR || !actor_value.as.actor_value) {
    jyt_runtime_error("stop target is not an actor");
    return;
  }
  JytActor *actor = actor_value.as.actor_value;

  jyt_actor_lock(actor);
  int already_joined = actor->joined;
  int already_stopping = actor->stopping;
  actor->stopping = 1;
  jyt_actor_unlock(actor);

  if (already_joined) return;
  if (!already_stopping) jyt_actor_enqueue(actor, jyt_stop_value());

  /* L-ACT-17/27: graceful drain (default 5s, JYT_ACTOR_STOP_GRACE_MS) followed by safepoint interrupt. */
  unsigned long long grace_ns = jyt_actor_stop_grace_ns();
  unsigned long long start_ns = jyt_now_ns();
  int interrupted = 0;
  jyt_actor_lock(actor);
  while (!actor->exited || atomic_load_explicit(&actor->scheduled, memory_order_seq_cst)) {
    unsigned long long now = jyt_now_ns();
    unsigned long long elapsed = now >= start_ns ? (now - start_ns) : 0ULL;
    if (elapsed >= grace_ns) {
      jyt_actor_unlock(actor);
      jyt_actor_interrupt_running(actor);
      interrupted = 1;
      jyt_actor_lock(actor);
      if (actor->exited && !atomic_load_explicit(&actor->scheduled, memory_order_seq_cst)) break;
      (void)jyt_actor_park_wait_timed(actor, 10000000ULL);
    } else {
      unsigned long long remain = grace_ns - elapsed;
      if (remain > 250000000ULL) remain = 250000000ULL;
      (void)jyt_actor_park_wait_timed(actor, remain);
    }
  }
  (void)interrupted;
  actor->joined = 1;
  jyt_actor_unlock(actor);
  jyt_actor_free_joined(actor);
}

void jyt_actor_join_value(JytValue actor_value) {
  if (actor_value.kind == JYT_NIL) return;
  if (actor_value.kind != JYT_ACTOR || !actor_value.as.actor_value) {
    jyt_runtime_error("join target is not an actor");
    return;
  }
  JytActor *actor = actor_value.as.actor_value;

  jyt_actor_lock(actor);
  int already_joined = actor->joined;
  jyt_actor_unlock(actor);
  if (already_joined) return;

  jyt_actor_lock(actor);
  while (!actor->exited || atomic_load_explicit(&actor->scheduled, memory_order_seq_cst)) jyt_actor_park_wait(actor);
  actor->joined = 1;
  jyt_actor_unlock(actor);
  jyt_actor_free_joined(actor);
}

__attribute__((noinline)) void jyt_actor_exit_self(JytActor *self) {
  if (!self) return;
  /* Mail this turn sent goes out before the exit becomes visible to joiners, monitors and links. */
  if (self == jyt_current_actor) jyt_turn.batching = 0;
  jyt_outbox_flush();
  /* Tells the worker running this turn to stop handing the actor further messages from its batch. */
  if (self == jyt_current_actor) jyt_current_actor_exited = 1;
  jyt_actor_lock(self);
  self->exited = 1;
  jyt_inbox_close(self);
  if (!self->exit_reason || !*self->exit_reason) jyt_actor_set_exit_reason_locked(self, "exit");
  unsigned long pid = self->pid;
  jyt_actor_wake_all(self);
  const char *reason = self->exit_reason ? self->exit_reason : "exit";
  char *reason_copy = jyt_strdup(reason);
  jyt_actor_unlock(self);
  jyt_monitor_notify_exit(pid, reason_copy);
  jyt_link_propagate_exit(pid, reason_copy);
  free(reason_copy);
}

/* A copy of the actor's exit reason ("exited" when it has none); the caller frees it. */
static char *jyt_actor_exit_reason_copy(JytValue actor_value) {
  if (actor_value.kind != JYT_ACTOR || !actor_value.as.actor_value) return jyt_strdup("exited");
  JytActor *actor = actor_value.as.actor_value;
  jyt_actor_lock(actor);
  char *copy = jyt_strdup(actor->exit_reason && *actor->exit_reason ? actor->exit_reason : "exited");
  jyt_actor_unlock(actor);
  return copy;
}

int jyt_actor_done_value(JytValue actor_value) {
  if (actor_value.kind != JYT_ACTOR || !actor_value.as.actor_value) return 1;
  JytActor *actor = actor_value.as.actor_value;
  jyt_actor_lock(actor);
  int done = actor->exited || actor->joined;
  jyt_actor_unlock(actor);
  return done;
}

/* Records the latest supervision event in the pid-keyed side table; takes the supervisor-state mutex itself (no `_locked` caller contract any more). */
static void jyt_supervisor_set_event(JytActor *self, const char *event, const char *reason, JytValue child) {
  pthread_mutex_lock(&jyt_supervisor_states_mutex);
  JytSupervisorState *state = jyt_supervisor_state_ensure_locked(self->pid);
  free(state->last_event);
  free(state->last_reason);
  state->last_event = jyt_strdup(event ? event : "unknown");
  state->last_reason = jyt_strdup(reason ? reason : "unknown");
  jyt_supervisor_set_child_locked(state, (child.kind == JYT_ACTOR && child.as.actor_value) ? child.as.actor_value->pid : 0);
  pthread_mutex_unlock(&jyt_supervisor_states_mutex);
}

static JytValue jyt_supervisor_start_child(JytSupervisorArgs *spec) {
  JytValue *clones = spec->arg_count ? (JytValue *)jyt_xmalloc(sizeof(JytValue) * spec->arg_count) : NULL;
  for (size_t i = 0; i < spec->arg_count; i++) clones[i] = jyt_value_clone(spec->args[i]);
  JytValue child = jyt_actor_spawn_record_owned(spec->child_name, spec->record_step, spec->record_states, spec->arg_count, clones);
  free(clones);
  return child;
}

/* Starts a child and names it in the side table. A child that ended before the table named it would never be
 * noticed, so that case sends the supervisor its own child-down message. */
static void jyt_supervisor_launch(JytActor *self, JytSupervisorArgs *spec, const char *reason) {
  spec->child = jyt_supervisor_start_child(spec);
  jyt_supervisor_set_event(self, "started", reason, spec->child);
  if (jyt_actor_done_value(spec->child)) {
    JytValue down = {0};
    down.kind = JYT_STOP;
    down.as.int_value = JYT_STOP_CHILD_DOWN;
    jyt_actor_enqueue(self, down);
  }
}

/* A supervisor ends; its child has already ended. */
static void jyt_supervisor_end(JytActor *self, const char *reason) {
  jyt_actor_lock(self);
  if (!self->exit_reason || !*self->exit_reason) jyt_actor_set_exit_reason_locked(self, reason);
  jyt_actor_unlock(self);
  jyt_actor_exit_self(self);
}

/* Lets go of an ended child. A thread-model child's thread is reaped; a pooled child's record goes with its last handle. */
static void jyt_supervisor_drop_child(JytSupervisorArgs *spec) {
  JytValue child = spec->child;
  spec->child = jyt_nil();
  if (child.kind == JYT_ACTOR && child.as.actor_value && !JYT_ACTOR_IS_POOLED(child.as.actor_value)) jyt_actor_join_value(child);
  jyt_value_release(child);
}

/* A supervisor is a pooled actor: one turn per message, and no OS thread of its own. Stopping it keeps its meaning --
 * `stop sup` returns only after the child has exited -- without blocking a thread: the stop asks the child to stop
 * and the supervisor stays alive; the child's exit notice is the turn that ends the supervisor, and the stopper
 * waits on the supervisor's exit through the runtime's usual park. */
static void jyt_supervisor_step(JytActor *self, void *arg, JytValue msg) {
  JytSupervisorArgs *spec = (JytSupervisorArgs *)arg;
  if (jyt_value_is_actor_init(msg)) {
    /* Having an entry in the supervisor side table IS being a supervisor; it replaces the old is_supervisor flag. */
    pthread_mutex_lock(&jyt_supervisor_states_mutex);
    JytSupervisorState *state = jyt_supervisor_state_ensure_locked(self->pid);
    free(state->child_name);
    state->child_name = jyt_strdup(spec->child_name);
    state->max_restarts = spec->max_restarts;
    state->restart_window_ms = spec->restart_window_ms;
    state->window_restarts = 0;
    state->window_started_ns = 0;
    state->restarts = 0;
    pthread_mutex_unlock(&jyt_supervisor_states_mutex);
    jyt_supervisor_launch(self, spec, "child_started");
    return;
  }
  if (jyt_value_is_stop(msg)) {
    jyt_value_release(msg);
    if (spec->stopping) return;
    spec->stopping = 1;
    if (jyt_actor_done_value(spec->child)) {
      jyt_supervisor_drop_child(spec);
      jyt_supervisor_end(self, "stopped");
      return;
    }
    JytActor *child = spec->child.as.actor_value;
    jyt_actor_lock(child);
    int already_stopping = child->stopping;
    child->stopping = 1;
    jyt_actor_unlock(child);
    if (!already_stopping) jyt_actor_enqueue(child, jyt_stop_value());
    return;
  }
  if (spec->stopping) {
    jyt_value_release(msg);
    if (jyt_actor_done_value(spec->child)) {
      jyt_supervisor_drop_child(spec);
      jyt_supervisor_end(self, "stopped");
    }
    return;
  }

  int child_down = jyt_value_is_child_down(msg);
  if (jyt_actor_done_value(spec->child)) {
    char *child_reason = jyt_actor_exit_reason_copy(spec->child);
    unsigned long long now_ns = jyt_now_ns();
    pthread_mutex_lock(&jyt_supervisor_states_mutex);
    JytSupervisorState *window = jyt_supervisor_state_ensure_locked(self->pid);
    if (window->window_started_ns == 0 || (now_ns - window->window_started_ns) > (unsigned long long)spec->restart_window_ms * 1000000ULL) {
      window->window_started_ns = now_ns;
      window->window_restarts = 0;
    }
    int over_limit = spec->max_restarts >= 0 && window->window_restarts >= spec->max_restarts;
    if (!over_limit) {
      window->window_restarts++;
      window->restarts = ++spec->restarts;
    }
    pthread_mutex_unlock(&jyt_supervisor_states_mutex);
    if (over_limit) {
      jyt_supervisor_set_event(self, "limit_reached", child_reason, spec->child);
      free(child_reason);
      jyt_supervisor_drop_child(spec);
      jyt_value_release(msg);
      jyt_stdout_flush_before_diagnostic();
      fprintf(stderr, "hey: supervisor (pid %lu) reached its restart limit; ending with an error\n", self->pid);
      jyt_supervisor_end(self, "error: supervisor restart limit reached");
      return;
    }
    jyt_supervisor_set_event(self, "restart", child_reason, spec->child);
    free(child_reason);
    jyt_supervisor_drop_child(spec);
    jyt_supervisor_launch(self, spec, "child_restarted");
  }
  if (child_down) return;

  jyt_actor_send_value(spec->child, msg);
  jyt_value_release(msg);
}

static void jyt_supervisor_spec_release(void *arg) {
  JytSupervisorArgs *spec = (JytSupervisorArgs *)arg;
  if (!spec) return;
  jyt_value_release(spec->child);
  for (size_t i = 0; i < spec->arg_count; i++) jyt_value_release(spec->args[i]);
  free(spec->args);
  free((char *)spec->child_name);
  free(spec);
}

/* Takes ownership of the values: each is isolated, because restarted children run on other threads and each start
 * takes its own copy. The worker pool starts here, on the spawning thread, as an ordinary pooled spawn's does. */
static JytValue jyt_supervisor_spawn_spec(const char *name, JytRecordActorStepFn record_step, size_t record_states,
                                          size_t count, JytValue values[], int max_restarts) {
  JytSupervisorArgs *spec = (JytSupervisorArgs *)jyt_xmalloc(sizeof(JytSupervisorArgs));
  spec->child_name = jyt_strdup(name ? name : "actor");
  spec->record_step = record_step;
  spec->record_states = record_states;
  spec->arg_count = count;
  spec->args = count ? (JytValue *)jyt_xmalloc(sizeof(JytValue) * count) : NULL;
  for (size_t i = 0; i < count; i++) spec->args[i] = jyt_value_isolate_owned(values[i]);
  spec->max_restarts = max_restarts;
  spec->restart_window_ms = 5000;
  spec->child = jyt_nil();
  spec->restarts = 0;
  spec->stopping = 0;
  jyt_worker_pool_start();
  JytActor *actor = jyt_actor_new("supervisor", JYT_ACTOR_MODEL_POOLED_SUPERVISOR, (void *)jyt_supervisor_step, spec);
  jyt_actor_registry_add(actor);
  JytValue init;
  memset(&init, 0, sizeof(init));
  init.kind = JYT_STOP;
  init.as.int_value = JYT_STOP_ACTOR_INIT;
  jyt_actor_enqueue(actor, init);
  return jyt_actor_value(actor);
}

/* `await handles, timeout_ms, tag` in a record actor's turn: the running actor watches the handles, and the
 * turn then ends. The registration builtin takes its operands, so the borrowed ones are cloned for it. */
void jyt_llvm_actor_await(JytValue *handles, JytValue *timeout_ms, JytValue *tag) {
  JytActor *self = jyt_current_actor;
  if (!self || self->model != JYT_ACTOR_MODEL_POOLED_RECORD) {
    jyt_runtime_error("await outside its actor turn");
    return;
  }
  JytValue registration = jyt_io_select_async_builtin(jyt_value_clone(handles ? *handles : jyt_nil()),
                                                      jyt_value_clone(timeout_ms ? *timeout_ms : jyt_nil()),
                                                      jyt_actor_value(self),
                                                      jyt_value_clone(tag ? *tag : jyt_nil()));
  jyt_value_release(registration);
}

/* L-ACT-36 Gap A: last-use move variant of await consuming `tag` with box_refs guard. */
void jyt_llvm_actor_await_take(JytValue *handles, JytValue *timeout_ms, JytValue *tag) {
  JytValue tag_val = jyt_nil();
  if (tag) {
    if (__builtin_expect(__atomic_load_n(&tag->box_refs, __ATOMIC_ACQUIRE) != 0u, 0)) {
      tag_val = jyt_value_clone(*tag);
      jyt_llvm_release_value_ptr(tag);
    } else {
      tag_val = *tag;
      tag->kind = JYT_NIL;
      jyt_box_cell_retire(tag);
    }
  }
  JytActor *self = jyt_current_actor;
  if (!self || self->model != JYT_ACTOR_MODEL_POOLED_RECORD) {
    jyt_value_release(tag_val);
    jyt_runtime_error("await outside its actor turn");
    return;
  }
  JytValue registration = jyt_io_select_async_builtin(jyt_value_clone(handles ? *handles : jyt_nil()),
                                                      jyt_value_clone(timeout_ms ? *timeout_ms : jyt_nil()),
                                                      jyt_actor_value(self),
                                                      tag_val);
  jyt_value_release(registration);
}

/* `supervise Actor(args) max n` for a compiled record actor: the supervisor restarts its record child, at most
 * n times in its restart window, each time from its own isolated copy of the arguments. */
JytValue *jyt_llvm_actor_supervise_record(const char *name, JytRecordActorStepFn step, int64_t state_count, int64_t count, JytValue **args, JytValue *maximum) {
  JytValue limit = maximum ? *maximum : jyt_nil();
  if (limit.kind != JYT_INT) {
    jyt_runtime_error("supervise max expects an integer expression");
    return jyt_llvm_box_value(jyt_nil());
  }
  size_t arg_count = count > 0 ? (size_t)count : 0;
  JytValue *clones = arg_count ? (JytValue *)jyt_xmalloc(sizeof(JytValue) * arg_count) : NULL;
  for (size_t i = 0; i < arg_count; i++) clones[i] = (args && args[i]) ? jyt_value_clone(*args[i]) : jyt_nil();
  JytValue supervisor = jyt_supervisor_spawn_spec(name, step, state_count > 0 ? (size_t)state_count : 0, arg_count, clones, (int)limit.as.int_value);
  free(clones);
  return jyt_llvm_box_value(supervisor);
}

JytValue *jyt_llvm_actor_supervise_definition_values(JytValue *definition, int64_t count, JytValue **args, JytValue *maximum) {
  if (!definition || definition->kind != JYT_ACTOR_DEFINITION || !definition->as.callable_value) {
    jyt_runtime_error("supervise requires an actor definition");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytCallable *actor_def = definition->as.callable_value;
  if (!actor_def->actor_step) {
    jyt_runtime_error("unknown actor definition");
    return jyt_llvm_box_value(jyt_nil());
  }
  if (count != (int64_t)actor_def->arity) {
    char message[192];
    snprintf(message, sizeof(message), "actor %s expects %ld arguments",
             actor_def->name ? actor_def->name : "", actor_def->arity);
    jyt_runtime_error(message);
    return jyt_llvm_box_value(jyt_nil());
  }
  return jyt_llvm_actor_supervise_record(actor_def->name ? actor_def->name : "",
                                         actor_def->actor_step,
                                         actor_def->actor_state_count,
                                         count,
                                         args,
                                         maximum);
}

/* The actors spawn_named and supervise_named may name. MIR registers each actor of the module, from its typed
 * declaration, before the call that looks one up; registering a label again keeps the first record. */
typedef struct {
  const char *label;
  JytRecordActorStepFn step;
  int64_t state_count;
  int64_t parameter_count;
} JytNamedActorSpec;

static pthread_mutex_t jyt_named_actor_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytNamedActorSpec *jyt_named_actor_specs;
static size_t jyt_named_actor_spec_count;
static size_t jyt_named_actor_spec_capacity;

void jyt_llvm_actor_name_register(const char *label, JytRecordActorStepFn step, int64_t state_count, int64_t parameter_count) {
  if (!label || !step) jyt_runtime_error("actor name registration lacks its label or step");
  pthread_mutex_lock(&jyt_named_actor_mutex);
  for (size_t i = 0; i < jyt_named_actor_spec_count; i++) {
    if (strcmp(jyt_named_actor_specs[i].label, label) == 0) {
      jyt_named_actor_specs[i] = (JytNamedActorSpec){label, step, state_count, parameter_count};
      pthread_mutex_unlock(&jyt_named_actor_mutex);
      return;
    }
  }
  if (jyt_named_actor_spec_count == jyt_named_actor_spec_capacity) {
    size_t capacity = jyt_named_actor_spec_capacity ? jyt_named_actor_spec_capacity * 2 : 8;
    jyt_named_actor_specs = (JytNamedActorSpec *)jyt_xrealloc(jyt_named_actor_specs, capacity * sizeof(JytNamedActorSpec));
    jyt_named_actor_spec_capacity = capacity;
  }
  jyt_named_actor_specs[jyt_named_actor_spec_count++] = (JytNamedActorSpec){label, step, state_count, parameter_count};
  pthread_mutex_unlock(&jyt_named_actor_mutex);
}

/* The registered actor `name` names, with the interpreter's diagnostics: a non-String name, an unknown actor and
 * an actor that takes parameters each fail the unit of work. */
static int jyt_named_actor_lookup(JytValue *name, const char *operation, JytNamedActorSpec *out) {
  JytValue viewed = name ? *name : jyt_nil();
  char buffer[256];
  if (viewed.kind != JYT_STRING) {
    snprintf(buffer, sizeof(buffer), "%s expects an actor name string", operation);
    jyt_runtime_error(buffer);
    return 0;
  }
  JytNamedActorSpec found = {0};
  int matched = 0;
  pthread_mutex_lock(&jyt_named_actor_mutex);
  for (size_t i = 0; i < jyt_named_actor_spec_count && !matched; i++) {
    if (jyt_string_value_compare_cstr(&viewed, jyt_named_actor_specs[i].label) == 0) {
      found = jyt_named_actor_specs[i];
      matched = 1;
    }
  }
  pthread_mutex_unlock(&jyt_named_actor_mutex);
  if (!matched) {
    char *copy = jyt_value_to_owned_cstr(viewed);
    snprintf(buffer, sizeof(buffer), "unknown actor: %s", copy);
    free(copy);
    jyt_runtime_error(buffer);
    return 0;
  }
  if (found.parameter_count != 0) {
    snprintf(buffer, sizeof(buffer), "%s currently supports zero-argument actor specs", operation);
    jyt_runtime_error(buffer);
    return 0;
  }
  *out = found;
  return 1;
}

JytValue *jyt_llvm_actor_spawn_named(JytValue *name) {
  JytNamedActorSpec spec;
  if (!jyt_named_actor_lookup(name, "spawn_named", &spec)) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_actor_spawn_record_values(spec.label, spec.step, spec.state_count, 0, NULL);
}

JytValue *jyt_llvm_actor_supervise_named(JytValue *name, JytValue *maximum) {
  JytValue limit = maximum ? *maximum : jyt_nil();
  JytValue viewed = name ? *name : jyt_nil();
  if (viewed.kind != JYT_STRING) {
    jyt_runtime_error("supervise_named expects an actor name string");
    return jyt_llvm_box_value(jyt_nil());
  }
  if (limit.kind != JYT_INT) {
    jyt_runtime_error("supervise_named max expects an integer");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytNamedActorSpec spec;
  if (!jyt_named_actor_lookup(name, "supervise_named", &spec)) return jyt_llvm_box_value(jyt_nil());
  return jyt_llvm_actor_supervise_record(spec.label, spec.step, spec.state_count, 0, NULL, maximum);
}

const char *jyt_actor_name(JytActor *actor) {
  return actor ? jyt_actor_name_text(actor) : "unknown";
}



JYT_RT_INTERNAL JytValue jyt_current_actor_arg_clone(size_t index) {
  return jyt_current_actor ? jyt_actor_arg_clone(jyt_current_actor->arg, index) : jyt_nil();
}

/* ---- v614a D4: Location-Transparent Distributed Actors, Remote Proxies, Monitors & Links ---- */

typedef struct JytRemoteActorProxyEntry {
  unsigned long local_proxy_pid;
  JytActor *actor;
  char *node_name;
  char *node_host;
  long node_port;
  char *node_incarnation;
  long remote_pid;
  char *actor_name;
  struct JytRemoteActorProxyEntry *next;
} JytRemoteActorProxyEntry;

static pthread_mutex_t jyt_dist_actor_mutex = PTHREAD_MUTEX_INITIALIZER;
static int jyt_dist_node_active = 0;
static char *jyt_dist_node_name = NULL;
static char *jyt_dist_node_host = NULL;
static long jyt_dist_node_port = 0;
static char *jyt_dist_node_incarnation = NULL;
static JytRemoteActorProxyEntry *jyt_dist_proxies = NULL;
static JytValue jyt_dist_actor_hook_fn = {0};
static int jyt_dist_actor_hook_set = 0;

static char *jyt_dist_dup_range(const char *s, size_t n) {
  char *p = (char *)jyt_xmalloc(n + 1u);
  if (n > 0 && s) memcpy(p, s, n);
  p[n] = '\0';
  return p;
}

static char *jyt_dist_json_cstr_dup(JytJsonObject *obj, const char *key, const char *fallback) {
  if (!obj) return jyt_strdup(fallback ? fallback : "");
  JytValue *v = jyt_json_find_value(obj, key);
  if (v && v->kind == JYT_STRING) {
    return jyt_dist_dup_range(jyt_string_value_data(v), jyt_string_value_length(v));
  }
  return jyt_strdup(fallback ? fallback : "");
}

static long jyt_dist_json_long(JytJsonObject *obj, const char *key, long fallback) {
  if (!obj) return fallback;
  JytValue *v = jyt_json_find_value(obj, key);
  int64_t out = fallback;
  if (v && jyt_mi_fits_i64(v, &out)) return (long)out;
  return fallback;
}

static JytRemoteActorProxyEntry *jyt_dist_find_proxy_by_pid_locked(unsigned long pid) {
  for (JytRemoteActorProxyEntry *e = jyt_dist_proxies; e; e = e->next) {
    if (e->local_proxy_pid == pid) return e;
  }
  return NULL;
}

static JytActor *jyt_dist_intern_proxy(const char *node_name, size_t nn_len,
                                       const char *node_host, size_t nh_len,
                                       long node_port,
                                       const char *node_inc, size_t ni_len,
                                       long remote_pid,
                                       const char *actor_name, size_t an_len) {
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  for (JytRemoteActorProxyEntry *e = jyt_dist_proxies; e; e = e->next) {
    if (e->remote_pid == remote_pid &&
        strlen(e->node_name) == nn_len && memcmp(e->node_name, node_name, nn_len) == 0 &&
        strlen(e->node_incarnation) == ni_len && memcmp(e->node_incarnation, node_inc, ni_len) == 0 &&
        strlen(e->actor_name) == an_len && (an_len == 0 || memcmp(e->actor_name, actor_name, an_len) == 0)) {
      JytActor *found = e->actor;
      atomic_fetch_add_explicit(&found->refs, 1, memory_order_relaxed);
      pthread_mutex_unlock(&jyt_dist_actor_mutex);
      return found;
    }
  }
  char *an_dup = jyt_dist_dup_range(actor_name, an_len);
  const char *label = an_len > 0 ? an_dup : "remote_actor";
  JytActor *proxy = jyt_actor_new(label, JYT_ACTOR_MODEL_REMOTE_PROXY, NULL, NULL);
  proxy->system_hidden = 1;
  jyt_actor_registry_add(proxy);

  JytRemoteActorProxyEntry *entry = (JytRemoteActorProxyEntry *)jyt_xmalloc(sizeof(JytRemoteActorProxyEntry));
  entry->local_proxy_pid = proxy->pid;
  entry->actor = proxy;
  entry->node_name = jyt_dist_dup_range(node_name, nn_len);
  entry->node_host = jyt_dist_dup_range(node_host, nh_len);
  entry->node_port = node_port;
  entry->node_incarnation = jyt_dist_dup_range(node_inc, ni_len);
  entry->remote_pid = remote_pid;
  entry->actor_name = an_dup;
  entry->next = jyt_dist_proxies;
  jyt_dist_proxies = entry;

  /* Hold an extra ref for the proxy table + return a caller ref. */
  atomic_fetch_add_explicit(&proxy->refs, 1, memory_order_relaxed);
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
  return proxy;
}

static JytValue jyt_dist_proxy_record_locked(const JytRemoteActorProxyEntry *e) {
  JytJsonObject *obj = jyt_json_object_new();
  jyt_json_object_set_take(obj, "kind", jyt_string("actor_ref"));
  jyt_json_object_set_take(obj, "node_name", jyt_string(e->node_name));
  jyt_json_object_set_take(obj, "node_host", jyt_string(e->node_host));
  jyt_json_object_set_take(obj, "node_port", jyt_int(e->node_port));
  jyt_json_object_set_take(obj, "node_incarnation", jyt_string(e->node_incarnation));
  jyt_json_object_set_take(obj, "pid", jyt_int(e->remote_pid));
  jyt_json_object_set_take(obj, "actor_name", jyt_string(e->actor_name));
  jyt_json_object_set_take(obj, "local_proxy_pid", jyt_int((long)e->local_proxy_pid));
  return jyt_json_value_take(obj);
}

static void jyt_dist_proxy_emit_info(JytActor *actor, JytJsonObject *object) {
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  JytRemoteActorProxyEntry *e = jyt_dist_find_proxy_by_pid_locked(actor->pid);
  if (e) {
    jyt_json_object_set_take(object, "remote", jyt_bool(1));
    jyt_json_object_set_take(object, "node", jyt_string(e->node_name));
    jyt_json_object_set_take(object, "node_incarnation", jyt_string(e->node_incarnation));
    jyt_json_object_set_take(object, "remote_pid", jyt_int(e->remote_pid));
  }
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
}

static JytValue jyt_dist_invoke_hook(const char *op, JytValue proxy_rec, JytValue arg) {
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  if (!jyt_dist_actor_hook_set || jyt_dist_actor_hook_fn.kind != JYT_CALLABLE) {
    pthread_mutex_unlock(&jyt_dist_actor_mutex);
    jyt_value_release(proxy_rec);
    jyt_value_release(arg);
    return jyt_nil();
  }
  JytValue fn_copy = jyt_value_clone(jyt_dist_actor_hook_fn);
  pthread_mutex_unlock(&jyt_dist_actor_mutex);

  JytRegionSuspend saved_region = jyt_region_suspend_begin();
  JytValue *argv[3] = {
    jyt_llvm_box_value(jyt_string(op)),
    jyt_llvm_box_value(proxy_rec),
    jyt_llvm_box_value(arg)
  };
  JytValue *ret = jyt_rt_callable_invoke_owned_argv(&fn_copy, argv, 3);
  jyt_region_suspend_end(saved_region);
  jyt_value_release(fn_copy);
  return jyt_runtime_take_boxed_value(ret, jyt_nil());
}

static void jyt_dist_proxy_send_take(JytActor *actor, JytValue message) {
  JytValue isolated = jyt_value_isolate_owned(message);
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  JytRemoteActorProxyEntry *e = jyt_dist_find_proxy_by_pid_locked(actor->pid);
  JytValue rec = e ? jyt_dist_proxy_record_locked(e) : jyt_nil();
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
  if (rec.kind == JYT_NIL) {
    jyt_value_release(isolated);
    return;
  }
  JytValue ignored = jyt_dist_invoke_hook("send", rec, isolated);
  jyt_value_release(ignored);
}

static JytValue jyt_dist_proxy_call(JytActor *actor, JytValue body, long timeout_ms) {
  JytValue isolated = jyt_value_isolate_owned(body);
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  JytRemoteActorProxyEntry *e = jyt_dist_find_proxy_by_pid_locked(actor->pid);
  JytValue rec = e ? jyt_dist_proxy_record_locked(e) : jyt_nil();
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
  if (rec.kind == JYT_NIL) {
    jyt_value_release(isolated);
    return jyt_result_error_cstr("actor_unavailable", "actor_unavailable");
  }
  JytJsonObject *arg = jyt_json_object_new();
  jyt_json_object_set_take(arg, "body", isolated);
  jyt_json_object_set_take(arg, "timeout_ms", jyt_int(timeout_ms));
  JytValue out = jyt_dist_invoke_hook("call", rec, jyt_json_value_take(arg));
  if (jyt_object_kind_is(out, "result")) return out;
  jyt_value_release(out);
  return jyt_result_error_cstr("actor_unavailable", "remote actor call unavailable");
}

static void jyt_dist_proxy_note_monitor(JytActor *target, unsigned long watcher_pid, unsigned long monitor_id) {
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  JytRemoteActorProxyEntry *e = jyt_dist_find_proxy_by_pid_locked(target->pid);
  JytValue rec = e ? jyt_dist_proxy_record_locked(e) : jyt_nil();
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
  if (rec.kind == JYT_NIL) return;
  JytJsonObject *arg = jyt_json_object_new();
  jyt_json_object_set_take(arg, "watcher_pid", jyt_int((long)watcher_pid));
  jyt_json_object_set_take(arg, "monitor_id", jyt_int((long)monitor_id));
  JytValue ignored = jyt_dist_invoke_hook("monitor", rec, jyt_json_value_take(arg));
  jyt_value_release(ignored);
}

static void jyt_dist_proxy_note_link(JytActor *left, JytActor *right) {
  JytActor *remote = left->model == JYT_ACTOR_MODEL_REMOTE_PROXY ? left : right;
  JytActor *local = left->model == JYT_ACTOR_MODEL_REMOTE_PROXY ? right : left;
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  JytRemoteActorProxyEntry *e = jyt_dist_find_proxy_by_pid_locked(remote->pid);
  JytValue rec = e ? jyt_dist_proxy_record_locked(e) : jyt_nil();
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
  if (rec.kind == JYT_NIL) return;
  JytJsonObject *arg = jyt_json_object_new();
  jyt_json_object_set_take(arg, "local_pid", jyt_int((long)local->pid));
  JytValue ignored = jyt_dist_invoke_hook("link", rec, jyt_json_value_take(arg));
  jyt_value_release(ignored);
}

JYT_RT_INTERNAL int jyt_dist_actor_export_wire_ref(JytActor *actor, JytDistActorWireRef *out,
                                                   char **owned_name, char **owned_host,
                                                   char **owned_inc, char **owned_actor_name) {
  *owned_name = NULL; *owned_host = NULL; *owned_inc = NULL; *owned_actor_name = NULL;
  if (!actor) return 0;
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  if (actor->model == JYT_ACTOR_MODEL_REMOTE_PROXY) {
    JytRemoteActorProxyEntry *e = jyt_dist_find_proxy_by_pid_locked(actor->pid);
    if (!e) { pthread_mutex_unlock(&jyt_dist_actor_mutex); return 0; }
    *owned_name = jyt_strdup(e->node_name);
    *owned_host = jyt_strdup(e->node_host);
    *owned_inc = jyt_strdup(e->node_incarnation);
    *owned_actor_name = jyt_strdup(e->actor_name);
    out->node_name = *owned_name; out->node_name_len = strlen(*owned_name);
    out->node_host = *owned_host; out->node_host_len = strlen(*owned_host);
    out->node_port = e->node_port;
    out->node_incarnation = *owned_inc; out->node_incarnation_len = strlen(*owned_inc);
    out->remote_pid = e->remote_pid;
    out->actor_name = *owned_actor_name; out->actor_name_len = strlen(*owned_actor_name);
    pthread_mutex_unlock(&jyt_dist_actor_mutex);
    return 1;
  }
  if (!jyt_dist_node_active || !jyt_dist_node_name || !jyt_dist_node_incarnation) {
    pthread_mutex_unlock(&jyt_dist_actor_mutex);
    return 0;
  }
  *owned_name = jyt_strdup(jyt_dist_node_name);
  *owned_host = jyt_strdup(jyt_dist_node_host ? jyt_dist_node_host : "127.0.0.1");
  *owned_inc = jyt_strdup(jyt_dist_node_incarnation);
  *owned_actor_name = jyt_strdup("");
  out->node_name = *owned_name; out->node_name_len = strlen(*owned_name);
  out->node_host = *owned_host; out->node_host_len = strlen(*owned_host);
  out->node_port = jyt_dist_node_port;
  out->node_incarnation = *owned_inc; out->node_incarnation_len = strlen(*owned_inc);
  out->remote_pid = (long)actor->pid;
  out->actor_name = *owned_actor_name; out->actor_name_len = 0;
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
  return 1;
}

JYT_RT_INTERNAL JytValue jyt_dist_actor_import_wire_ref(const JytDistActorWireRef *ref) {
  int is_local = 0;
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  if (jyt_dist_node_active && jyt_dist_node_name && jyt_dist_node_incarnation &&
      strlen(jyt_dist_node_name) == ref->node_name_len &&
      memcmp(jyt_dist_node_name, ref->node_name, ref->node_name_len) == 0 &&
      strlen(jyt_dist_node_incarnation) == ref->node_incarnation_len &&
      memcmp(jyt_dist_node_incarnation, ref->node_incarnation, ref->node_incarnation_len) == 0 &&
      ref->remote_pid > 0) {
    is_local = 1;
  }
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
  if (is_local) {
    JytActor *local = jyt_actor_registry_find((unsigned long)ref->remote_pid);
    if (local) {
      JytValue v = jyt_actor_value(local);
      jyt_actor_unref(local);
      return v;
    }
  }
  JytActor *proxy = jyt_dist_intern_proxy(ref->node_name, ref->node_name_len,
                                          ref->node_host, ref->node_host_len,
                                          ref->node_port,
                                          ref->node_incarnation, ref->node_incarnation_len,
                                          ref->remote_pid,
                                          ref->actor_name, ref->actor_name_len);
  JytValue out = jyt_actor_value(proxy);
  jyt_actor_unref(proxy);
  return out;
}

long jyt_llvm_dist_actor_bind_node_i64(JytValue *node_info) {
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  free(jyt_dist_node_name); jyt_dist_node_name = NULL;
  free(jyt_dist_node_host); jyt_dist_node_host = NULL;
  free(jyt_dist_node_incarnation); jyt_dist_node_incarnation = NULL;
  jyt_dist_node_port = 0;
  jyt_dist_node_active = 0;
  if (node_info && node_info->kind == JYT_JSON && node_info->as.json_value) {
    JytJsonObject *o = node_info->as.json_value;
    jyt_dist_node_name = jyt_dist_json_cstr_dup(o, "name", "");
    jyt_dist_node_host = jyt_dist_json_cstr_dup(o, "host", "127.0.0.1");
    jyt_dist_node_port = jyt_dist_json_long(o, "port", 0);
    jyt_dist_node_incarnation = jyt_dist_json_cstr_dup(o, "incarnation", "");
    if (jyt_dist_node_name[0] != '\0') jyt_dist_node_active = 1;
  }
  long active = (long)jyt_dist_node_active;
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
  return active;
}

long jyt_llvm_dist_actor_register_hook_i64(JytValue *hook_fn) {
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  if (jyt_dist_actor_hook_set) {
    jyt_value_release(jyt_dist_actor_hook_fn);
    jyt_dist_actor_hook_set = 0;
  }
  if (hook_fn && hook_fn->kind == JYT_CALLABLE) {
    JytValue c = jyt_value_copy_isolated(*hook_fn);
    jyt_value_prepare_global_share(&c);
    jyt_dist_actor_hook_fn = c;
    jyt_dist_actor_hook_set = 1;
  }
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
  return 1;
}

JytValue *jyt_llvm_dist_actor_make_proxy_value(JytValue *proxy_spec) {
  if (!proxy_spec || proxy_spec->kind != JYT_JSON || !proxy_spec->as.json_value) {
    return jyt_llvm_nil_value();
  }
  JytJsonObject *o = proxy_spec->as.json_value;
  char *nn = jyt_dist_json_cstr_dup(o, "node_name", "");
  char *nh = jyt_dist_json_cstr_dup(o, "node_host", "127.0.0.1");
  long np = jyt_dist_json_long(o, "node_port", 0);
  char *ni = jyt_dist_json_cstr_dup(o, "node_incarnation", "");
  long rpid = jyt_dist_json_long(o, "pid", 0);
  char *an = jyt_dist_json_cstr_dup(o, "actor_name", "");
  JytDistActorWireRef ref = {nn, strlen(nn), nh, strlen(nh), np, ni, strlen(ni), rpid, an, strlen(an)};
  JytValue out = jyt_dist_actor_import_wire_ref(&ref);
  free(nn); free(nh); free(ni); free(an);
  return jyt_llvm_box_value(out);
}

JytValue *jyt_llvm_dist_actor_info_value(JytValue *actor_box) {
  if (!actor_box || actor_box->kind != JYT_ACTOR || !actor_box->as.actor_value) {
    return jyt_llvm_nil_value();
  }
  JytActor *a = actor_box->as.actor_value;
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  if (a->model == JYT_ACTOR_MODEL_REMOTE_PROXY) {
    JytRemoteActorProxyEntry *e = jyt_dist_find_proxy_by_pid_locked(a->pid);
    JytValue rec = e ? jyt_dist_proxy_record_locked(e) : jyt_nil();
    pthread_mutex_unlock(&jyt_dist_actor_mutex);
    return jyt_llvm_box_value(rec);
  }
  if (!jyt_dist_node_active) {
    pthread_mutex_unlock(&jyt_dist_actor_mutex);
    return jyt_llvm_nil_value();
  }
  JytJsonObject *obj = jyt_json_object_new();
  jyt_json_object_set_take(obj, "kind", jyt_string("actor_ref"));
  jyt_json_object_set_take(obj, "node_name", jyt_string(jyt_dist_node_name ? jyt_dist_node_name : ""));
  jyt_json_object_set_take(obj, "node_host", jyt_string(jyt_dist_node_host ? jyt_dist_node_host : "127.0.0.1"));
  jyt_json_object_set_take(obj, "node_port", jyt_int(jyt_dist_node_port));
  jyt_json_object_set_take(obj, "node_incarnation", jyt_string(jyt_dist_node_incarnation ? jyt_dist_node_incarnation : ""));
  jyt_json_object_set_take(obj, "pid", jyt_int((long)a->pid));
  jyt_json_object_set_take(obj, "actor_name", jyt_string(""));
  jyt_json_object_set_take(obj, "local_proxy_pid", jyt_int((long)a->pid));
  pthread_mutex_unlock(&jyt_dist_actor_mutex);
  return jyt_llvm_box_value(jyt_json_value_take(obj));
}

static void jyt_dist_fire_proxy_down(JytActor *proxy, const char *node_cstr, const char *reason_cstr) {
  jyt_actor_lock(proxy);
  proxy->exited = 1;
  proxy->stopping = 1;
  jyt_inbox_close(proxy);
  jyt_actor_set_exit_reason_locked(proxy, reason_cstr);
  jyt_actor_wake_all(proxy);
  jyt_actor_unlock(proxy);

  typedef struct DistDownItem {
    unsigned long watcher_pid;
    JytValue event;
    struct DistDownItem *next;
  } DistDownItem;
  DistDownItem *head = NULL;

  pthread_mutex_lock(&jyt_link_monitor_mutex);
  for (JytMonitorEntry *entry = jyt_monitor_entries; entry; entry = entry->next) {
    if (entry->target_pid == proxy->pid) {
      free(entry->event);
      free(entry->reason);
      entry->event = jyt_strdup("exit");
      entry->reason = jyt_strdup(reason_cstr);
      if (entry->watcher_pid && !entry->delivered) {
        JytJsonObject *ev = jyt_json_object_new();
        jyt_json_object_set_take(ev, "kind", jyt_string("down"));
        jyt_json_object_set_take(ev, "pid", jyt_actor_value(proxy));
        jyt_json_object_set_take(ev, "monitor_id", jyt_int((long)entry->id));
        jyt_json_object_set_take(ev, "target_pid", jyt_int((long)entry->target_pid));
        jyt_json_object_set_take(ev, "target_name", jyt_string(entry->target_name));
        jyt_json_object_set_take(ev, "event", jyt_string("exit"));
        jyt_json_object_set_take(ev, "reason", jyt_string(reason_cstr));
        jyt_json_object_set_take(ev, "node", jyt_string(node_cstr));
        DistDownItem *item = (DistDownItem *)jyt_xmalloc(sizeof(DistDownItem));
        item->watcher_pid = entry->watcher_pid;
        item->event = jyt_json_value_take(ev);
        item->next = head;
        head = item;
        entry->delivered = 1;
      }
    }
  }
  pthread_mutex_unlock(&jyt_link_monitor_mutex);

  while (head) {
    DistDownItem *next = head->next;
    jyt_actor_enqueue_by_pid(head->watcher_pid, head->event);
    jyt_value_release(head->event);
    free(head);
    head = next;
  }
  jyt_link_propagate_exit(proxy->pid, reason_cstr);
}

long jyt_llvm_dist_actor_notify_down_i64(JytValue *node_name, JytValue *incarnation, long remote_pid, JytValue *reason) {
  char *nn = (node_name && node_name->kind == JYT_STRING)
    ? jyt_dist_dup_range(jyt_string_value_data(node_name), jyt_string_value_length(node_name))
    : jyt_strdup("");
  char *ni = (incarnation && incarnation->kind == JYT_STRING)
    ? jyt_dist_dup_range(jyt_string_value_data(incarnation), jyt_string_value_length(incarnation))
    : jyt_strdup("");
  char *rsn = (reason && reason->kind == JYT_STRING)
    ? jyt_dist_dup_range(jyt_string_value_data(reason), jyt_string_value_length(reason))
    : jyt_strdup("noconnection");

  JytActor *matched[256];
  size_t count = 0;
  pthread_mutex_lock(&jyt_dist_actor_mutex);
  for (JytRemoteActorProxyEntry *e = jyt_dist_proxies; e && count < 256u; e = e->next) {
    int name_ok = strcmp(e->node_name, nn) == 0;
    int inc_ok = (ni[0] == '\0' || strcmp(e->node_incarnation, ni) == 0);
    int pid_ok = (remote_pid <= 0 || e->remote_pid == remote_pid);
    if (name_ok && inc_ok && pid_ok && e->actor) {
      atomic_fetch_add_explicit(&e->actor->refs, 1, memory_order_relaxed);
      matched[count++] = e->actor;
    }
  }
  pthread_mutex_unlock(&jyt_dist_actor_mutex);

  for (size_t i = 0; i < count; i++) {
    jyt_dist_fire_proxy_down(matched[i], nn, rsn);
    jyt_actor_unref(matched[i]);
  }
  free(nn); free(ni); free(rsn);
  return (long)count;
}

JytValue *jyt_llvm_dist_actor_seed_defs_value(void) {
  JytJsonArray *arr = jyt_json_array_new();
  pthread_mutex_lock(&jyt_named_actor_mutex);
  for (size_t i = 0; i < jyt_named_actor_spec_count; i++) {
    jyt_json_array_append_take(arr, jyt_string(jyt_named_actor_specs[i].label));
  }
  pthread_mutex_unlock(&jyt_named_actor_mutex);
  return jyt_llvm_box_value(jyt_json_array_value_take(arr));
}

JytValue *jyt_llvm_dist_actor_def_name_value(JytValue *def_or_name) {
  if (!def_or_name) return jyt_llvm_box_value(jyt_string(""));
  if (def_or_name->kind == JYT_STRING) return jyt_llvm_box_value(jyt_value_clone(*def_or_name));
  if (def_or_name->kind == JYT_ACTOR_DEFINITION && def_or_name->as.callable_value && def_or_name->as.callable_value->name) {
    return jyt_llvm_box_value(jyt_string(def_or_name->as.callable_value->name));
  }
  return jyt_llvm_box_value(jyt_string(""));
}

JytValue *jyt_llvm_dist_actor_spawn_by_def_value(JytValue *def_or_name, JytValue *args_array) {
  JytJsonArray *arr = (args_array && args_array->kind == JYT_ARRAY) ? args_array->as.array_value : NULL;
  size_t argc = arr ? arr->count : 0;
  const char *label = NULL;
  JytRecordActorStepFn step = NULL;
  int64_t state_count = 0;
  int64_t expected_arity = 0;
  char *owned_name = NULL;

  if (def_or_name && def_or_name->kind == JYT_ACTOR_DEFINITION && def_or_name->as.callable_value) {
    JytCallable *def = def_or_name->as.callable_value;
    label = def->name ? def->name : "actor";
    step = def->actor_step;
    state_count = def->actor_state_count;
    expected_arity = (int64_t)def->arity;
  } else if (def_or_name && def_or_name->kind == JYT_STRING) {
    owned_name = jyt_dist_dup_range(jyt_string_value_data(def_or_name), jyt_string_value_length(def_or_name));
    pthread_mutex_lock(&jyt_named_actor_mutex);
    for (size_t i = 0; i < jyt_named_actor_spec_count; i++) {
      if (strcmp(jyt_named_actor_specs[i].label, owned_name) == 0) {
        label = jyt_named_actor_specs[i].label;
        step = jyt_named_actor_specs[i].step;
        state_count = jyt_named_actor_specs[i].state_count;
        expected_arity = jyt_named_actor_specs[i].parameter_count;
        break;
      }
    }
    pthread_mutex_unlock(&jyt_named_actor_mutex);
  }
  if (!step || (int64_t)argc != expected_arity) {
    free(owned_name);
    return jyt_llvm_box_value(jyt_result_error_cstr("unknown_actor_def", "actor definition not registered or arity mismatch"));
  }
  JytValue *owned_args = argc ? (JytValue *)jyt_xmalloc(sizeof(JytValue) * argc) : NULL;
  for (size_t i = 0; i < argc; i++) {
    owned_args[i] = jyt_value_clone(jyt_json_array_get_elem(arr, i));
  }
  JytValue spawned = jyt_actor_spawn_record_owned(label, step, state_count > 0 ? (size_t)state_count : 0, argc, owned_args);
  free(owned_args);
  free(owned_name);
  return jyt_llvm_box_value(jyt_result_ok_take(spawned));
}

JytValue *jyt_llvm_actors_value(void) {
  jyt_rt_actors_ensure_init();
  return jyt_llvm_box_value(jyt_actor_registry_json());
}

JytValue *jyt_llvm_scheduler_info_value(void) {
  jyt_rt_actors_ensure_init();
  return jyt_llvm_box_value(jyt_scheduler_info_value());
}

long jyt_llvm_actor_pid_i64(JytValue *actor) {
  JytValue pid = jyt_actor_pid_value(actor ? jyt_value_clone(*actor) : jyt_nil());
  long out = pid.kind == JYT_INT ? pid.as.int_value : 0;
  jyt_value_release(pid);
  return out;
}

static void jyt_rt_workers_jobs_shutdown_prepare(void) {
  jyt_named_job_retry_shutdown();
  jyt_stateless_worker_scaler_shutdown();
  jyt_stateless_worker_pools_prepare_shutdown();
}

static void jyt_rt_actors_shutdown_main(void) {
  jyt_runtime_drain_actors();
  jyt_actor_registry_shutdown();
  jyt_actor_link_monitor_shutdown();
  jyt_scheduler_report_if_enabled();
  jyt_worker_pool_shutdown();
}

static void jyt_rt_workers_jobs_shutdown_cleanup(void) {
  jyt_named_jobs_cleanup();
  jyt_stateless_worker_pools_cleanup();
}

static void jyt_rt_actors_shutdown_late(void) {
  jyt_message_cache_flush();
  jyt_message_spill_flush();
  jyt_actor_names_shutdown();
}

static const JytRtActorOps jyt_rt_actor_ops_table = {
  jyt_actor_unref,
  jyt_actor_value,
  jyt_actor_name,
  jyt_fiber_preempt_yield,
  jyt_dist_actor_export_wire_ref,
  jyt_dist_actor_import_wire_ref,
  jyt_jobs_mark_system_hidden,
  jyt_netpoller_cancel_fd
};

static pthread_once_t jyt_rt_actors_init_once = PTHREAD_ONCE_INIT;
static void jyt_rt_actors_init_impl(void) {
  jyt_rt_actor_ops = &jyt_rt_actor_ops_table;
  jyt_workers_jobs_reset_init_state();
  if (!jyt_scheduler_env_ready) jyt_scheduler_env_init();
  jyt_rt_register_shutdown_hook(jyt_rt_workers_jobs_shutdown_prepare, 10);
  jyt_rt_register_shutdown_hook(jyt_rt_actors_shutdown_main, 30);
  jyt_rt_register_shutdown_hook(jyt_rt_workers_jobs_shutdown_cleanup, 40);
  jyt_rt_register_shutdown_hook(jyt_rt_actors_shutdown_late, 80);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((constructor))
#endif
static void jyt_rt_actors_ensure_init(void) {
  if (__builtin_expect(jyt_rt_actor_ops != NULL, 1)) return;
  pthread_once(&jyt_rt_actors_init_once, jyt_rt_actors_init_impl);
}

