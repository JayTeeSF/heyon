/* Adversarial stress for SMALL BLOCK PAGES (written by the allocator review). Modes:
 *  exitrace  short-lived producers allocate (filling pages to full) and exit while consumers concurrently free
 *  pingpong  two threads exchange blocks, each freeing the other's
 *  grow      grow backings across every class boundary, on the owner and on a foreign thread
 *  layout    print struct sizes vs class sizes
 *  window    remote frees racing a producer exit while the freeing threads stay alive
 *  deadowner a thread-exit destructor allocating after the pool destructor
 *  uaf       (sanitizer falsification) read a block after freeing it
 *  doublefree (sanitizer falsification) free a block twice */
#include "../../runtime/jyt_runtime_bundle.c"
#include <stdio.h>

static atomic_int bad = 0;
static void fill(JytStringBacking *b, unsigned salt) {
  for (size_t i = 0; i < b->length; i++) b->base[i] = (char)('a' + (b->length + i + salt) % 26);
}
static int ok(JytStringBacking *b, unsigned salt) {
  for (size_t i = 0; i < b->length; i++) if (b->base[i] != (char)('a' + (b->length + i + salt) % 26)) return 0;
  return b->base[b->length] == 0;
}

/* ---- MPMC ring under a mutex ---- */
#define QCAP 65536
static JytStringBacking *q[QCAP];
static size_t qh, qt;
static pthread_mutex_t ql = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t qc = PTHREAD_COND_INITIALIZER;
static atomic_int producers_left;
static int qpush(JytStringBacking *b) {
  pthread_mutex_lock(&ql);
  if (qt - qh >= QCAP) { pthread_mutex_unlock(&ql); return 0; }
  q[qt++ % QCAP] = b;
  pthread_cond_signal(&qc);
  pthread_mutex_unlock(&ql);
  return 1;
}
static JytStringBacking *qpop(void) {
  pthread_mutex_lock(&ql);
  while (qt == qh) {
    if (atomic_load(&producers_left) == 0) { pthread_mutex_unlock(&ql); return NULL; }
    struct timespec ts; clock_gettime(CLOCK_REALTIME, &ts); ts.tv_nsec += 1000000; if (ts.tv_nsec >= 1000000000) { ts.tv_sec++; ts.tv_nsec -= 1000000000; }
    pthread_cond_timedwait(&qc, &ql, &ts);
  }
  JytStringBacking *b = q[qh++ % QCAP];
  pthread_mutex_unlock(&ql);
  return b;
}

static int PER = 3000;
static void *producer(void *arg) {
  unsigned seed = (unsigned)(uintptr_t)arg * 2654435761u + 7u;
  for (int i = 0; i < PER; i++) {
    seed = seed * 1103515245u + 12345u;
    size_t n = 1 + (seed >> 9) % 1000; /* all classes up to 1 KiB */
    JytStringBacking *b = jyt_string_backing_new_uninit(n);
    fill(b, 3);
    if ((seed >> 3) % 16 == 0) { if (!ok(b, 3)) atomic_fetch_add(&bad, 1); jyt_string_backing_release(b); continue; }
    while (!qpush(b)) sched_yield();
  }
  /* blocks in keep[] that were not flushed: free half, push the rest so they outlive this thread */
  atomic_fetch_sub(&producers_left, 1);
  return NULL; /* thread exits with many live blocks owned by consumers */
}
static void *consumer(void *arg) {
  (void)arg;
  JytStringBacking *b;
  unsigned n = 0;
  while ((b = qpop())) {
    if (!ok(b, 3)) atomic_fetch_add(&bad, 1);
    /* allocate something too, so the consumer's own pages churn */
    if (++n % 7 == 0) { JytStringBacking *x = jyt_string_backing_new_owned("consumer-side-allocation-xxxxxxxxxxxxxxxxxxxxxxxx", 48); jyt_string_backing_release(x); }
    jyt_string_backing_release(b);
  }
  return NULL;
}

static void exitrace_rounds_only(int rounds) {
  for (int r = 0; r < rounds; r++) {
    enum { P = 8, C = 3 };
    pthread_t pt[P], ct[C];
    atomic_store(&producers_left, P);
    for (int i = 0; i < C; i++) pthread_create(&ct[i], NULL, consumer, NULL);
    for (uintptr_t i = 0; i < P; i++) pthread_create(&pt[i], NULL, producer, (void *)(i + 100 * (uintptr_t)r));
    for (int i = 0; i < P; i++) pthread_join(pt[i], NULL);
    for (int i = 0; i < C; i++) pthread_join(ct[i], NULL);
    if (r % 10 == 0 || r == rounds - 1) printf("round=%d pages_mapped=%zu bad=%d\n", r, jyt_small_debug_pages_mapped(), atomic_load(&bad));
  }
}

static int exitrace_check(void) {
  jyt_small_debug_adopt_all();
  size_t live[JYT_SMALL_CLASSES], total = 0;
  jyt_small_debug_live(live);
  for (unsigned c = 0; c < JYT_SMALL_CLASSES; c++) total += live[c];
  printf("exitrace done live=%zu pages_after_adopt=%zu bad=%d\n", total, jyt_small_debug_pages_mapped(), atomic_load(&bad));
  {
    JytSmallHeap *heap = jyt_box_pool_current(1)->small_heap;
    size_t q1 = 0, idle_kept = 0, inflight = 0, n = 0;
    for (unsigned c = 0; c < JYT_SMALL_CLASSES; c++) {
      JytSmallPage *lists[3] = {heap->current[c] == &jyt_small_empty_page ? NULL : heap->current[c], heap->available[c], heap->full[c]};
      for (int l = 0; l < 3; l++) for (JytSmallPage *p = lists[l]; p; p = l == 0 ? NULL : p->next) {
        n++; if (atomic_load(&p->queued)) q1++; if (atomic_load(&p->remote_inflight)) inflight++;
        if (l != 0 && p->used == 0) idle_kept++;
      }
    }
    printf("main heap pages=%zu queued_stuck=%zu inflight=%zu empty_noncurrent_kept=%zu pool=%zu\n", n, q1, inflight, idle_kept, jyt_small_pool_count);
    if (q1 || inflight || total) { puts("small_pages_adversarial=RED stuck queued, in-flight or live blocks"); return 1; }
  }
  return 0;
}

/* ---- ping-pong ---- */
#define PP 200000
static _Atomic(JytStringBacking *) slotA, slotB;
static void *pp(void *arg) {
  int side = (int)(uintptr_t)arg;
  _Atomic(JytStringBacking *) *out = side ? &slotB : &slotA, *in = side ? &slotA : &slotB;
  unsigned seed = 99u + (unsigned)side;
  for (int i = 0; i < PP; i++) {
    seed = seed * 1103515245u + 12345u;
    JytStringBacking *b = jyt_string_backing_new_uninit(1 + (seed >> 9) % 1000);
    fill(b, 5);
    JytStringBacking *expected = NULL;
    while (!atomic_compare_exchange_weak(out, &expected, b)) { expected = NULL; }
    JytStringBacking *got;
    while (!(got = atomic_exchange(in, NULL))) {}
    if (!ok(got, 5)) atomic_fetch_add(&bad, 1);
    jyt_string_backing_release(got);
  }
  return NULL;
}
static void pingpong(void) {
  pthread_t a, b;
  pthread_create(&a, NULL, pp, (void *)0);
  pthread_create(&b, NULL, pp, (void *)1);
  pthread_join(a, NULL); pthread_join(b, NULL);
  printf("pingpong bad=%d pages=%zu\n", atomic_load(&bad), jyt_small_debug_pages_mapped());
}

/* ---- grow across classes, local and foreign ---- */
static JytStringBacking *growing[256];
static void *grow_foreign(void *arg) {
  (void)arg;
  for (int i = 0; i < 256; i++) {
    JytStringBacking *b = growing[i];
    size_t len = b->length;
    for (size_t need = len + 1; need < 3000; need = need * 3 / 2 + 1) {
      b = jyt_string_backing_grow(b, need);
      for (size_t k = b->length; k < need; k++) b->base[k] = (char)('a' + (need + k + 7) % 26);
      b->length = need; b->base[need] = 0;
      fill(b, 9);
      if (((uintptr_t)b & 15u) != 0) atomic_fetch_add(&bad, 1);
      if (!ok(b, 9)) atomic_fetch_add(&bad, 1);
    }
    growing[i] = b;
  }
  return NULL;
}
static void grow(void) {
  for (int i = 0; i < 256; i++) { growing[i] = jyt_string_backing_new_uninit(1 + (size_t)i); fill(growing[i], 9); }
  pthread_t t; pthread_create(&t, NULL, grow_foreign, NULL); pthread_join(t, NULL);
  for (int i = 0; i < 256; i++) jyt_string_backing_release(growing[i]);
  /* local grow */
  for (int i = 0; i < 256; i++) { growing[i] = jyt_string_backing_new_uninit(1 + (size_t)i); fill(growing[i], 9); }
  grow_foreign(NULL);
  for (int i = 0; i < 256; i++) jyt_string_backing_release(growing[i]);
  size_t live[JYT_SMALL_CLASSES], total = 0;
  jyt_small_debug_adopt_all();
  jyt_small_debug_live(live);
  for (unsigned c = 0; c < JYT_SMALL_CLASSES; c++) total += live[c];
  printf("grow bad=%d live=%zu\n", atomic_load(&bad), total);
}

/* ---- window: remote frees racing a producer's exit, with the freeing threads still alive afterwards ----
 * No later thread exit sweeps the abandoned lists, so a page left abandoned and empty by a free that slipped
 * past the exit wait shows up here. */
#define WINDOW_BLOCKS 3000
#define WINDOW_FREERS 4
static JytStringBacking *window_blocks[WINDOW_BLOCKS];
static atomic_int window_round = 0, window_done = 0, window_stop = 0;
static atomic_size_t window_next = 0;
static void *window_freer(void *arg) {
  (void)arg;
  int seen = 0;
  while (!atomic_load(&window_stop)) {
    int round = atomic_load(&window_round);
    if (round == seen) { sched_yield(); continue; }
    seen = round;
    size_t i;
    while ((i = atomic_fetch_add(&window_next, 1)) < WINDOW_BLOCKS) {
      if (!ok(window_blocks[i], 4)) atomic_fetch_add(&bad, 1);
      jyt_string_backing_release(window_blocks[i]);
    }
    atomic_fetch_add(&window_done, 1);
  }
  return NULL;
}
static void *window_producer(void *arg) {
  unsigned seed = (unsigned)(uintptr_t)arg * 2654435761u + 3u;
  for (int i = 0; i < WINDOW_BLOCKS; i++) {
    seed = seed * 1103515245u + 12345u;
    window_blocks[i] = jyt_string_backing_new_uninit(1 + (seed >> 9) % 1000);
    fill(window_blocks[i], 4);
  }
  atomic_store(&window_next, 0);
  atomic_fetch_add(&window_round, 1); /* the freers start while this thread is still exiting */
  return NULL;
}
static int window(int rounds) {
  pthread_t freers[WINDOW_FREERS];
  for (int i = 0; i < WINDOW_FREERS; i++) pthread_create(&freers[i], NULL, window_freer, NULL);
  for (int r = 0; r < rounds; r++) {
    atomic_store(&window_done, 0);
    pthread_t producer_thread;
    pthread_create(&producer_thread, NULL, window_producer, (void *)(uintptr_t)r);
    pthread_join(producer_thread, NULL);
    while (atomic_load(&window_done) < WINDOW_FREERS) sched_yield();
  }
  size_t abandoned = jyt_small_debug_abandoned();
  atomic_store(&window_stop, 1);
  for (int i = 0; i < WINDOW_FREERS; i++) pthread_join(freers[i], NULL);
  printf("window rounds=%d abandoned_while_freers_alive=%zu\n", rounds, abandoned);
  if (abandoned) { puts("small_pages_adversarial=RED empty pages stayed abandoned after their last free"); return 1; }
  return 0;
}

/* ---- deadowner: a thread-exit destructor that allocates after the box pool's destructor has run ---- */
static pthread_key_t late_key;
static JytStringBacking *late_block;
static void late_destructor(void *value) {
  uintptr_t pass = (uintptr_t)value;
  if (pass < PTHREAD_DESTRUCTOR_ITERATIONS) { pthread_setspecific(late_key, (void *)(pass + 1)); return; } /* the last pass: nothing runs after it */
  late_block = jyt_string_backing_new_owned("allocated while the thread ends", 31);
}
static void *late_thread(void *arg) {
  (void)arg;
  JytStringBacking *warm = jyt_string_backing_new_owned("this thread has a heap", 22);
  jyt_string_backing_release(warm);
  pthread_setspecific(late_key, (void *)(uintptr_t)1);
  return NULL;
}
static int deadowner(void) {
  pthread_key_create(&late_key, late_destructor);
  pthread_t t;
  pthread_create(&t, NULL, late_thread, NULL);
  pthread_join(t, NULL);
  int failed = 0;
  if (!late_block) { puts("small_pages_adversarial=RED the late destructor did not run"); return 1; }
  JytSmallPage *page = jyt_small_page_of(late_block);
  if (page && atomic_load(&page->owner) != 0) {
    puts("small_pages_adversarial=RED a page allocated during thread exit kept its dead thread as owner");
    failed = 1;
  }
  printf("deadowner block_on_page=%d\n", page != NULL);
  jyt_string_backing_release(late_block);
  return failed;
}

static void layout(void) {
  printf("sizeof JytJsonObject=%zu shaped_offset=%zu JytJsonArray=%zu JytStringBacking=%zu header=%zu\n",
         sizeof(JytJsonObject), (size_t)JYT_JSON_SHAPED_VALUES_OFFSET, sizeof(JytJsonArray), sizeof(JytStringBacking),
         (size_t)JYT_SMALL_PAGE_HEADER);
  for (size_t b = 1; b <= 1100; b++) {
    unsigned c = jyt_small_class(b);
    if (c < JYT_SMALL_CLASSES && (jyt_small_class_bytes(c) < b || jyt_small_class_bytes(c) % 16)) printf("BAD class for %zu -> %zu\n", b, jyt_small_class_bytes(c));
  }
  for (unsigned c = 0; c < JYT_SMALL_CLASSES; c++) {
    size_t sz = jyt_small_class_bytes(c);
    size_t per = (JYT_SMALL_PAGE_BYTES - JYT_SMALL_PAGE_HEADER) / sz;
    if (c > JYT_SMALL_FINE_CLASSES - 3) printf("class %u bytes=%zu per_page=%zu\n", c, sz, per);
  }
}

int main(int argc, char **argv) {
  jyt_runtime_init();
  if (!jyt_box_pool_current(1)) puts("allocator off");
  const char *m = argc > 1 ? argv[1] : "all";
  int rounds = argc > 2 ? atoi(argv[2]) : 20;
  if (!strcmp(m, "layout") || !strcmp(m, "all")) layout();
  if (!strcmp(m, "grow") || !strcmp(m, "all")) grow();
  if (!strcmp(m, "pingpong") || !strcmp(m, "all")) pingpong();
  int failed = 0;
  if (!strcmp(m, "uaf")) {
    /* Falsification for the sanitizer cell: a read after free must be reported. */
    volatile char *block = (volatile char *)jyt_small_take(48);
    block[40] = 7;
    jyt_small_give((void *)block, 48);
    printf("read after free: %d\n", block[40]);
    puts("small_pages_adversarial=RED a read after free was not reported");
    return 1;
  }
  if (!strcmp(m, "window") || !strcmp(m, "all")) failed |= window(rounds * 10);
  if (!strcmp(m, "deadowner") || !strcmp(m, "all")) failed |= deadowner();
  if (!strcmp(m, "doublefree")) {
    /* Falsification for the sanitizer cell: a block given back twice must be reported, not reused. */
    void *block = jyt_small_take(48);
    jyt_small_give(block, 48);
    jyt_small_give(block, 48);
    puts("small_pages_adversarial=RED second free was not reported");
    return 1;
  }
  if (!strcmp(m, "exitrace") || !strcmp(m, "all")) {
    /* Every producer and consumer has exited and freed everything: nothing may stay abandoned or resident. */
    exitrace_rounds_only(rounds);
    size_t abandoned = jyt_small_debug_abandoned(), mapped = jyt_small_debug_pages_mapped();
    printf("after all threads exited: abandoned=%zu pages_mapped=%zu\n", abandoned, mapped);
    if (abandoned != 0) { puts("small_pages_adversarial=RED abandoned pages left after every block was freed"); failed = 1; }
    if (mapped > JYT_SMALL_POOL_PAGES + JYT_SMALL_CLASSES) { puts("small_pages_adversarial=RED pages not returned after every thread exited"); failed = 1; }
    if (exitrace_check()) failed = 1;
  }
  printf("RESULT bad=%d\n", atomic_load(&bad));
  if (atomic_load(&bad) || failed) return 1;
  puts("small_pages_adversarial=PASS");
  return 0;
}
