// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"

_Noreturn HEY_RT_INTERNAL void hey_rc_assert_fail(const char *kind, const char *site,
                                         const void *header, size_t observed,
                                         const char *expected) {
  fprintf(stderr,
          "hey: HEY_RC_ASSERT violation: kind=%s site=%s header=%p refs=%zu expected=%s\n",
          kind, site, header, observed, expected);
  fflush(stderr);
  abort();
}

#ifdef HEY_RUNTIME_TEST_HOOKS
uint8_t hey_array_fast_bypass = 1;
#else
uint8_t hey_array_fast_bypass = 0;
#endif
atomic_int hey_concurrent_user_threads = ATOMIC_VAR_INIT(0);
HeyAllocStats hey_alloc_stats = {0};

/* O(1) acyclicity assert per immutability_plan.md I5 (child != parent backing); catches only direct self-store; HEY_RC_ASSERT-gated to keep the timed lane clean */
HEY_RT_INTERNAL void hey_rc_assert_acyclic(const void *parent_header, HeyValue child,
                                  const char *site) {
  if (!hey_rc_assert_enabled || !parent_header) return;
  const void *child_header = NULL;
  if (child.kind == HEY_JSON) child_header = (const void *)child.as.json_value;
  else if (child.kind == HEY_ARRAY) child_header = (const void *)child.as.array_value;
  if (child_header && child_header == parent_header)
    hey_rc_assert_fail("acyclicity", site, parent_header, 0,
                       "child backing != parent backing (self-embedding store)");
}

/* Copy-on-write is always on: cloning a backed object or array bumps `refs`, and a mutation copies the
 * backing unless refs == 1. */

/* The one uniqueness test. Each header passes its own count -- a record's is 32-bit and an array's is
 * size_t, so the old read of the first word as a size_t would now take in the record's next field. */
HEY_RT_INTERNAL int hey_rc_count_is_unique(size_t refs) {
  if (refs >= HEY_IMMORTAL_REFS_SZ) return 0;
  if (refs & HEY_RC_SHARED_ATOMIC_BIT_SZ) return 0; /* sticky shared-atomic: always COW */
#ifdef HEY_RUNTIME_TEST_HOOKS
  if (hey_violate_cow_uniqueness_enabled) return 1;  /* falsification: always in place */
  if (hey_rc_cow_force_shared) return 0;             /* falsification: always copy */
#endif
  return refs == 1;
}

HEY_RT_INTERNAL int hey_rc_object_is_unique(const HeyJsonObject *object) {
  return object ? hey_rc_count_is_unique((size_t)__atomic_load_n(&object->refs, __ATOMIC_ACQUIRE)) : 0;
}

HEY_RT_INTERNAL int hey_rc_array_is_unique(const HeyJsonArray *array) {
  return array ? hey_rc_count_is_unique(__atomic_load_n(&array->refs, __ATOMIC_ACQUIRE)) : 0;
}

/* String clones always bump the backing count; test hooks (gates' build) FORCE_COPY (output must stay byte-identical) and VIOLATE_STRING_BACKING (alias battery must go red) */
static int hey_rc_string_force_copy = 0;
static int hey_violate_string_backing_enabled = 0;
/* HEY_VIOLATE_STRING_RELEASE makes hey_llvm_release_string_ptr a no-op, restoring the owned-cstr leak on a REPAIRED binary so every memory arm can be watched failing without a scratch compiler */
static int hey_violate_string_release_enabled = 0;
/* HEY_VIOLATE_BOX_ISOLATION shares one raw box across the mailbox handoff so TSAN can be watched reporting on the non-atomic box_refs. */
/* hey_violate_box_isolation_enabled is declared in hey_rt_internal.h. */
static HeyValue *hey_box_isolation_violation_box = NULL;

/* BOX REUSE. Every boxed temporary is one 32-byte HeyValue cell, born in hey_llvm_box_value and dying in
 * hey_llvm_release_value_ptr; untyped code makes and drops several per expression. A dead cell is kept on
 * its thread's short free list and handed to the next box instead of going back through malloc and free.
 * A box never crosses a thread (box_refs is non-atomic for that reason), and a cell released on another
 * thread simply joins that thread's list. The list is capped at HEY_BOX_POOL_CAP cells per thread, and it
 * is RETURNED to malloc when its thread ends (a thread-specific destructor) and, for the main thread, at
 * hey_runtime_shutdown -- so a finished program holds no parked cell and allocation accounting sees none.
 * The list is reached as FAST THREAD-LOCAL STATE describes: an initial-exec _Thread_local pointer on ELF,
 * the thread-specific slot on Darwin (where a _Thread_local read is a call that measured 2.6% of the
 * self-compile); the pthread key exists on both for its exit destructor. It is off until hey_runtime_init has
 * made its key, and off under the memory debuggers -- Guard Malloc, malloc scribbling, ASan -- and the
 * HEY_VIOLATE_* modes, because a reused cell would hide exactly the use-after-free those exist to catch. */
#define HEY_BOX_POOL_CAP 256u
/* Under AddressSanitizer box cells are not reused (a reused cell would hide a use-after-free), while the pool
 * itself stays on because it carries the thread's small block heap, which ASan checks through poisoning. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define HEY_BOX_CELL_REUSE 0
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) && !defined(HEY_BOX_CELL_REUSE)
#define HEY_BOX_CELL_REUSE 0
#endif
#ifndef HEY_BOX_CELL_REUSE
#define HEY_BOX_CELL_REUSE 1
#endif
/* SMALL BLOCK PAGES: the header blocks of records, arrays and inline String backings are 32 bytes to 1 KiB,
 * allocated and freed at a high rate by ordinary programs. They come from the runtime's own size-class pages
 * (free-list sharding, after mimalloc: Leijen, Zorn and de Moura, MSR-TR-2019-18), not from malloc:
 *   - a page is HEY_SMALL_PAGE_BYTES, aligned to its size, and holds blocks of one 16-byte class after its header;
 *   - each thread owns a heap with one current page per class; an allocation is one thread-slot read (the box
 *     pool's), then a free-list pop or a bump of the current page;
 *   - a free finds the page by masking the address (after a bitmap test that the address is one of ours, so a
 *     malloc block handed here is freed by free()); the page's owner pushes the block on the page's own list;
 *     any other thread pushes it on the page's atomic thread_free list, which the owner collects on a miss;
 *   - a page that empties goes back to a small global pool, and beyond it its memory goes back to the system
 *     (madvise, or a fresh mapping over it on Darwin; the range stays ours, so no header is ever unmapped);
 *   - a thread that ends abandons its pages with live blocks; the free that empties one retires it, and a
 *     later miss of the same class may adopt one first.
 * Blocks are not malloc blocks: nothing may free() or realloc() one (hey_string_backing_grow moves its block).
 * Off under malloc debugging and every HEY_VIOLATE_* falsification mode (the box pool's switches). Under
 * AddressSanitizer the pages stay on and poison every block that is free or not yet handed out, and a second
 * free of a block is reported, so the sanitizer runs test the allocator that ships. */
/* 16-byte classes from 32 to 256 bytes, then 64-byte classes to 1 KiB: a medium String (a line, a short
 * document) is a page block too instead of a malloc call. */
#ifdef HEY_VALUE_LAYOUT_COMPACT16
#define HEY_SMALL_FINE_CLASSES 16u
#define HEY_SMALL_CLASSES 28u
#else
#define HEY_SMALL_FINE_CLASSES 15u
#define HEY_SMALL_CLASSES 27u
#endif
/* HEY_SMALL_MAX_BYTES is defined in hey_rt_internal.h. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define HEY_SMALL_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) && !defined(HEY_SMALL_ASAN)
#define HEY_SMALL_ASAN 1
#endif
#ifdef HEY_SMALL_ASAN
#include <sanitizer/asan_interface.h>
#define HEY_SMALL_POISON(at, bytes) ASAN_POISON_MEMORY_REGION((at), (bytes))
#define HEY_SMALL_UNPOISON(at, bytes) ASAN_UNPOISON_MEMORY_REGION((at), (bytes))
#else
#define HEY_SMALL_POISON(at, bytes) ((void)(at), (void)(bytes))
#define HEY_SMALL_UNPOISON(at, bytes) ((void)(at), (void)(bytes))
#endif
#define HEY_SMALL_PAGE_SHIFT 14u
#define HEY_SMALL_PAGE_BYTES ((size_t)1 << HEY_SMALL_PAGE_SHIFT)
/* Empty pages kept for reuse instead of being returned to the system, across all threads. */
#define HEY_SMALL_POOL_PAGES 8u
/* Fresh pages are cut from segments of this many pages, mapped at once. */
#define HEY_SMALL_SEGMENT_PAGES 64u
/* HEY_REGION_CHUNK_SHIFT and HEY_REGION_CHUNK_BYTES are defined in hey_rt_internal.h. */
#define HEY_REGION_POOL_CHUNKS 1u
#define HEY_REGION_FREE_FRAME_CAP 64u
#define HEY_SLAB_OWNED_BIAS (UINT64_C(1) << 62)

#define HEY_REGION_TAIL_KEEP_BYTES (64u * 1024u)

typedef struct HeyArenaSlab {
  uintptr_t owner_id;
  struct HeyArenaSlab *next;
  size_t size;
  size_t used;
  size_t tail_high;
  size_t zero_rc_watermark;
  size_t local_live;
  _Atomic uint64_t pin_state;
  uint32_t open_scopes;
  uint32_t has_outlived;
} HeyArenaSlab;
#define HEY_REGION_CHUNK_HEADER ((sizeof(HeyArenaSlab) + 15u) & ~(size_t)15u)

struct HeyTlsArena;
typedef struct HeyRegion {
  struct HeyRegion *previous;
  struct HeyTlsArena *arena;
  HeyArenaSlab *saved_slab;
  HeyArenaSlab *oversize;
  size_t saved_used;
  size_t frame_live;
  uint64_t saved_pin_state;
  size_t saved_watermark;
  uint8_t zero_rc;
} HeyRegion;

typedef struct HeyTlsArena {
  HeyRegion *active;
  HeyArenaSlab *head_slab;
  HeyArenaSlab *pool_head;
  size_t pool_count;
  HeyRegion *free_frames;
  uint32_t free_frame_count;
  uint32_t frame_depth;
  uint32_t zero_rc_depth;
} HeyTlsArena;

static void hey_tls_arena_drain(HeyTlsArena *arena);

struct HeySmallHeap;
static void hey_small_heap_release(struct HeySmallHeap *heap);

typedef struct HeyBoxPool {
  HeyValue *head;
  unsigned int count;
  /* Decided once when this thread first boxes a value; workers isolate cells. */
  unsigned int cacheline_cells;
  uintptr_t self_id;               /* Cached (uintptr_t)pthread_self() for fast hey_small_give ownership checks */
  struct HeySmallHeap *small_heap; /* SMALL BLOCK PAGES: this thread's heap, made on first use */
  HeyOptThreadSketch *opt_sketch;  /* HEY_OPT_PROFILE=1: NULL when off (default) */
  int64_t box_sample_countdown;    /* HEY_OPT_PROFILE=1: thread-local Poisson countdown */
  HeyTlsArena arena;               /* Fast stack-disciplined 2 MiB TLS bump arena */
} HeyBoxPool;
static int hey_box_pool_ready = 0;
static pthread_key_t hey_box_pool_key;
static pthread_t hey_box_pool_main_thread;
static HeyBoxPool hey_box_pool_main = {.box_sample_countdown = INT64_MAX};
#if HEY_FAST_TLS || defined(__APPLE__)
#define HEY_BOX_POOL_TLS 1
#define hey_box_pool_tls_get() ((HeyBoxPool *)hey_hot_tls.box_pool)
#define hey_box_pool_tls_set(p) (hey_hot_tls.box_pool = (void *)(p))
#else
#define HEY_BOX_POOL_TLS 0
#endif
#if !HEY_FAST_TLS && defined(__APPLE__)
/* MAIN STACK SHORTCUT. Without fast thread-local storage every box made or retired asks pthread_getspecific
 * (a call through a library stub) for its thread's list. Threads' stacks never overlap, so a frame inside the
 * main thread's stack proves the caller is the main thread, and one compare finds its list. Only the main
 * thread writes hey_box_main_stack.span: the stack's size once its key holds the main list, 0 before and once
 * its key's destructor ends that list, so the shortcut always answers what the key would. Any other stack (another thread,
 * a signal stack) asks the key. */
#define HEY_BOX_MAIN_SHORTCUT 1
static struct {
  uintptr_t low;
  _Atomic uintptr_t span; /* span is 0 while the main thread's key does not hold the main list */
  uintptr_t stack_bytes;
} hey_box_main_stack;
#else
#define HEY_BOX_MAIN_SHORTCUT 0
#endif

static void (*hey_small_heap_release_hook)(struct HeySmallHeap *) = NULL;
static void (*hey_tls_arena_drain_hook)(HeyTlsArena *) = NULL;

static void hey_box_pool_drain(HeyBoxPool *pool) {
  if (!pool) return;
  while (pool->head) {
    HeyValue *next = (HeyValue *)(void *)pool->head->as.array_value;
    hey_small_give(pool->head, sizeof(HeyValue));
    pool->head = next;
  }
  pool->count = 0;
  if (hey_tls_arena_drain_hook) {
    hey_tls_arena_drain_hook(&pool->arena);
  }
  if (pool->small_heap && hey_small_heap_release_hook) {
    hey_small_heap_release_hook(pool->small_heap);
  }
  pool->small_heap = NULL;
}

/* What an ending thread sees after its pool is drained: never a reused cell (the count is at the cap) and no small
 * block heap (hey_small_take_slow refuses it), so a later thread-exit destructor that boxes or allocates gets
 * plain malloc blocks and no page can keep the dead thread as its owner. It is shared by every ending thread and
 * never written. */
static HeyBoxPool hey_box_pool_ended = {.count = HEY_BOX_POOL_CAP};

HEY_RT_INTERNAL int hey_box_pool_is_ended_opaque(const void *pool) {
  return pool == (const void *)&hey_box_pool_ended;
}

HEY_RT_INTERNAL HeyOptThreadSketch **hey_box_pool_opt_sketch_slot(void *pool) {
  return &((HeyBoxPool *)pool)->opt_sketch;
}

HEY_RT_INTERNAL int64_t *hey_box_pool_countdown_slot(void *pool) {
  return &((HeyBoxPool *)pool)->box_sample_countdown;
}

HEY_RT_INTERNAL void hey_box_pool_thread_end(void *pool) {
  /* The system clears a key before each destructor pass, so the ended marker is put back every pass: a later
   * destructor in a later pass must still find it. */
  if (pool == &hey_box_pool_ended) {
    pthread_setspecific(hey_box_pool_key, &hey_box_pool_ended);
    return;
  }
#if HEY_BOX_MAIN_SHORTCUT
  if (pool == &hey_box_pool_main) atomic_store_explicit(&hey_box_main_stack.span, 0, memory_order_relaxed);
#endif
  if (__builtin_expect(((HeyBoxPool *)pool)->opt_sketch != NULL, 0) &&
      hey_rt_opt_profile_ops && hey_rt_opt_profile_ops->detach_sketch) {
    hey_rt_opt_profile_ops->detach_sketch(pool);
  }
  hey_box_pool_drain((HeyBoxPool *)pool);
  if (pool != &hey_box_pool_main) free(pool);
  pthread_setspecific(hey_box_pool_key, &hey_box_pool_ended);
#if HEY_BOX_POOL_TLS
  hey_box_pool_tls_set(&hey_box_pool_ended);
#endif
}

/* A worker thread's list sits alone on a cache line: the lists of different threads, allocated a few bytes apart, shared lines, and every box made or freed on one worker invalidated its neighbours' lists. */
static void *hey_box_pool_alloc_aligned(void) {
  size_t bytes = (sizeof(HeyBoxPool) + HEY_RUNQ_LINE - 1) & ~(size_t)(HEY_RUNQ_LINE - 1);
  void *p = NULL;
  if (posix_memalign(&p, HEY_RUNQ_LINE, bytes) != 0) return NULL;
  memset(p, 0, bytes);
  ((HeyBoxPool *)p)->box_sample_countdown = INT64_MAX;
  return p;
}

/* The calling thread's list, made on first use when CREATE is set; NULL when reuse is off. */
__attribute__((noinline)) static HeyBoxPool *hey_box_pool_current_slow(int create) {
  if (!hey_box_pool_ready) return NULL;
#if HEY_BOX_POOL_TLS
  HeyBoxPool *pool = hey_box_pool_tls_get();
  if (!pool) pool = (HeyBoxPool *)pthread_getspecific(hey_box_pool_key);
#else
  HeyBoxPool *pool = (HeyBoxPool *)pthread_getspecific(hey_box_pool_key);
#endif
  if (pool) {
#if HEY_BOX_POOL_TLS
    hey_box_pool_tls_set(pool);
#endif
    return pool;
  }
  if (!create) return NULL;
  pthread_t self = pthread_self();
  pool = pthread_equal(self, hey_box_pool_main_thread) ? &hey_box_pool_main : (HeyBoxPool *)hey_box_pool_alloc_aligned();
  /* Compute the worker-vs-ordinary allocation policy here, not on every new box.
   * Darwin _Thread_local reads are calls and the actor send path is latency-sensitive. */
  if (pool) {
    pool->cacheline_cells = hey_current_worker_index != SIZE_MAX;
    pool->self_id = (uintptr_t)self;
  }
  if (pool && pthread_setspecific(hey_box_pool_key, pool) != 0) {
    if (pool != &hey_box_pool_main) free(pool);
    pool = NULL;
  }
  if (__builtin_expect(hey_opt_profile_enabled, 0) && pool &&
      hey_rt_opt_profile_ops && hey_rt_opt_profile_ops->attach_sketch) {
    hey_rt_opt_profile_ops->attach_sketch(pool);
  }
#if HEY_BOX_MAIN_SHORTCUT
  if (pool == &hey_box_pool_main) atomic_store_explicit(&hey_box_main_stack.span, hey_box_main_stack.stack_bytes, memory_order_relaxed);
#endif
#if HEY_BOX_POOL_TLS
  hey_box_pool_tls_set(pool);
#endif
  return pool;
}

static inline HeyBoxPool *hey_box_pool_current(int create) {
#if HEY_BOX_MAIN_SHORTCUT
  /* The span is set only once the main list exists, so a hit also answers hey_box_pool_ready. */
  if (__builtin_expect((uintptr_t)__builtin_frame_address(0) - hey_box_main_stack.low <
                           atomic_load_explicit(&hey_box_main_stack.span, memory_order_relaxed),
                       1)) {
    return &hey_box_pool_main;
  }
#endif
#if HEY_BOX_POOL_TLS
  HeyBoxPool *pool = hey_box_pool_tls_get();
  if (__builtin_expect(pool != NULL, 1)) return pool;
#endif
  return hey_box_pool_current_slow(create);
}

HEY_RT_INTERNAL void *hey_box_pool_current_opaque(int create) {
  return (void *)hey_box_pool_current(create);
}

static inline int hey_box_cell_in_region(const void *box) {
  if (__builtin_expect(!__atomic_load_n(&hey_zero_rc_ever_opened, __ATOMIC_RELAXED), 1)) return 0;
  return hey_region_owns_box_cell(box);
}

/* Retire a box CELL whose payload is already gone (released, or moved into a container by a consuming
 * shim). The cell joins its thread's free list exactly as hey_llvm_release_value_ptr's does, so a shim
 * that takes its argument box hands the cell to the next box instead of to free(). A plain free() here
 * starved the list: every consumed box was then paid for twice, once by free and once by the malloc of
 * the next box. */
HEY_RT_INTERNAL void hey_box_cell_retire(HeyValue *box) {
  if (!box) return;
  if (__builtin_expect(hey_box_cell_in_region(box), 0)) return;
  if (hey_alloc_stats_enabled) hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_BOXES_RETIRED, 1);
  HeyBoxPool *pool = hey_box_pool_current(1);
  if (HEY_BOX_CELL_REUSE && pool && pool->count < HEY_BOX_POOL_CAP) {
    /* See BOX REUSE: the dead cell links the free list through its payload word. */
    box->kind = HEY_NIL;
    box->as.array_value = (HeyJsonArray *)(void *)pool->head;
    pool->head = box;
    pool->count += 1;
    return;
  }
  hey_small_give(box, sizeof(HeyValue));
}

/* The size class of a block of `bytes` (17 to 256), or HEY_SMALL_CLASSES when it has none. */
static inline unsigned int hey_small_class(size_t bytes) {
#ifdef HEY_SMALL_CACHE_OFF
  (void)bytes;
  return HEY_SMALL_CLASSES;
#endif
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  if (bytes == 0 || bytes > HEY_SMALL_MAX_BYTES) return HEY_SMALL_CLASSES;
  if (bytes <= 256) return (unsigned int)((bytes + 15) / 16) - 1;
  return HEY_SMALL_FINE_CLASSES - 1u + (unsigned int)((bytes - 256 + 63) / 64);
#else
  if (bytes < 17 || bytes > HEY_SMALL_MAX_BYTES) return HEY_SMALL_CLASSES;
  if (bytes <= 256) return (unsigned int)((bytes + 15) / 16) - 2;
  return HEY_SMALL_FINE_CLASSES - 1u + (unsigned int)((bytes - 256 + 63) / 64);
#endif
}

static inline size_t hey_small_class_bytes(unsigned int c) {
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  return c < HEY_SMALL_FINE_CLASSES ? ((size_t)c + 1) * 16 : 256 + ((size_t)c - (HEY_SMALL_FINE_CLASSES - 1u)) * 64;
#else
  return c < HEY_SMALL_FINE_CLASSES ? ((size_t)c + 2) * 16 : 256 + ((size_t)c - (HEY_SMALL_FINE_CLASSES - 1u)) * 64;
#endif
}

typedef struct HeySmallHeap HeySmallHeap;
typedef struct HeySmallPage {
  /* Owner-only: the free list, the uncut tail, and the blocks not yet freed (counting remote frees that
   * thread_free still holds, so a page is empty only once those are collected). */
  void *free;
  char *bump;
  char *end;
  uint32_t used;
  uint8_t cls;
  uint8_t list; /* HEY_SMALL_LIST_*: which of its heap's lists holds the page */
  /* Shared with other threads. */
  _Atomic(void *) thread_free;
  atomic_uintptr_t owner;          /* the owning thread's pthread_self, 0 while abandoned or pooled */
  _Atomic(HeySmallHeap *) heap;    /* the owning heap, NULL while abandoned or pooled */
  atomic_int full;                 /* the owner found no free block: a remote free must queue the page */
  atomic_int queued;               /* the page sits on its heap's delayed stack */
  atomic_int remote_inflight;      /* remote frees between their first and last touch of this header */
  atomic_int abandoned;            /* on hey_small_abandoned; written only under hey_small_lock */
  struct HeySmallPage *delayed_next;
  struct HeySmallPage *prev, *next;
} HeySmallPage;
#define HEY_SMALL_PAGE_HEADER (((sizeof(HeySmallPage) + 63u) / 64u) * 64u)
enum { HEY_SMALL_LIST_CURRENT = 0, HEY_SMALL_LIST_AVAILABLE = 1, HEY_SMALL_LIST_FULL = 2, HEY_SMALL_LIST_NONE = 3 };

struct HeySmallHeap {
  HeySmallPage *current[HEY_SMALL_CLASSES];
  HeySmallPage *available[HEY_SMALL_CLASSES]; /* pages with free blocks, not current */
  HeySmallPage *full[HEY_SMALL_CLASSES];      /* pages that had none when last current */
  _Atomic(HeySmallPage *) delayed;            /* pages that received a remote free */
  atomic_size_t remote_frees_pending;         /* remote frees waiting for owner collection */
  atomic_int releasing;                       /* set while the owner thread is tearing down this heap */
  HeySmallHeap *next_free;
};

/* The current page of a class with nothing in it, so the fast path needs no NULL test. */
static HeySmallPage hey_small_empty_page;

/* Which 16 KiB granules are small pages: a three-level radix bitmap over a 48-bit address space
 * (14-bit page offset + 12-bit L2 bitmap [512 B per 64 MiB] + 11-bit L1 table [16 KiB per 128 GiB]
 * + 11-bit static L0 root [2048 slots in .bss]). Bits are set before a page is first used and cleared
 * before it is unmapped, touching ~32.5 KiB instead of a flat 512 KiB root calloc. */
#define HEY_SMALL_MAP_L0_SLOTS ((size_t)1 << 11)
#define HEY_SMALL_MAP_L1_SLOTS ((size_t)1 << 11)
#define HEY_SMALL_MAP_L2_BYTES ((size_t)1 << 9)
static _Atomic(_Atomic(atomic_uchar *) *) hey_small_map_l0[HEY_SMALL_MAP_L0_SLOTS];
static pthread_mutex_t hey_small_lock = PTHREAD_MUTEX_INITIALIZER;
static HeySmallPage *hey_small_pool;                       /* empty pages, under hey_small_lock */
static size_t hey_small_pool_count;
#define HEY_SMALL_RETURN_BATCH 4u
static HeySmallPage *hey_small_returning[HEY_SMALL_RETURN_BATCH];
static size_t hey_small_returning_count;
static HeySmallPage *hey_small_abandoned[HEY_SMALL_CLASSES]; /* under hey_small_lock */
static char *hey_small_segment_next, *hey_small_segment_end; /* under hey_small_lock */
static HeySmallHeap *hey_small_free_heaps;                 /* under hey_small_lock; heaps are never freed */
static atomic_size_t hey_small_pages_mapped; /* pages holding memory: in use or pooled, not returned */
/* Pages whose memory went back to the system; under hey_small_lock. The registry is allocator metadata in
 * memory the allocator maps itself, like its pages, never heap memory that would outlive the program. */
static HeySmallPage **hey_small_cold;
static size_t hey_small_cold_count, hey_small_cold_capacity;
static size_t hey_small_return_calls; /* system calls that returned page memory; under hey_small_lock */
static atomic_size_t hey_arena_return_calls; /* munmap calls returning arena slab pages to OS */
static void hey_tls_arena_drain(HeyTlsArena *arena);

/* A free block's link to the next one lives in its first word, which stays poisoned under ASan between uses. */
static inline void *hey_small_link(void *block) {
  HEY_SMALL_UNPOISON(block, sizeof(void *));
  void *next = *(void **)block;
  HEY_SMALL_POISON(block, sizeof(void *));
  return next;
}
static inline void hey_small_set_link(void *block, void *next) {
  HEY_SMALL_UNPOISON(block, sizeof(void *));
  *(void **)block = next;
  HEY_SMALL_POISON(block, sizeof(void *));
}

static inline HeySmallPage *hey_small_page_of(const void *block) {
  uintptr_t address = (uintptr_t)block;
  if (address >> 48) return NULL;
  _Atomic(atomic_uchar *) *l1 = atomic_load_explicit(&hey_small_map_l0[(address >> 37) & 0x7ffu], memory_order_acquire);
  if (!l1) return NULL;
  atomic_uchar *bits = atomic_load_explicit(&l1[(address >> 26) & 0x7ffu], memory_order_acquire);
  if (!bits) return NULL;
  uintptr_t granule = (address >> HEY_SMALL_PAGE_SHIFT) & 0xfffu;
  if (!((atomic_load_explicit(&bits[granule >> 3], memory_order_relaxed) >> (granule & 7u)) & 1u)) return NULL;
  return (HeySmallPage *)(address & ~(uintptr_t)(HEY_SMALL_PAGE_BYTES - 1));
}

static int hey_small_map_mark(HeySmallPage *page, int on) {
  uintptr_t address = (uintptr_t)page;
  if (address >> 48) return 0;
  _Atomic(_Atomic(atomic_uchar *) *) *l0_slot = &hey_small_map_l0[(address >> 37) & 0x7ffu];
  _Atomic(atomic_uchar *) *l1 = atomic_load_explicit(l0_slot, memory_order_acquire);
  if (!l1) {
    _Atomic(atomic_uchar *) *fresh_l1 = (_Atomic(atomic_uchar *) *)calloc(HEY_SMALL_MAP_L1_SLOTS, sizeof(_Atomic(atomic_uchar *)));
    if (!fresh_l1) return 0;
    _Atomic(atomic_uchar *) *expected_l1 = NULL;
    if (atomic_compare_exchange_strong_explicit(l0_slot, &expected_l1, fresh_l1, memory_order_acq_rel, memory_order_acquire)) l1 = fresh_l1;
    else { free(fresh_l1); l1 = expected_l1; }
  }
  _Atomic(atomic_uchar *) *l1_slot = &l1[(address >> 26) & 0x7ffu];
  atomic_uchar *bits = atomic_load_explicit(l1_slot, memory_order_acquire);
  if (!bits) {
    atomic_uchar *fresh = (atomic_uchar *)calloc(HEY_SMALL_MAP_L2_BYTES, 1);
    if (!fresh) return 0;
    atomic_uchar *expected = NULL;
    if (atomic_compare_exchange_strong_explicit(l1_slot, &expected, fresh, memory_order_acq_rel, memory_order_acquire)) bits = fresh;
    else { free(fresh); bits = expected; }
  }
  uintptr_t granule = (address >> HEY_SMALL_PAGE_SHIFT) & 0xfffu;
  unsigned char bit = (unsigned char)(1u << (granule & 7u));
  if (on) atomic_fetch_or_explicit(&bits[granule >> 3], bit, memory_order_release);
  else atomic_fetch_and_explicit(&bits[granule >> 3], (unsigned char)~bit, memory_order_release);
  return 1;
}

static void hey_small_list_push(HeySmallPage **head, HeySmallPage *page, int list) {
  page->prev = NULL;
  page->next = *head;
  if (*head) (*head)->prev = page;
  *head = page;
  page->list = (uint8_t)list;
}

static void hey_small_list_remove(HeySmallPage **head, HeySmallPage *page) {
  if (page->prev) page->prev->next = page->next;
  else *head = page->next;
  if (page->next) page->next->prev = page->prev;
  page->prev = page->next = NULL;
  page->list = HEY_SMALL_LIST_NONE;
}

/* An empty page, from the pool or a segment; NULL when the system has none to give. Called under the lock. */
static HeySmallPage *hey_small_page_fresh_locked(void) {
  if (hey_small_pool) {
    HeySmallPage *page = hey_small_pool;
    hey_small_pool = page->next;
    hey_small_pool_count--;
    return page;
  }
  if (hey_small_returning_count) return hey_small_returning[--hey_small_returning_count]; /* still mapped */
  if (hey_small_cold_count) {
    HeySmallPage *page = hey_small_cold[--hey_small_cold_count];
    atomic_fetch_add_explicit(&hey_small_pages_mapped, 1, memory_order_relaxed);
    return page;
  }
  if (hey_small_segment_next == hey_small_segment_end) {
    size_t bytes = HEY_SMALL_SEGMENT_PAGES * HEY_SMALL_PAGE_BYTES;
    size_t span = bytes + HEY_SMALL_PAGE_BYTES;
    unsigned char *raw = (unsigned char *)mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) return NULL;
    uintptr_t start = ((uintptr_t)raw + HEY_SMALL_PAGE_BYTES - 1) & ~(uintptr_t)(HEY_SMALL_PAGE_BYTES - 1);
    size_t before = (size_t)(start - (uintptr_t)raw);
    size_t after = span - before - bytes;
    if (before) munmap(raw, before);
    if (after) munmap((unsigned char *)start + bytes, after);
    if ((start + bytes) >> 48) { munmap((void *)start, bytes); return NULL; }
    hey_small_segment_next = (char *)start;
    hey_small_segment_end = (char *)start + bytes;
  }
  HeySmallPage *page = (HeySmallPage *)(void *)hey_small_segment_next;
  if (!hey_small_map_mark(page, 1)) return NULL;
  hey_small_segment_next += HEY_SMALL_PAGE_BYTES;
  atomic_fetch_add_explicit(&hey_small_pages_mapped, 1, memory_order_relaxed);
  return page;
}

/* Pages past the pool wait here, still holding their memory, until a batch is full; then the whole batch goes
 * back to the system at once, one call per run of adjacent pages instead of one per page. A page waiting here is
 * reused before a cold one, so memory that is freed and soon needed again is never returned and faulted back in.
 * The pool and one batch bound what stays mapped. Under hey_small_lock. */

/* Make room for N more cold pages; 0 when the registry cannot grow. Called under the lock. */
static int hey_small_cold_reserve_locked(size_t n) {
  if (hey_small_cold_count + n <= hey_small_cold_capacity) return 1;
  size_t capacity = hey_small_cold_capacity ? hey_small_cold_capacity : 4096 / sizeof *hey_small_cold;
  while (capacity < hey_small_cold_count + n) capacity *= 2;
  void *mapped = mmap(NULL, capacity * sizeof *hey_small_cold, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (mapped == MAP_FAILED) return 0;
  HeySmallPage **grown = (HeySmallPage **)mapped;
  if (hey_small_cold_count) memcpy(grown, hey_small_cold, hey_small_cold_count * sizeof *grown);
  if (hey_small_cold) munmap(hey_small_cold, hey_small_cold_capacity * sizeof *grown);
  hey_small_cold = grown;
  hey_small_cold_capacity = capacity;
  return 1;
}

/* Give the memory of RUN pages starting at FIRST back to the system, keeping the address range ours. */
static int hey_small_return_run(HeySmallPage *first, size_t run) {
  size_t bytes = run * HEY_SMALL_PAGE_BYTES;
  hey_small_return_calls++;
#if defined(__APPLE__)
  /* Darwin keeps MADV_DONTNEED and MADV_FREE_REUSABLE pages resident until memory is short; a fresh
   * anonymous mapping over the same range gives the memory back now and keeps the address range ours. */
  return mmap(first, bytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == (void *)first ? 0 : -1;
#else
  return madvise(first, bytes, MADV_DONTNEED);
#endif
}

/* Return the whole waiting batch, sorted by address so adjacent pages go back in one call. A page whose memory
 * could not be returned goes to the pool instead (over its size), so no page is ever lost. */
static void hey_small_return_batch_locked(void) {
  size_t n = hey_small_returning_count;
  hey_small_returning_count = 0;
  for (size_t i = 1; i < n; i++) {
    HeySmallPage *page = hey_small_returning[i];
    size_t j = i;
    while (j > 0 && (uintptr_t)hey_small_returning[j - 1] > (uintptr_t)page) { hey_small_returning[j] = hey_small_returning[j - 1]; j--; }
    hey_small_returning[j] = page;
  }
  int registry = hey_small_cold_reserve_locked(n);
  size_t i = 0;
  while (i < n) {
    size_t run = 1;
    while (i + run < n && (char *)hey_small_returning[i + run] == (char *)hey_small_returning[i] + run * HEY_SMALL_PAGE_BYTES) run++;
    int returned = registry && hey_small_return_run(hey_small_returning[i], run) == 0;
    for (size_t k = i; k < i + run; k++) {
      HeySmallPage *page = hey_small_returning[k];
      if (returned) {
        hey_small_cold[hey_small_cold_count++] = page;
        atomic_fetch_sub_explicit(&hey_small_pages_mapped, 1, memory_order_relaxed);
      } else {
        page->next = hey_small_pool;
        hey_small_pool = page;
        hey_small_pool_count++;
      }
    }
    i += run;
  }
}

/* An empty page leaves its heap: back to the pool, or once the pool is full into the batch that goes back to
 * the system together. The address range stays ours (never munmap): nothing can fail half way, and on Linux no
 * mapping splits. */
static void hey_small_page_retire_locked(HeySmallPage *page) {
  atomic_store_explicit(&page->owner, 0, memory_order_relaxed);
  atomic_store_explicit(&page->heap, NULL, memory_order_relaxed);
  atomic_store_explicit(&page->abandoned, 0, memory_order_relaxed);
  page->list = HEY_SMALL_LIST_NONE;
  if (hey_small_pool_count < HEY_SMALL_POOL_PAGES) {
    page->next = hey_small_pool;
    hey_small_pool = page;
    hey_small_pool_count++;
    return;
  }
  hey_small_returning[hey_small_returning_count++] = page;
  if (hey_small_returning_count == HEY_SMALL_RETURN_BATCH) hey_small_return_batch_locked();
}

static void hey_small_page_retire(HeySmallPage *page) {
  pthread_mutex_lock(&hey_small_lock);
  hey_small_page_retire_locked(page);
  pthread_mutex_unlock(&hey_small_lock);
}

/* Move the blocks other threads freed onto the owner's list. */
static void hey_small_collect(HeySmallPage *page) {
  void *list = atomic_exchange_explicit(&page->thread_free, NULL, memory_order_seq_cst);
  while (list) {
    void *next = hey_small_link(list);
    hey_small_set_link(list, page->free);
    page->free = list;
    page->used--;
    list = next;
  }
}

/* No block is live and no other thread is still touching the header: the page may leave. */
static inline int hey_small_page_idle(HeySmallPage *page) {
  return page->used == 0 && atomic_load_explicit(&page->remote_inflight, memory_order_acquire) == 0 &&
         atomic_load_explicit(&page->queued, memory_order_acquire) == 0;
}

static void hey_small_page_own(HeySmallHeap *heap, HeySmallPage *page, uintptr_t self) {
  atomic_store_explicit(&page->heap, heap, memory_order_relaxed);
  atomic_store_explicit(&page->full, 0, memory_order_relaxed);
  atomic_store_explicit(&page->owner, self, memory_order_release);
}

/* Take the page out of whichever heap list holds it. */
static void hey_small_page_unlist(HeySmallHeap *heap, HeySmallPage *page) {
  unsigned int c = page->cls;
  if (page->list == HEY_SMALL_LIST_AVAILABLE) hey_small_list_remove(&heap->available[c], page);
  else if (page->list == HEY_SMALL_LIST_FULL) hey_small_list_remove(&heap->full[c], page);
  else if (page->list == HEY_SMALL_LIST_CURRENT && heap->current[c] == page) {
    heap->current[c] = &hey_small_empty_page;
    page->list = HEY_SMALL_LIST_NONE;
  }
}

#define HEY_SMALL_REMOTE_SWEEP_THRESHOLD 256u

/* Pages that other threads freed into come back collected (available, current, or retired when empty). */
static void hey_small_take_delayed(HeySmallHeap *heap, uintptr_t self) {
  HeySmallPage *page = atomic_exchange_explicit(&heap->delayed, NULL, memory_order_acquire);
  while (page) {
    HeySmallPage *next = page->delayed_next;
    int mine = atomic_load_explicit(&page->owner, memory_order_acquire) == self;
    atomic_store_explicit(&page->queued, 0, memory_order_seq_cst);
    if (mine) {
      hey_small_collect(page);
      if (page->list == HEY_SMALL_LIST_AVAILABLE && hey_small_page_idle(page)) {
        hey_small_page_unlist(heap, page);
        hey_small_page_retire(page);
      } else if (page->list == HEY_SMALL_LIST_FULL && page->free) {
        hey_small_list_remove(&heap->full[page->cls], page);
        atomic_store_explicit(&page->full, 0, memory_order_relaxed);
        if (hey_small_page_idle(page)) hey_small_page_retire(page);
        else hey_small_list_push(&heap->available[page->cls], page, HEY_SMALL_LIST_AVAILABLE);
      }
    }
    page = next;
  }
}

__attribute__((noinline)) static void hey_small_drain_remote(HeySmallHeap *heap) {
  atomic_store_explicit(&heap->remote_frees_pending, 0, memory_order_relaxed);
  uintptr_t self = (uintptr_t)pthread_self();
  hey_small_take_delayed(heap, self);
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) {
    HeySmallPage *cur = heap->current[c];
    if (cur != &hey_small_empty_page && atomic_load_explicit(&cur->thread_free, memory_order_relaxed) != NULL) {
      hey_small_collect(cur);
    }
    HeySmallPage *page = heap->available[c];
    while (page) {
      HeySmallPage *next = page->next;
      if (atomic_load_explicit(&page->thread_free, memory_order_relaxed) != NULL) hey_small_collect(page);
      if (hey_small_page_idle(page)) {
        hey_small_list_remove(&heap->available[c], page);
        hey_small_page_retire(page);
      }
      page = next;
    }
  }
}

static HeySmallHeap *hey_small_heap_acquire(void) {
  if (!hey_small_heap_release_hook) hey_small_heap_release_hook = hey_small_heap_release;
  pthread_mutex_lock(&hey_small_lock);
  HeySmallHeap *heap = hey_small_free_heaps;
  if (heap) hey_small_free_heaps = heap->next_free;
  pthread_mutex_unlock(&hey_small_lock);
  if (!heap) {
    heap = (HeySmallHeap *)calloc(1, sizeof(HeySmallHeap));
    if (!heap) return NULL;
  }
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) {
    heap->current[c] = &hey_small_empty_page;
    heap->available[c] = heap->full[c] = NULL;
  }
  atomic_store_explicit(&heap->remote_frees_pending, 0, memory_order_relaxed);
  atomic_store_explicit(&heap->releasing, 0, memory_order_relaxed);
  heap->next_free = NULL;
  return heap;
}

/* The miss path of class C: collect, then another page of this heap, then an abandoned page, then a fresh one.
 * Returns a block, or NULL when no page can be had (the caller falls back to malloc). */
__attribute__((noinline)) static void *hey_small_take_slow(HeyBoxPool *pool, unsigned int c);

/* Direct fixed-class small allocator helper: preserves HEY_SMALL_ASAN unpoisoning and HEY_VIOLATE_* malloc fallback. */
static inline void *hey_small_take_class_inline(unsigned int c, size_t size) {
#ifndef HEY_SMALL_CACHE_OFF
  HeyBoxPool *pool = hey_box_pool_current(1);
  if (__builtin_expect(pool != NULL, 1)) {
    HeySmallHeap *heap = pool->small_heap;
    if (__builtin_expect(heap != NULL, 1)) {
      if (__builtin_expect(atomic_load_explicit(&heap->remote_frees_pending, memory_order_relaxed) >= HEY_SMALL_REMOTE_SWEEP_THRESHOLD, 0)) {
        hey_small_drain_remote(heap);
      }
      HeySmallPage *page = heap->current[c];
      void *block = page->free;
      if (__builtin_expect(block != NULL, 1)) {
        page->free = hey_small_link(block);
        page->used++;
        HEY_SMALL_UNPOISON(block, size);
        return block;
      }
      if (__builtin_expect((size_t)(page->end - page->bump) >= size, 1)) {
        block = page->bump;
        page->bump += size;
        page->used++;
        HEY_SMALL_UNPOISON(block, size);
        return block;
      }
    }
    void *block = hey_small_take_slow(pool, c);
    if (block) return block;
  }
#else
  (void)c;
#endif
  void *block = malloc(size);
  if (!block) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  return block;
}

#ifdef HEY_VALUE_LAYOUT_COMPACT16
void *hey_small_alloc_class_0(void) { return hey_small_take_class_inline(0u, 16u); }
void *hey_small_alloc_class_1(void) { return hey_small_take_class_inline(1u, 32u); }
void *hey_small_alloc_class_2(void) { return hey_small_take_class_inline(2u, 48u); }
void *hey_small_alloc_class_3(void) { return hey_small_take_class_inline(3u, 64u); }
void *hey_small_alloc_class_4(void) { return hey_small_take_class_inline(4u, 80u); }
void *hey_small_alloc_class_5(void) { return hey_small_take_class_inline(5u, 96u); }
#else
void *hey_small_alloc_class_0(void) { return hey_small_take_class_inline(0u, 32u); }
void *hey_small_alloc_class_1(void) { return hey_small_take_class_inline(1u, 48u); }
void *hey_small_alloc_class_2(void) { return hey_small_take_class_inline(2u, 64u); }
void *hey_small_alloc_class_3(void) { return hey_small_take_class_inline(3u, 80u); }
void *hey_small_alloc_class_4(void) { return hey_small_take_class_inline(4u, 96u); }
void *hey_small_alloc_class_5(void) { return hey_small_take_class_inline(5u, 112u); }
#endif

void hey_small_free_block(void *block, size_t bytes) {
  hey_small_give(block, bytes);
}

static inline HeyValue *hey_llvm_small_box_finish(void *raw, HeyValue value) {
  HeyValue *box = (HeyValue *)raw;
  *box = value;
  box->box_refs = 0;
  hey_alloc_note_xmalloc(sizeof(HeyValue));
  if (__builtin_expect(hey_alloc_stats_enabled, 0)) {
    hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_BOXES_MADE, 1);
  }
  return box;
}

HeyValue *hey_llvm_small_box_init_i64(void *raw, int64_t value) {
  HeyValue out = {0};
  out.kind = HEY_INT;
  out.as.int_value = (long)value;
  return hey_llvm_small_box_finish(raw, out);
}

HeyValue *hey_llvm_small_box_init_f64(void *raw, double value) {
  HeyValue out = {0};
  out.kind = HEY_FLOAT;
  out.as.float_value = value;
  return hey_llvm_small_box_finish(raw, out);
}

HeyValue *hey_llvm_small_box_init_bool(void *raw, int64_t value) {
  HeyValue out = {0};
  out.kind = HEY_BOOL;
  out.as.bool_value = value != 0 ? 1 : 0;
  return hey_llvm_small_box_finish(raw, out);
}

/* A block of at least `bytes`. The caller accounts for it exactly as it accounted for the malloc this replaces,
 * and gives it back with hey_small_give, never free(). */
HEY_RT_INTERNAL void *hey_small_take(size_t bytes) {
  unsigned int c = hey_small_class(bytes);
  if (c < HEY_SMALL_CLASSES) {
    return hey_small_take_class_inline(c, hey_small_class_bytes(c));
  }
  void *block = malloc(bytes);
  if (!block) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  return block;
}

__attribute__((noinline)) static void *hey_small_take_slow(HeyBoxPool *pool, unsigned int c) {
  HeySmallHeap *heap = pool->small_heap;
  if (!heap) {
    if (pool == &hey_box_pool_ended) return NULL; /* the thread is ending: malloc, never a page it would own */
    heap = hey_small_heap_acquire();
    if (!heap) return NULL;
    pool->small_heap = heap;
  }
  uintptr_t self = (uintptr_t)pthread_self();
  HeySmallPage *page = heap->current[c];
  if (page != &hey_small_empty_page) {
    hey_small_collect(page);
    if (!page->free) {
      /* Full: park it where a remote free can find it. The flag goes up before the last look at thread_free,
       * so a remote free either lands in that look or sees the flag and queues the page. */
      heap->current[c] = &hey_small_empty_page;
      hey_small_list_push(&heap->full[c], page, HEY_SMALL_LIST_FULL);
      atomic_store_explicit(&page->full, 1, memory_order_seq_cst);
      if (atomic_load_explicit(&page->thread_free, memory_order_seq_cst)) {
        hey_small_collect(page);
        hey_small_list_remove(&heap->full[c], page);
        atomic_store_explicit(&page->full, 0, memory_order_relaxed);
        heap->current[c] = page;
        page->list = HEY_SMALL_LIST_CURRENT;
      }
    }
  }
  page = heap->current[c];
  if (page == &hey_small_empty_page) {
    atomic_store_explicit(&heap->remote_frees_pending, 0, memory_order_relaxed);
    hey_small_take_delayed(heap, self);
    if (heap->available[c]) {
      page = heap->available[c];
      hey_small_list_remove(&heap->available[c], page);
      hey_small_collect(page);
    } else {
      pthread_mutex_lock(&hey_small_lock);
      page = hey_small_abandoned[c];
      int adopted = page != NULL;
      if (adopted) {
        hey_small_list_remove(&hey_small_abandoned[c], page);
        atomic_store_explicit(&page->abandoned, 0, memory_order_relaxed);
      } else {
        page = hey_small_page_fresh_locked();
      }
      pthread_mutex_unlock(&hey_small_lock);
      if (!page) return NULL;
      if (adopted) {
        hey_small_page_own(heap, page, self); /* adopted: its blocks, and the frees made while it had no owner */
        hey_small_collect(page);
      } else {
        page->free = NULL;
        page->bump = (char *)page + HEY_SMALL_PAGE_HEADER;
        page->end = (char *)page + HEY_SMALL_PAGE_BYTES;
        page->used = 0;
        page->cls = (uint8_t)c;
        atomic_store_explicit(&page->thread_free, NULL, memory_order_relaxed);
        atomic_store_explicit(&page->queued, 0, memory_order_relaxed);
        atomic_store_explicit(&page->remote_inflight, 0, memory_order_relaxed);
        atomic_store_explicit(&page->abandoned, 0, memory_order_relaxed);
        page->delayed_next = NULL;
        HEY_SMALL_POISON(page->bump, (size_t)(page->end - page->bump));
        hey_small_page_own(heap, page, self);
      }
    }
    heap->current[c] = page;
    page->list = HEY_SMALL_LIST_CURRENT;
  }
  void *block = page->free;
  size_t size = hey_small_class_bytes(c);
  if (block) {
    page->free = hey_small_link(block);
  } else {
    if ((size_t)(page->end - page->bump) < size) return NULL;
    block = page->bump;
    page->bump += size;
  }
  page->used++;
  HEY_SMALL_UNPOISON(block, size);
  return block;
}

/* A local free that emptied the page or landed in a full one. */
__attribute__((noinline)) static void hey_small_give_local_slow(HeySmallPage *page) {
  HeySmallHeap *heap = atomic_load_explicit(&page->heap, memory_order_relaxed);
  unsigned int c = page->cls;
  if (page->list == HEY_SMALL_LIST_FULL) {
    hey_small_list_remove(&heap->full[c], page);
    atomic_store_explicit(&page->full, 0, memory_order_relaxed);
    hey_small_list_push(&heap->available[c], page, HEY_SMALL_LIST_AVAILABLE);
  }
  if (page->list != HEY_SMALL_LIST_CURRENT && hey_small_page_idle(page)) {
    hey_small_page_unlist(heap, page);
    hey_small_page_retire(page);
  }
}

__attribute__((noinline)) static void hey_small_give_remote(HeySmallPage *page, void *block) {
  /* The header stays valid while remote_inflight is up: the owner does not retire a page a free is touching. */
  atomic_fetch_add_explicit(&page->remote_inflight, 1, memory_order_seq_cst);
  HEY_SMALL_POISON(block, hey_small_class_bytes(page->cls));
  void *head = atomic_load_explicit(&page->thread_free, memory_order_relaxed);
  do {
    hey_small_set_link(block, head);
  } while (!atomic_compare_exchange_weak_explicit(&page->thread_free, &head, block, memory_order_seq_cst, memory_order_relaxed));
  if ((head == NULL || atomic_load_explicit(&page->full, memory_order_seq_cst)) &&
      !atomic_exchange_explicit(&page->queued, 1, memory_order_acq_rel)) {
    HeySmallHeap *heap = atomic_load_explicit(&page->heap, memory_order_acquire);
    if (heap && !atomic_load_explicit(&heap->releasing, memory_order_seq_cst)) {
      HeySmallPage *top = atomic_load_explicit(&heap->delayed, memory_order_relaxed);
      do {
        page->delayed_next = top;
      } while (!atomic_compare_exchange_weak_explicit(&heap->delayed, &top, page, memory_order_release, memory_order_relaxed));
      atomic_fetch_add_explicit(&heap->remote_frees_pending, 1, memory_order_relaxed);
    } else {
      atomic_store_explicit(&page->queued, 0, memory_order_release);
    }
  } else {
    HeySmallHeap *heap = atomic_load_explicit(&page->heap, memory_order_acquire);
    if (heap && !atomic_load_explicit(&heap->releasing, memory_order_relaxed)) {
      atomic_fetch_add_explicit(&heap->remote_frees_pending, 1, memory_order_relaxed);
    }
  }
  /* A page whose thread has ended has no owner to collect it: the free that leaves it empty retires it. The
   * check runs under the lock that guards abandoned pages, and the in-flight count drops inside it, so exactly
   * one free -- the last to leave -- can see the page empty and quiet. */
  if (atomic_load_explicit(&page->owner, memory_order_seq_cst) == 0) {
    pthread_mutex_lock(&hey_small_lock);
    if (atomic_load_explicit(&page->abandoned, memory_order_relaxed)) {
      hey_small_collect(page);
      int last = atomic_fetch_sub_explicit(&page->remote_inflight, 1, memory_order_acq_rel) == 1;
      if (last && page->used == 0 && atomic_load_explicit(&page->queued, memory_order_acquire) == 0) {
        hey_small_list_remove(&hey_small_abandoned[page->cls], page);
        hey_small_page_retire_locked(page);
      }
      pthread_mutex_unlock(&hey_small_lock);
      return;
    }
    pthread_mutex_unlock(&hey_small_lock);
  }
  atomic_fetch_sub_explicit(&page->remote_inflight, 1, memory_order_seq_cst);
  /* The owner may have ended between the owner check above and the drop just made: if this free was still in
   * flight when the ending thread looked, the page was abandoned rather than retired, perhaps already empty.
   * Look again; under the lock the abandonment is complete, so an empty abandoned page is retired here. The
   * header stays mapped for ever, and the abandoned flag is only trusted under the lock. */
  if (atomic_load_explicit(&page->owner, memory_order_seq_cst) == 0) {
    pthread_mutex_lock(&hey_small_lock);
    if (atomic_load_explicit(&page->abandoned, memory_order_relaxed)) {
      hey_small_collect(page);
      if (hey_small_page_idle(page)) {
        hey_small_list_remove(&hey_small_abandoned[page->cls], page);
        hey_small_page_retire_locked(page);
      }
    }
    pthread_mutex_unlock(&hey_small_lock);
  }
}

/* Give back a block from hey_small_take (or any malloc block, which is freed). `bytes` is what the caller
 * asked for; a page knows its own class, so a block whose layout changed class since (a record unshaped in
 * place) needs nothing from the caller. */
HEY_RT_INTERNAL void hey_small_give(void *block, size_t bytes) {
  (void)bytes;
  if (!block) return;
  HeySmallPage *page = hey_small_page_of(block);
  if (!page) { free(block); return; }
#ifdef HEY_SMALL_ASAN
  if (__asan_address_is_poisoned(block)) {
    fprintf(stderr, "hey: small block %p freed twice\n", block);
    abort();
  }
#endif
  HeyBoxPool *pool = hey_box_pool_current(0);
  uintptr_t self_id = (pool && pool->self_id) ? pool->self_id : (uintptr_t)pthread_self();
  if (atomic_load_explicit(&page->owner, memory_order_relaxed) == self_id) {
    HEY_SMALL_POISON(block, hey_small_class_bytes(page->cls));
    hey_small_set_link(block, page->free);
    page->free = block;
    HeySmallHeap *heap = atomic_load_explicit(&page->heap, memory_order_relaxed);
    if (--page->used == 0 || page->list == HEY_SMALL_LIST_FULL) hey_small_give_local_slow(page);
    if (heap && __builtin_expect(atomic_load_explicit(&heap->remote_frees_pending, memory_order_relaxed) >= HEY_SMALL_REMOTE_SWEEP_THRESHOLD, 0)) {
      hey_small_drain_remote(heap);
    }
    return;
  }
  hey_small_give_remote(page, block);
}

/* Whether BLOCK came from a small page (and so must not be passed to free or realloc). */
static int hey_small_owns(const void *block) { return hey_small_page_of(block) != NULL; }

/* Abandoned pages that became empty without a free noticing (a free that raced the abandonment) leave now. */
static void hey_small_sweep_abandoned_locked(void) {
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) {
    HeySmallPage *page = hey_small_abandoned[c];
    while (page) {
      HeySmallPage *next = page->next;
      hey_small_collect(page);
      if (hey_small_page_idle(page)) {
        hey_small_list_remove(&hey_small_abandoned[c], page);
        hey_small_page_retire_locked(page);
      }
      page = next;
    }
  }
}

/* The thread is ending (or the runtime shutting down). First no remote free may still be about to queue one of
 * this heap's pages: the full flags drop, every in-flight remote free is waited out, and the delayed stack is
 * emptied, so no page stays queued on a heap with no owner. Then, under the lock, each page drops its owner
 * and either leaves (empty) or is abandoned; a free arriving later finds owner 0 and settles it there. */
static void hey_small_heap_release(HeySmallHeap *heap) {
  if (!heap) return;
  uintptr_t self = (uintptr_t)pthread_self();
  atomic_store_explicit(&heap->releasing, 1, memory_order_seq_cst);
  for (int pass = 0; pass < 2; pass++) {
    for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) {
      HeySmallPage *lists[3] = {heap->current[c] == &hey_small_empty_page ? NULL : heap->current[c], heap->available[c], heap->full[c]};
      for (int l = 0; l < 3; l++) {
        for (HeySmallPage *page = lists[l]; page; page = l == 0 ? NULL : page->next) {
          if (pass == 0) atomic_store_explicit(&page->full, 0, memory_order_seq_cst);
          else while (atomic_load_explicit(&page->remote_inflight, memory_order_seq_cst)) sched_yield();
        }
      }
    }
  }
  hey_small_take_delayed(heap, self);
  atomic_store_explicit(&heap->remote_frees_pending, 0, memory_order_relaxed);
  pthread_mutex_lock(&hey_small_lock);
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) {
    HeySmallPage *lists[3] = {heap->current[c] == &hey_small_empty_page ? NULL : heap->current[c], heap->available[c], heap->full[c]};
    heap->current[c] = &hey_small_empty_page;
    heap->available[c] = heap->full[c] = NULL;
    for (int l = 0; l < 3; l++) {
      HeySmallPage *page = lists[l];
      while (page) {
        HeySmallPage *next = l == 0 ? NULL : page->next;
        page->list = HEY_SMALL_LIST_NONE;
        atomic_store_explicit(&page->heap, NULL, memory_order_release);
        atomic_store_explicit(&page->owner, 0, memory_order_seq_cst);
        hey_small_collect(page);
        if (hey_small_page_idle(page)) {
          hey_small_page_retire_locked(page);
        } else {
          hey_small_list_push(&hey_small_abandoned[c], page, HEY_SMALL_LIST_NONE);
          atomic_store_explicit(&page->abandoned, 1, memory_order_relaxed);
        }
        page = next;
      }
    }
  }
  hey_small_sweep_abandoned_locked();
  /* A thread ending gives back what waits to be returned, so nothing stays resident for threads that are gone. */
  if (hey_small_returning_count) hey_small_return_batch_locked();
  heap->next_free = hey_small_free_heaps;
  hey_small_free_heaps = heap;
  pthread_mutex_unlock(&hey_small_lock);
}

#if !defined(_WIN32)
typedef void (*HeyMiProcessInfoFn)(size_t *, size_t *, size_t *, size_t *, size_t *, size_t *, size_t *, size_t *);
typedef void (*HeyMiCollectFn)(bool);

static pthread_once_t hey_alloc_dlsym_once = PTHREAD_ONCE_INIT;
static HeyMiProcessInfoFn hey_mi_process_info_fn = NULL;
static HeyMiCollectFn hey_mi_collect_fn = NULL;

static void hey_alloc_dlsym_init(void) {
  hey_mi_process_info_fn = (HeyMiProcessInfoFn)dlsym(RTLD_DEFAULT, "mi_process_info");
  hey_mi_collect_fn = (HeyMiCollectFn)dlsym(RTLD_DEFAULT, "mi_collect");
}
#endif

HEY_RT_INTERNAL void hey_alloc_selflog_snapshot(HeyAllocSelflog *out) {
  if (!out) return;
  memset(out, 0, sizeof(*out));
  pthread_mutex_lock(&hey_small_lock);
  out->small_pages_mapped = atomic_load_explicit(&hey_small_pages_mapped, memory_order_relaxed);
  out->small_pool_pages = hey_small_pool_count + hey_small_returning_count;
  out->small_return_calls = hey_small_return_calls + atomic_load_explicit(&hey_arena_return_calls, memory_order_relaxed);
  pthread_mutex_unlock(&hey_small_lock);
#if !defined(_WIN32)
  pthread_once(&hey_alloc_dlsym_once, hey_alloc_dlsym_init);
  if (hey_mi_process_info_fn) {
    size_t committed = 0, peak_commit = 0;
    hey_mi_process_info_fn(NULL, NULL, NULL, NULL, NULL, &committed, &peak_commit, NULL);
    out->has_mimalloc = 1;
    out->mi_committed_bytes = committed;
    out->mi_reserved_bytes = peak_commit;
  }
#endif
}

HEY_RT_INTERNAL void hey_thread_idle_collect(void) {
  HeyBoxPool *pool = hey_box_pool_current(0);
  if (pool && pool != &hey_box_pool_ended) {
    while (pool->count > 64 && pool->head) {
      HeyValue *next = (HeyValue *)(void *)pool->head->as.array_value;
      hey_small_give(pool->head, sizeof(HeyValue));
      pool->head = next;
      pool->count--;
    }
    HeySmallHeap *heap = pool->small_heap;
    if (heap) {
      uintptr_t self = (uintptr_t)pthread_self();
      atomic_store_explicit(&heap->remote_frees_pending, 0, memory_order_relaxed);
      hey_small_take_delayed(heap, self);
      for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) {
        HeySmallPage *page = heap->full[c];
        while (page) {
          HeySmallPage *next = page->next;
          if (atomic_load_explicit(&page->thread_free, memory_order_acquire) != NULL) hey_small_collect(page);
          if (page->free || hey_small_page_idle(page)) {
            hey_small_list_remove(&heap->full[c], page);
            atomic_store_explicit(&page->full, 0, memory_order_seq_cst);
            if (atomic_load_explicit(&page->thread_free, memory_order_seq_cst) != NULL) hey_small_collect(page);
            if (hey_small_page_idle(page)) hey_small_page_retire(page);
            else hey_small_list_push(&heap->available[c], page, HEY_SMALL_LIST_AVAILABLE);
          }
          page = next;
        }
        page = heap->available[c];
        while (page) {
          HeySmallPage *next = page->next;
          if (atomic_load_explicit(&page->thread_free, memory_order_acquire) != NULL) hey_small_collect(page);
          if (hey_small_page_idle(page)) {
            hey_small_list_remove(&heap->available[c], page);
            hey_small_page_retire(page);
          }
          page = next;
        }
        HeySmallPage *cur = heap->current[c];
        if (cur != &hey_small_empty_page) {
          if (atomic_load_explicit(&cur->thread_free, memory_order_acquire) != NULL) hey_small_collect(cur);
          if (hey_small_page_idle(cur)) {
            hey_small_page_unlist(heap, cur);
            hey_small_page_retire(cur);
          }
        }
      }
      pthread_mutex_lock(&hey_small_lock);
      hey_small_sweep_abandoned_locked();
      if (hey_small_returning_count > 0) hey_small_return_batch_locked();
      pthread_mutex_unlock(&hey_small_lock);
    }
    if (!pool->arena.active) hey_tls_arena_drain(&pool->arena);
  }
#if !defined(_WIN32)
  pthread_once(&hey_alloc_dlsym_once, hey_alloc_dlsym_init);
  if (hey_mi_collect_fn) hey_mi_collect_fn(false);
#endif
}

/* A bare box_refs bump from a second thread: the unsynchronised write is the isolation violation this hook plants. */
HEY_RT_INTERNAL void hey_box_isolation_violation_touch(void) {
  HeyValue *box = hey_box_isolation_violation_box;
  if (!box) return;
  box->box_refs++;
}

/* The clone predicate, in ONE place, so the falsification hook has exactly one site to perturb */
HEY_RT_INTERNAL int hey_string_clone_is_bump(void) {
#ifdef HEY_RUNTIME_TEST_HOOKS
  if (hey_rc_string_force_copy) return 0;  /* falsification: always deep copy */
#else
  (void)hey_rc_string_force_copy;
#endif
  return 1;
}

/* Value-semantics falsification hook and the acyclicity invariant are declared in hey_rt_internal.h. */

HEY_RT_INTERNAL void hey_alloc_stats_add(_Atomic unsigned long long *field, unsigned long long amount) {
  /* Lock-free relaxed fetch-add: these counters never gate correctness, so only RMW atomicity is required */
  atomic_fetch_add_explicit(field, amount, memory_order_relaxed);
}

/* Shard ids are recycled at thread exit; the destructor returns the ID but NOT the counts, so no count is lost */
static void hey_alloc_shard_return(void *pointer) {
  HeyAllocShard *shard = (HeyAllocShard *)pointer;
  hey_alloc_shard_tls = NULL;
  if (!shard || shard == &hey_alloc_shard0) return;
  HeyAllocShard *extra = atomic_load_explicit(&hey_alloc_shards_extra, memory_order_acquire);
  if (!extra) return;
  size_t index = (size_t)(shard - extra) + 1u;
  pthread_mutex_lock(&hey_alloc_shard_mutex);
  if (hey_alloc_shard_free_count < HEY_ALLOC_SHARD_COUNT) {
    hey_alloc_shard_free[hey_alloc_shard_free_count++] = index;
  }
  pthread_mutex_unlock(&hey_alloc_shard_mutex);
}

static void hey_alloc_shard_key_init(void) {
  if (pthread_key_create(&hey_alloc_shard_key, hey_alloc_shard_return) == 0) __atomic_store_n(&hey_alloc_shard_key_ready, 1, __ATOMIC_RELEASE);
}

HEY_RT_INTERNAL HeyAllocShard *hey_alloc_shard_acquire(void) {
  pthread_once(&hey_alloc_shard_once, hey_alloc_shard_key_init);
  size_t index = 0;  /* shared fallback when the pool is exhausted */
  HeyAllocShard *extra = NULL;
  pthread_mutex_lock(&hey_alloc_shard_mutex);
  if (hey_alloc_shard_free_count > 0) index = hey_alloc_shard_free[--hey_alloc_shard_free_count];
  else if (hey_alloc_shard_next < HEY_ALLOC_SHARD_COUNT) index = hey_alloc_shard_next++;
  if (index > 0) {
    extra = atomic_load_explicit(&hey_alloc_shards_extra, memory_order_relaxed);
    if (!extra) {
      void *mem = NULL;
      size_t bytes = (HEY_ALLOC_SHARD_COUNT - 1u) * sizeof(HeyAllocShard);
      if (posix_memalign(&mem, HEY_ALLOC_SHARD_LINE, bytes) == 0 && mem) {
        memset(mem, 0, bytes);
        extra = (HeyAllocShard *)mem;
        atomic_store_explicit(&hey_alloc_shards_extra, extra, memory_order_release);
      } else {
        index = 0;
      }
    }
  }
  pthread_mutex_unlock(&hey_alloc_shard_mutex);
  HeyAllocShard *shard = (index > 0 && extra) ? &extra[index - 1u] : &hey_alloc_shard0;
  hey_alloc_shard_tls = shard;
  /* The shared fallback is bound too, so an exhausted pool does not send this thread back through the mutex on
   * every bump; the destructor ignores it. */
  if (__atomic_load_n(&hey_alloc_shard_key_ready, __ATOMIC_ACQUIRE)) pthread_setspecific(hey_alloc_shard_key, shard);
  return shard;
}

/* Bind this thread's shard up front so the first hot-loop bump does not pay the mutex; gated, since with stats off it would only burn shard ids */
HEY_RT_INTERNAL void hey_alloc_shard_bind_thread(void) {
  if (!hey_alloc_stats_enabled) return;
  (void)hey_alloc_shard_local();
}


HEY_RT_INTERNAL char *hey_strdup(const char *value) {
  if (!value) value = "";
  size_t len = strlen(value);
  char *copy = (char *)malloc(len + 1);
  if (!copy) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  memcpy(copy, value, len + 1);
  hey_alloc_note_strdup(len + 1);
  return copy;
}

HEY_RT_INTERNAL void *hey_xmalloc(size_t size) {
  void *ptr = malloc(size);
  if (!ptr) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  hey_alloc_note_xmalloc(size);
  return ptr;
}

/* A realloc is counted as an xmalloc call on purpose: xmalloc_calls is the before/after evidence for representation changes */
HEY_RT_INTERNAL void *hey_xrealloc(void *ptr, size_t size) {
  void *grown = realloc(ptr, size);
  if (!grown) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  hey_alloc_note_xmalloc(size);
  return grown;
}

HEY_RT_INTERNAL int hey_hex_nibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + c - 'a';
  if (c >= 'A' && c <= 'F') return 10 + c - 'A';
  return -1;
}

HEY_RT_INTERNAL char *hey_bytes_to_hex(const unsigned char *data, size_t length) {
  static const char digits[] = "0123456789abcdef";
  char *out = (char *)hey_xmalloc(length * 2 + 1);
  for (size_t i = 0; i < length; i++) {
    out[i * 2] = digits[(data[i] >> 4) & 0x0f];
    out[i * 2 + 1] = digits[data[i] & 0x0f];
  }
  out[length * 2] = '\0';
  return out;
}

HEY_RT_INTERNAL int hey_bytes_are_utf8(const unsigned char *data, size_t length) {
  size_t i = 0;
#if defined(__aarch64__)
  while (i + 16 <= length) {
    uint8x16_t v = vld1q_u8(data + i);
    if (vmaxvq_u8(v) >= 0x80u) break;
    i += 16;
  }
#elif defined(__x86_64__)
  while (i + 16 <= length) {
    __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(data + i));
    if (_mm_movemask_epi8(v) != 0) break;
    i += 16;
  }
#endif
  while (i < length) {
    unsigned char c = data[i];
    if (c <= 0x7f) {
      i++;
#if defined(__aarch64__)
      while (i + 16 <= length) {
        uint8x16_t v = vld1q_u8(data + i);
        if (vmaxvq_u8(v) >= 0x80u) break;
        i += 16;
      }
#elif defined(__x86_64__)
      while (i + 16 <= length) {
        __m128i v = _mm_loadu_si128((const __m128i *)(const void *)(data + i));
        if (_mm_movemask_epi8(v) != 0) break;
        i += 16;
      }
#endif
      continue;
    }
    size_t need = 0;
    unsigned int codepoint = 0;
    if ((c & 0xe0) == 0xc0) { need = 1; codepoint = c & 0x1f; if (codepoint == 0) return 0; }
    else if ((c & 0xf0) == 0xe0) { need = 2; codepoint = c & 0x0f; }
    else if ((c & 0xf8) == 0xf0) { need = 3; codepoint = c & 0x07; }
    else return 0;
    if (i + need >= length) return 0;
    for (size_t j = 1; j <= need; j++) {
      unsigned char cc = data[i + j];
      if ((cc & 0xc0) != 0x80) return 0;
      codepoint = (codepoint << 6) | (cc & 0x3f);
    }
    if (need == 2 && codepoint < 0x800) return 0;
    if (need == 3 && codepoint < 0x10000) return 0;
    if (codepoint > 0x10ffff) return 0;
    if (codepoint >= 0xd800 && codepoint <= 0xdfff) return 0;
    i += need + 1;
  }
  return 1;
}

HEY_RT_INTERNAL unsigned long long hey_now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ((unsigned long long)ts.tv_sec * 1000000000ULL) + (unsigned long long)ts.tv_nsec;
}

/* Result record constructors live in hey_rt_containers.c (rt_containers). */

/* Result.error_with delegates to result_record_value in stdlib/Result.hey.
 * Code and message are ordinary values; neither is a C-string constraint. */

/* Under AddressSanitizer a pooled slab is poisoned and only carved bytes are unpoisoned, so any read or write
 * of region memory after its region returned it is reported. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define HEY_REGION_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define HEY_REGION_ASAN 1
#endif
#ifdef HEY_REGION_ASAN
#include <sanitizer/asan_interface.h>
#define HEY_REGION_POISON(at, bytes) ASAN_POISON_MEMORY_REGION((at), (bytes))
#define HEY_REGION_UNPOISON(at, bytes) ASAN_UNPOISON_MEMORY_REGION((at), (bytes))
#else
#define HEY_REGION_POISON(at, bytes) ((void)(at), (void)(bytes))
#define HEY_REGION_UNPOISON(at, bytes) ((void)(at), (void)(bytes))
#endif

/* Two-level bitmap over 2 MiB granules in a 48-bit address space (4096 top slots -> 32768-granule leaf bitmaps).
 * Any box cell carved inside a Zero-RC arena is recognized in O(1) without touching box_refs or walking slabs. */
#define HEY_ARENA_MAP_SLOTS ((size_t)1 << 12)
static _Atomic(_Atomic(atomic_uchar *) *) hey_arena_map = NULL;
static _Thread_local HeyTlsArena hey_tls_arena_fallback;
static atomic_ullong hey_region_stat_opened;
static atomic_ullong hey_region_stat_outlived;
static atomic_ullong hey_region_stat_objects;

static int hey_arena_map_mark(const void *base, size_t bytes, int on) {
  _Atomic(atomic_uchar *) *table = atomic_load_explicit(&hey_arena_map, memory_order_acquire);
  if (!table) {
    if (!on) return 1;
    _Atomic(atomic_uchar *) *fresh_table = (_Atomic(atomic_uchar *) *)calloc(HEY_ARENA_MAP_SLOTS, sizeof(_Atomic(atomic_uchar *)));
    if (!fresh_table) return 0;
    _Atomic(atomic_uchar *) *expected_table = NULL;
    if (atomic_compare_exchange_strong_explicit(&hey_arena_map, &expected_table, fresh_table, memory_order_acq_rel, memory_order_acquire)) table = fresh_table;
    else { free(fresh_table); table = expected_table; }
  }
  uintptr_t addr = (uintptr_t)base;
  size_t count = bytes >> HEY_REGION_CHUNK_SHIFT;
  for (size_t i = 0; i < count; i++, addr += HEY_REGION_CHUNK_BYTES) {
    if (addr >> 48) return 0;
    _Atomic(atomic_uchar *) *slot = &table[addr >> 36];
    atomic_uchar *bits = atomic_load_explicit(slot, memory_order_acquire);
    if (!bits) {
      atomic_uchar *fresh = (atomic_uchar *)calloc((size_t)1 << 12, 1);
      if (!fresh) return 0;
      atomic_uchar *expected = NULL;
      if (atomic_compare_exchange_strong_explicit(slot, &expected, fresh, memory_order_acq_rel, memory_order_acquire)) bits = fresh;
      else { free(fresh); bits = expected; }
    }
    uintptr_t granule = (addr >> HEY_REGION_CHUNK_SHIFT) & 0x7fffu;
    unsigned char mask = (unsigned char)(1u << (granule & 7u));
    if (on) atomic_fetch_or_explicit(&bits[granule >> 3], mask, memory_order_release);
    else atomic_fetch_and_explicit(&bits[granule >> 3], (unsigned char)~mask, memory_order_release);
  }
  return 1;
}

HEY_RT_INTERNAL int hey_region_owns_box_cell(const void *box) {
  if (!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED) || !box) return 0;
  _Atomic(atomic_uchar *) *table = atomic_load_explicit(&hey_arena_map, memory_order_acquire);
  if (!table) return 0;
  uintptr_t addr = (uintptr_t)box;
  if (addr >> 48) return 0;
  const atomic_uchar *bits = atomic_load_explicit(&table[addr >> 36], memory_order_acquire);
  if (!bits) return 0;
  uintptr_t granule = (addr >> HEY_REGION_CHUNK_SHIFT) & 0x7fffu;
  return ((atomic_load_explicit(&bits[granule >> 3], memory_order_relaxed) >> (granule & 7u)) & 1u) != 0;
}

__attribute__((noinline)) static HeyTlsArena *hey_tls_arena_fallback_ptr(void) {
  return &hey_tls_arena_fallback;
}

static inline HeyTlsArena *hey_tls_arena_get(int create) {
  HeyBoxPool *pool = hey_box_pool_current(create);
  if (__builtin_expect(pool != NULL && pool != &hey_box_pool_ended, 1)) return &pool->arena;
  return create || __atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED) ? hey_tls_arena_fallback_ptr() : NULL;
}

static inline HeyRegion *hey_region_current(void) {
  if (!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED)) return NULL;
  HeyTlsArena *arena = hey_tls_arena_get(0);
  return arena ? arena->active : NULL;
}

HEY_RT_INTERNAL void *hey_region_current_ptr(void) {
  return hey_region_current();
}

HEY_RT_INTERNAL void *hey_region_current_opaque(void) {
  return hey_region_current();
}

static HeyArenaSlab *hey_arena_slab_map(HeyTlsArena *arena, size_t size) {
  if (arena && size == HEY_REGION_CHUNK_BYTES && arena->pool_head) {
    HeyArenaSlab *pooled = arena->pool_head;
    HEY_REGION_UNPOISON(pooled, HEY_REGION_CHUNK_HEADER);
    arena->pool_head = pooled->next;
    arena->pool_count--;
    pooled->next = NULL;
    return pooled;
  }
  size_t span = size + HEY_REGION_CHUNK_BYTES;
  unsigned char *raw = (unsigned char *)mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (raw == MAP_FAILED) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  uintptr_t start = ((uintptr_t)raw + HEY_REGION_CHUNK_BYTES - 1) & ~(uintptr_t)(HEY_REGION_CHUNK_BYTES - 1);
  size_t before = (size_t)(start - (uintptr_t)raw);
  size_t after = span - before - size;
  if (before) munmap(raw, before);
  if (after) munmap((unsigned char *)start + size, after);
  if (!hey_arena_map_mark((void *)start, size, 1)) {
    munmap((void *)start, size);
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  HEY_REGION_POISON((unsigned char *)start + HEY_REGION_CHUNK_HEADER, size - HEY_REGION_CHUNK_HEADER);
  return (HeyArenaSlab *)start;
}

static void hey_arena_slab_init_owned(HeyArenaSlab *slab, HeyTlsArena *arena, size_t size, size_t watermark) {
  __atomic_store_n(&slab->owner_id, (uintptr_t)arena, __ATOMIC_RELAXED);
  slab->next = NULL;
  slab->size = size;
  slab->used = HEY_REGION_CHUNK_HEADER;
  slab->tail_high = HEY_REGION_CHUNK_HEADER;
  slab->zero_rc_watermark = watermark;
  slab->local_live = 0;
  atomic_init(&slab->pin_state, HEY_SLAB_OWNED_BIAS);
  slab->open_scopes = 0;
  slab->has_outlived = 0;
}

__attribute__((noinline)) static void hey_arena_slab_trim_tail(HeyArenaSlab *slab) {
  size_t keep = HEY_REGION_TAIL_KEEP_BYTES;
  if (!slab || slab->size <= keep || slab->tail_high <= keep) return;
  size_t page = HEY_SMALL_PAGE_BYTES;
  size_t end = (slab->tail_high + page - 1u) & ~(page - 1u);
  if (end > slab->size) end = slab->size;
  if (end > keep) {
    unsigned char *base = (unsigned char *)slab + keep;
    size_t len = end - keep;
#if defined(__APPLE__)
    (void)mmap(base, len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
    HEY_REGION_POISON(base, len);
    atomic_fetch_add_explicit(&hey_arena_return_calls, 1, memory_order_relaxed);
#elif !defined(_WIN32)
    (void)madvise(base, len, MADV_DONTNEED);
    HEY_REGION_POISON(base, len);
    atomic_fetch_add_explicit(&hey_arena_return_calls, 1, memory_order_relaxed);
#else
    HEY_REGION_POISON(base, len);
#endif
  }
  slab->tail_high = keep;
}

static void hey_arena_slab_release_mapped(HeyArenaSlab *slab) {
  hey_arena_map_mark(slab, slab->size, 0);
  munmap(slab, slab->size);
  atomic_fetch_add_explicit(&hey_arena_return_calls, 1, memory_order_relaxed);
}

static void hey_arena_slab_recycle(HeyTlsArena *arena, HeyArenaSlab *slab) {
  if (arena && slab->size == HEY_REGION_CHUNK_BYTES && arena->pool_count < HEY_REGION_POOL_CHUNKS) {
    if (slab->used > HEY_REGION_CHUNK_HEADER) {
      HEY_REGION_POISON((unsigned char *)slab + HEY_REGION_CHUNK_HEADER, slab->used - HEY_REGION_CHUNK_HEADER);
    }
    __atomic_store_n(&slab->owner_id, 0, __ATOMIC_RELAXED);
    slab->next = arena->pool_head;
    arena->pool_head = slab;
    arena->pool_count++;
    return;
  }
  hey_arena_slab_release_mapped(slab);
}

static inline size_t hey_arena_slab_live_count(HeyArenaSlab *slab) {
  uint64_t st = atomic_load_explicit(&slab->pin_state, memory_order_acquire);
  uint64_t rem = HEY_SLAB_OWNED_BIAS - st;
  return slab->local_live > rem ? slab->local_live - (size_t)rem : 0;
}

static void hey_arena_slab_detach(HeyArenaSlab *slab) {
  __atomic_store_n(&slab->owner_id, 0, __ATOMIC_RELEASE);
  uint64_t delta = HEY_SLAB_OWNED_BIAS - (uint64_t)slab->local_live;
  if (atomic_fetch_sub_explicit(&slab->pin_state, delta, memory_order_acq_rel) == delta) {
    hey_arena_slab_release_mapped(slab);
  }
}

__attribute__((noinline)) static void *hey_region_carve_slow(HeyTlsArena *arena, size_t aligned, int track_live) {
  HeyRegion *region = arena->active;
  if (!region) return NULL;
  if (aligned + HEY_REGION_CHUNK_HEADER > HEY_REGION_CHUNK_BYTES) {
    size_t size = (aligned + HEY_REGION_CHUNK_HEADER + HEY_REGION_CHUNK_BYTES - 1) & ~(HEY_REGION_CHUNK_BYTES - 1);
    HeyArenaSlab *own = hey_arena_slab_map(arena, size);
    hey_arena_slab_init_owned(own, arena, size, arena->zero_rc_depth > 0 ? HEY_REGION_CHUNK_HEADER : SIZE_MAX);
    own->used = HEY_REGION_CHUNK_HEADER + aligned;
    own->next = region->oversize;
    region->oversize = own;
    if (track_live && arena->zero_rc_depth == 0) own->local_live = 1;
    void *at = (unsigned char *)own + HEY_REGION_CHUNK_HEADER;
    HEY_REGION_UNPOISON(at, aligned);
    if (__builtin_expect(hey_region_stats_enabled, 0) && track_live) {
      atomic_fetch_add_explicit(&hey_region_stat_objects, 1, memory_order_relaxed);
    }
    return at;
  }
  HeyArenaSlab *fresh = hey_arena_slab_map(arena, HEY_REGION_CHUNK_BYTES);
  hey_arena_slab_init_owned(fresh, arena, HEY_REGION_CHUNK_BYTES,
                            arena->zero_rc_depth > 0 ? HEY_REGION_CHUNK_HEADER : SIZE_MAX);
  fresh->next = arena->head_slab;
  arena->head_slab = fresh;
  void *at = (unsigned char *)fresh + HEY_REGION_CHUNK_HEADER;
  fresh->used = HEY_REGION_CHUNK_HEADER + aligned;
  if (track_live && arena->zero_rc_depth == 0) fresh->local_live = 1;
  HEY_REGION_UNPOISON(at, aligned);
  if (__builtin_expect(hey_region_stats_enabled, 0) && track_live) {
    atomic_fetch_add_explicit(&hey_region_stat_objects, 1, memory_order_relaxed);
  }
  return at;
}

HEY_RT_INTERNAL void *hey_region_carve_object(size_t bytes) {
  if (!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED)) return NULL;
  HeyTlsArena *arena = hey_tls_arena_get(0);
  if (!arena || !arena->active) return NULL;
  size_t aligned = (bytes + 15u) & ~(size_t)15u;
  HeyArenaSlab *slab = arena->head_slab;
  if (__builtin_expect(slab != NULL && slab->size - slab->used >= aligned, 1)) {
    void *at = (unsigned char *)slab + slab->used;
    slab->used += aligned;
    if (arena->zero_rc_depth == 0) {
      slab->local_live++;
      if (arena->active->saved_slab == slab) arena->active->frame_live++;
    }
    HEY_REGION_UNPOISON(at, aligned);
    if (__builtin_expect(hey_region_stats_enabled, 0)) {
      atomic_fetch_add_explicit(&hey_region_stat_objects, 1, memory_order_relaxed);
    }
    return at;
  }
  return hey_region_carve_slow(arena, aligned, 1);
}

/* Carve an untracked auxiliary backing buffer (entries, hash index, array storage) for OWNER_HDR when OWNER_HDR
 * belongs to the currently active arena. In RC-tracked scopes, carves from OWNER_HDR's own 2 MiB slab so if
 * OWNER_HDR outlives hey_region_pop its auxiliary buffer stays mapped with it; in Zero-RC scopes, carves from
 * head_slab (and overflows seamlessly). Returns NULL when heap fallback should be used. */
HEY_RT_INTERNAL void *hey_region_carve_aux_for(const void *owner_hdr, size_t bytes) {
  if (!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED) || !owner_hdr) return NULL;
  HeyTlsArena *arena = hey_tls_arena_get(0);
  if (!arena || !arena->active) return NULL;
  if (!hey_region_owns_box_cell(owner_hdr)) return NULL;
  size_t aligned = (bytes + 15u) & ~(size_t)15u;
  if (arena->zero_rc_depth > 0) {
    HeyArenaSlab *slab = arena->head_slab;
    if (__builtin_expect(slab != NULL && slab->size - slab->used >= aligned, 1)) {
      void *at = (unsigned char *)slab + slab->used;
      slab->used += aligned;
      HEY_REGION_UNPOISON(at, aligned);
      return at;
    }
    return hey_region_carve_slow(arena, aligned, 0);
  }
  if (aligned > 1024u) return NULL;
  HeyArenaSlab *owner_slab = (HeyArenaSlab *)((uintptr_t)owner_hdr & ~(uintptr_t)(HEY_REGION_CHUNK_BYTES - 1));
  if (__atomic_load_n(&owner_slab->owner_id, __ATOMIC_RELAXED) != (uintptr_t)arena) return NULL;
  if (owner_slab->size - owner_slab->used < aligned) return NULL;
  void *at = (unsigned char *)owner_slab + owner_slab->used;
  owner_slab->used += aligned;
  HEY_REGION_UNPOISON(at, aligned);
  return at;
}

static inline void hey_hot_tls_sync_zrc(HeyTlsArena *arena) {
  hey_hot_tls.zero_rc_arena = (arena && arena->zero_rc_depth > 0 && arena->active) ? (void *)arena : NULL;
}

/* Carve a 32-byte HeyValue box cell directly from the active Zero-RC arena slab; NULL when not in Zero-RC mode. */
HEY_RT_INTERNAL void *hey_region_carve_zero_rc_box(void) {
  if (__builtin_expect(!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED), 1)) return NULL;
  HeyTlsArena *arena = (HeyTlsArena *)hey_hot_tls.zero_rc_arena;
  if (__builtin_expect(!arena, 1)) return NULL;
  size_t aligned = (sizeof(HeyValue) + 15u) & ~(size_t)15u;
  HeyArenaSlab *slab = arena->head_slab;
  if (__builtin_expect(slab != NULL && slab->size - slab->used >= aligned, 1)) {
    void *at = (unsigned char *)slab + slab->used;
    slab->used += aligned;
    HEY_REGION_UNPOISON(at, aligned);
    return at;
  }
  return hey_region_carve_slow(arena, aligned, 0);
}

/* Single-bump Zero-RC carve for a fused object+box pair; also outputs the slab pointer for O(1) child-box checks. */
HEY_RT_INTERNAL void *hey_region_carve_arena_zrc(void *arena_ptr, size_t aligned_bytes, void **out_slab, size_t *out_slab_size) {
  HeyTlsArena *arena = (HeyTlsArena *)arena_ptr;
  if (__builtin_expect(!arena, 0)) return NULL;
  HeyArenaSlab *slab = arena->head_slab;
  if (__builtin_expect(slab != NULL && slab->size - slab->used >= aligned_bytes, 1)) {
    void *at = (unsigned char *)slab + slab->used;
    slab->used += aligned_bytes;
    HEY_REGION_UNPOISON(at, aligned_bytes);
    if (out_slab) *out_slab = slab;
    if (out_slab_size) *out_slab_size = slab->size;
    if (__builtin_expect(hey_region_stats_enabled, 0)) {
      atomic_fetch_add_explicit(&hey_region_stat_objects, 1, memory_order_relaxed);
    }
    return at;
  }
  void *at = hey_region_carve_slow(arena, aligned_bytes, 1);
  if (out_slab) *out_slab = arena->head_slab;
  if (out_slab_size) *out_slab_size = arena->head_slab ? arena->head_slab->size : 0u;
  return at;
}

HEY_RT_INTERNAL void *hey_region_carve_zero_rc_bytes(size_t aligned_bytes, void **out_slab, size_t *out_slab_size) {
  return hey_region_carve_arena_zrc(hey_hot_tls.zero_rc_arena, aligned_bytes, out_slab, out_slab_size);
}

HEY_RT_INTERNAL void hey_region_object_died(const void *object) {
  HeyArenaSlab *slab = (HeyArenaSlab *)((uintptr_t)object & ~(uintptr_t)(HEY_REGION_CHUNK_BYTES - 1));
  uintptr_t owner = __atomic_load_n(&slab->owner_id, __ATOMIC_ACQUIRE);
  if (__builtin_expect(owner != 0, 1)) {
    HeyTlsArena *arena = hey_tls_arena_get(0);
    if (__builtin_expect((uintptr_t)arena == owner, 1)) {
      size_t off = (size_t)((const unsigned char *)object - (const unsigned char *)slab);
      if (off >= slab->zero_rc_watermark) return;
      slab->local_live--;
      for (HeyRegion *r = arena->active; r; r = r->previous) {
        if (r->saved_slab == slab && off >= r->saved_used) {
          if (r->frame_live > 0) r->frame_live--;
          break;
        }
      }
      return;
    }
  }
  if (atomic_fetch_sub_explicit(&slab->pin_state, 1, memory_order_acq_rel) == 1) {
    hey_arena_slab_release_mapped(slab);
  }
}

static void *hey_region_push_impl(int count_stats) {
  if (!hey_tls_arena_drain_hook) {
    hey_tls_arena_drain_hook = hey_tls_arena_drain;
    hey_rt_register_shutdown_hook(hey_arena_shutdown, 95);
  }
  if (!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED)) {
    __atomic_store_n(&hey_regions_ever_opened, 1, __ATOMIC_RELAXED);
  }
  HeyTlsArena *arena = hey_tls_arena_get(1);
  HeyArenaSlab *slab = arena->head_slab;
  if (__builtin_expect(slab == NULL, 0)) {
    slab = hey_arena_slab_map(arena, HEY_REGION_CHUNK_BYTES);
    hey_arena_slab_init_owned(slab, arena, HEY_REGION_CHUNK_BYTES, SIZE_MAX);
    arena->head_slab = slab;
  }
  HeyRegion *frame = arena->free_frames;
  if (__builtin_expect(frame != NULL, 1)) {
    arena->free_frames = frame->previous;
    arena->free_frame_count--;
  } else {
    frame = (HeyRegion *)malloc(sizeof(HeyRegion));
    if (!frame) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  }
  arena->frame_depth++;
  frame->previous = arena->active;
  frame->arena = arena;
  frame->saved_slab = slab;
  frame->oversize = NULL;
  frame->saved_used = slab->used;
  frame->frame_live = 0;
  frame->saved_pin_state = atomic_load_explicit(&slab->pin_state, memory_order_relaxed);
  frame->saved_watermark = slab->zero_rc_watermark;
  frame->zero_rc = 0;
  slab->open_scopes++;
  arena->active = frame;
  if (count_stats && __builtin_expect(hey_region_stats_enabled, 0)) {
    atomic_fetch_add_explicit(&hey_region_stat_opened, 1, memory_order_relaxed);
  }
  return frame;
}

static void hey_region_pop_impl(void *opaque, int count_stats) {
  HeyRegion *frame = (HeyRegion *)opaque;
  if (!frame) return;
  HeyTlsArena *arena = hey_tls_arena_get(0);
  if (!arena || arena->active != frame) return;
  arena->active = frame->previous;
  if (frame->zero_rc) arena->zero_rc_depth--;
  hey_hot_tls_sync_zrc(arena);

  int outlived_any = 0;
  HeyArenaSlab *ov = frame->oversize;
  while (ov) {
    HeyArenaSlab *next_ov = ov->next;
    ov->next = NULL;
    if (hey_arena_slab_live_count(ov) == 0) {
      hey_arena_slab_release_mapped(ov);
    } else {
      outlived_any = 1;
      hey_arena_slab_detach(ov);
    }
    ov = next_ov;
  }

  while (arena->head_slab && arena->head_slab != frame->saved_slab) {
    HeyArenaSlab *top = arena->head_slab;
    arena->head_slab = top->next;
    top->next = NULL;
    if (hey_arena_slab_live_count(top) == 0 && !top->has_outlived) {
      hey_arena_slab_recycle(arena, top);
    } else {
      outlived_any = 1;
      hey_arena_slab_detach(top);
    }
  }

  HeyArenaSlab *saved = frame->saved_slab;
  if (saved) {
    if (saved->open_scopes > 0) saved->open_scopes--;
    saved->zero_rc_watermark = frame->saved_watermark;
    uint64_t pin_now = atomic_load_explicit(&saved->pin_state, memory_order_acquire);
    uint64_t rem_now = HEY_SLAB_OWNED_BIAS - pin_now;
    size_t cur_live = saved->local_live > rem_now ? saved->local_live - (size_t)rem_now : 0;
    int no_frame_survivors = (frame->frame_live == 0) && (pin_now == frame->saved_pin_state || cur_live == 0);
    if (__builtin_expect(no_frame_survivors && !saved->has_outlived, 1)) {
      if (saved->used > saved->tail_high) saved->tail_high = saved->used;
      if (saved->used > frame->saved_used) {
        HEY_REGION_POISON((unsigned char *)saved + frame->saved_used, saved->used - frame->saved_used);
      }
      saved->used = frame->saved_used;
      if (saved->open_scopes == 0 && cur_live == 0 &&
          __builtin_expect(saved->tail_high > HEY_REGION_TAIL_KEEP_BYTES, 0)) {
        hey_arena_slab_trim_tail(saved);
      }
    } else {
      if (!no_frame_survivors) {
        outlived_any = 1;
        if (frame->frame_live > 0) {
          for (HeyRegion *r = frame->previous; r; r = r->previous) {
            if (r->saved_slab == saved) {
              r->frame_live += frame->frame_live;
              break;
            }
          }
        }
      }
      if (saved->open_scopes == 0) {
        if (cur_live == 0) {
          if (saved->used > saved->tail_high) saved->tail_high = saved->used;
          if (saved->used > HEY_REGION_CHUNK_HEADER) {
            HEY_REGION_POISON((unsigned char *)saved + HEY_REGION_CHUNK_HEADER, saved->used - HEY_REGION_CHUNK_HEADER);
          }
          saved->used = HEY_REGION_CHUNK_HEADER;
          saved->local_live = 0;
          atomic_store_explicit(&saved->pin_state, HEY_SLAB_OWNED_BIAS, memory_order_relaxed);
          saved->has_outlived = 0;
          if (__builtin_expect(saved->tail_high > HEY_REGION_TAIL_KEEP_BYTES, 0)) {
            hey_arena_slab_trim_tail(saved);
          }
        } else {
          arena->head_slab = saved->next;
          saved->next = NULL;
          hey_arena_slab_detach(saved);
        }
      } else {
        saved->has_outlived = 1;
      }
    }
  }

  if (outlived_any && count_stats) {
    atomic_fetch_add_explicit(&hey_region_stat_outlived, 1, memory_order_relaxed);
  }
  if (arena->frame_depth > 0) arena->frame_depth--;
  if (__builtin_expect(arena->free_frame_count < HEY_REGION_FREE_FRAME_CAP, 1)) {
    frame->previous = arena->free_frames;
    arena->free_frames = frame;
    arena->free_frame_count++;
  } else {
    free(frame);
  }
}

void *hey_region_push(void) {
  return hey_region_push_impl(1);
}

void hey_region_pop(void *opaque) {
  hey_region_pop_impl(opaque, 1);
}

__attribute__((noinline)) HEY_RT_INTERNAL void *hey_region_push_turn(void) {
  return hey_region_push_impl(0);
}

__attribute__((noinline)) HEY_RT_INTERNAL void hey_region_pop_turn(void *opaque) {
  hey_region_pop_impl(opaque, 0);
}

void hey_region_mark_zero_rc(void *opaque) {
  HeyRegion *frame = (HeyRegion *)opaque;
  if (!frame || frame->zero_rc) return;
  HeyTlsArena *arena = hey_tls_arena_get(0);
  if (!arena || arena->active != frame) return;
  frame->zero_rc = 1;
  arena->zero_rc_depth++;
  if (!__atomic_load_n(&hey_zero_rc_ever_opened, __ATOMIC_RELAXED)) {
    __atomic_store_n(&hey_zero_rc_ever_opened, 1, __ATOMIC_RELAXED);
  }
  hey_hot_tls_sync_zrc(arena);
  if (arena->head_slab && arena->head_slab->zero_rc_watermark == SIZE_MAX) {
    arena->head_slab->zero_rc_watermark = frame->saved_used;
  }
}

void *hey_region_token_arena(void *opaque) {
  HeyRegion *frame = (HeyRegion *)opaque;
  return frame ? (void *)frame->arena : NULL;
}

__attribute__((noinline)) static void hey_region_reset_mark_slow(HeyTlsArena *arena, HeyRegion *frame) {
  HeyArenaSlab *ov = frame->oversize;
  frame->oversize = NULL;
  while (ov) {
    HeyArenaSlab *next_ov = ov->next;
    ov->next = NULL;
    if (hey_arena_slab_live_count(ov) == 0) hey_arena_slab_release_mapped(ov);
    else hey_arena_slab_detach(ov);
    ov = next_ov;
  }
  while (arena->head_slab && arena->head_slab != frame->saved_slab) {
    HeyArenaSlab *top = arena->head_slab;
    arena->head_slab = top->next;
    top->next = NULL;
    if (hey_arena_slab_live_count(top) == 0 && !top->has_outlived) hey_arena_slab_recycle(arena, top);
    else hey_arena_slab_detach(top);
  }
  HeyArenaSlab *saved = frame->saved_slab;
  if (saved) {
    uint64_t pin_now = atomic_load_explicit(&saved->pin_state, memory_order_acquire);
    uint64_t rem_now = HEY_SLAB_OWNED_BIAS - pin_now;
    size_t cur_live = saved->local_live > rem_now ? saved->local_live - (size_t)rem_now : 0;
    int no_frame_survivors = (frame->frame_live == 0) && (pin_now == frame->saved_pin_state || cur_live == 0);
    if (no_frame_survivors && !saved->has_outlived) {
      if (saved->used > frame->saved_used) {
        if (saved->used > saved->tail_high) saved->tail_high = saved->used;
        HEY_REGION_POISON((unsigned char *)saved + frame->saved_used, saved->used - frame->saved_used);
        saved->used = frame->saved_used;
      }
    } else {
      /* Survivors exist in saved_slab: advance saved_used to keep them live and reset from here. */
      frame->saved_used = saved->used;
      frame->saved_pin_state = pin_now;
      frame->frame_live = 0;
    }
  }
}

void hey_region_reset_mark(void *opaque) {
  HeyRegion *frame = (HeyRegion *)opaque;
  if (__builtin_expect(!frame, 0)) return;
  HeyTlsArena *arena = frame->arena;
  if (__builtin_expect(!arena || arena->active != frame, 0)) return;
  HeyArenaSlab *saved = frame->saved_slab;
  if (__builtin_expect(frame->oversize == NULL &&
                       arena->head_slab == saved &&
                       saved != NULL &&
                       frame->frame_live == 0 &&
                       !saved->has_outlived &&
                       atomic_load_explicit(&saved->pin_state, memory_order_relaxed) == frame->saved_pin_state, 1)) {
    if (saved->used > frame->saved_used) {
      if (saved->used > saved->tail_high) saved->tail_high = saved->used;
      HEY_REGION_POISON((unsigned char *)saved + frame->saved_used, saved->used - frame->saved_used);
      saved->used = frame->saved_used;
    }
    return;
  }
  hey_region_reset_mark_slow(arena, frame);
}

__attribute__((noinline)) HEY_RT_INTERNAL void hey_region_unwind_to(void *saved) {
  HeyTlsArena *arena = hey_tls_arena_get(0);
  if (!arena) return;
  while (arena->active && arena->active != (HeyRegion *)saved) {
    hey_region_pop_impl(arena->active, 0);
  }
}

HEY_RT_INTERNAL HeyRegionSuspend hey_region_suspend_begin(void) {
  HeyRegionSuspend s = {NULL, 0};
  if (!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED)) return s;
  HeyTlsArena *arena = hey_tls_arena_get(0);
  if (!arena || !arena->active) return s;
  s.active = arena->active;
  s.zero_rc_depth = arena->zero_rc_depth;
  arena->active = NULL;
  arena->zero_rc_depth = 0;
  hey_hot_tls_sync_zrc(arena);
  return s;
}

HEY_RT_INTERNAL void hey_region_suspend_end(HeyRegionSuspend saved) {
  if (!saved.active) return;
  HeyTlsArena *arena = hey_tls_arena_get(0);
  if (!arena) return;
  arena->active = (HeyRegion *)saved.active;
  arena->zero_rc_depth = saved.zero_rc_depth;
  hey_hot_tls_sync_zrc(arena);
}

typedef struct HeyParkedArena {
  HeyRegion *active;
  HeyArenaSlab *head_slab;
  uint32_t frame_depth;
  uint32_t zero_rc_depth;
} HeyParkedArena;

static void hey_arena_rebind_owner(HeyTlsArena *arena) {
  for (HeyArenaSlab *s = arena->head_slab; s; s = s->next) {
    __atomic_store_n(&s->owner_id, (uintptr_t)arena, __ATOMIC_RELEASE);
  }
  for (HeyRegion *r = arena->active; r; r = r->previous) {
    for (HeyArenaSlab *ov = r->oversize; ov; ov = ov->next) {
      __atomic_store_n(&ov->owner_id, (uintptr_t)arena, __ATOMIC_RELEASE);
    }
  }
}

HEY_RT_INTERNAL void hey_region_fiber_clean(void) {
  if (!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED)) return;
  HeyTlsArena *arena = hey_tls_arena_get(0);
  if (!arena) return;
  while (arena->active) hey_region_pop_impl(arena->active, 0);
}

void *hey_region_fiber_save(void) {
  if (!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED)) return NULL;
  HeyTlsArena *arena = hey_tls_arena_get(0);
  if (!arena || !arena->active) return NULL;
  HeyParkedArena *parked = (HeyParkedArena *)malloc(sizeof(HeyParkedArena));
  if (!parked) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  parked->active = arena->active;
  parked->head_slab = arena->head_slab;
  parked->frame_depth = arena->frame_depth;
  parked->zero_rc_depth = arena->zero_rc_depth;
  arena->active = NULL;
  arena->head_slab = NULL;
  arena->frame_depth = 0;
  arena->zero_rc_depth = 0;
  hey_hot_tls_sync_zrc(arena);
  return parked;
}

void hey_region_fiber_restore(void *opaque) {
  HeyTlsArena *arena = hey_tls_arena_get(opaque != NULL);
  if (!arena) return;
  while (arena->active) hey_region_pop_impl(arena->active, 0);
  if (!opaque) return;
  HeyParkedArena *parked = (HeyParkedArena *)opaque;
  HeyArenaSlab *old_slab = arena->head_slab;
  arena->head_slab = NULL;
  while (old_slab) {
    HeyArenaSlab *next = old_slab->next;
    old_slab->next = NULL;
    if (hey_arena_slab_live_count(old_slab) == 0 && old_slab->open_scopes == 0 && !old_slab->has_outlived) {
      hey_arena_slab_recycle(arena, old_slab);
    } else {
      hey_arena_slab_detach(old_slab);
    }
    old_slab = next;
  }
  arena->active = parked->active;
  arena->head_slab = parked->head_slab;
  arena->frame_depth = parked->frame_depth;
  arena->zero_rc_depth = parked->zero_rc_depth;
  hey_hot_tls_sync_zrc(arena);
  hey_arena_rebind_owner(arena);
  free(parked);
}

static void hey_tls_arena_drain(HeyTlsArena *arena) {
  if (!arena) return;
  while (arena->active) hey_region_pop_impl(arena->active, 0);
  HeyArenaSlab *slab = arena->head_slab;
  arena->head_slab = NULL;
  while (slab) {
    HeyArenaSlab *next = slab->next;
    slab->next = NULL;
    if (hey_arena_slab_live_count(slab) == 0) hey_arena_slab_release_mapped(slab);
    else hey_arena_slab_detach(slab);
    slab = next;
  }
  HeyArenaSlab *pooled = arena->pool_head;
  arena->pool_head = NULL;
  arena->pool_count = 0;
  while (pooled) {
    HeyArenaSlab *next = pooled->next;
    hey_arena_slab_release_mapped(pooled);
    pooled = next;
  }
  HeyRegion *ff = arena->free_frames;
  arena->free_frames = NULL;
  arena->free_frame_count = 0;
  while (ff) {
    HeyRegion *next = ff->previous;
    free(ff);
    ff = next;
  }
}

HEY_RT_INTERNAL void hey_arena_shutdown(void) {
  hey_tls_arena_drain(&hey_tls_arena_fallback);
  _Atomic(atomic_uchar *) *table = atomic_load_explicit(&hey_arena_map, memory_order_acquire);
  if (!table) {
    __atomic_store_n(&hey_regions_ever_opened, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&hey_zero_rc_ever_opened, 0, __ATOMIC_RELAXED);
    return;
  }
  int any_remaining = 0;
  for (size_t s = 0; s < HEY_ARENA_MAP_SLOTS; s++) {
    atomic_uchar *bits = atomic_load_explicit(&table[s], memory_order_acquire);
    if (!bits) continue;
    int non_zero = 0;
    for (size_t b = 0; b < ((size_t)1 << 12); b++) {
      if (atomic_load_explicit(&bits[b], memory_order_relaxed) != 0) { non_zero = 1; break; }
    }
    if (!non_zero) {
      atomic_store_explicit(&table[s], NULL, memory_order_release);
      free(bits);
    } else {
      any_remaining = 1;
    }
  }
  if (!any_remaining) {
    atomic_store_explicit(&hey_arena_map, NULL, memory_order_release);
    free(table);
    __atomic_store_n(&hey_regions_ever_opened, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&hey_zero_rc_ever_opened, 0, __ATOMIC_RELAXED);
  }
}

static int hey_value_has_region_storage(HeyValue value) {
  if (value.kind == HEY_STRING) {
    if (!hey_value_str_is_owned_sds(&value)) return 0;
    return hey_string_backing_in_region(hey_sds_header(hey_string_value_data(&value)));
  }
  if (value.kind == HEY_JSON && value.as.json_value) {
    HeyJsonObject *obj = value.as.json_value;
    if (hey_json_object_is_shaped(obj)) {
      if (obj->capacity & HEY_JSON_SHAPED_REGION_FLAG) return 1;
      HeyValue *vals = hey_json_shaped_values(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        if (hey_value_has_region_storage(vals[i])) return 1;
      }
      return 0;
    }
    if (hey_json_object_is_flat(obj)) {
      if (obj->capacity & HEY_JSON_SHAPED_REGION_FLAG) return 1;
      const HeyFlatRecordDesc *desc = hey_json_flat_desc(obj);
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < obj->count; i++) {
          if (desc->slot_kinds[i] == HEY_FLAT_SLOT_VALUE) {
            HeyValue *sv = (HeyValue *)(void *)((unsigned char *)obj + desc->offsets[i]);
            if (hey_value_has_region_storage(*sv)) return 1;
          }
        }
      }
      return 0;
    }
    if (obj->in_region != 0) return 1;
    for (uint32_t i = 0; i < obj->count; i++) {
      if (!obj->keys_borrowed && obj->entries[i].key &&
          hey_string_backing_in_region(hey_sds_header(obj->entries[i].key))) return 1;
      if (hey_value_has_region_storage(obj->entries[i].value)) return 1;
    }
    return 0;
  }
  if (value.kind == HEY_ARRAY && value.as.array_value) {
    HeyJsonArray *arr = value.as.array_value;
    if (hey_json_array_in_region(arr) || hey_json_array_storage_in_region(arr)) return 1;
    HeyArrayRepr arr_repr = hey_json_array_repr(arr);
    if (arr_repr == HEY_ARRAY_REPR_BOXED && arr->storage.items) {
      for (size_t i = 0; i < arr->count; i++) {
        if (hey_value_has_region_storage(arr->storage.items[i])) return 1;
      }
    } else if (arr_repr == HEY_ARRAY_REPR_RECORD && arr->storage.rec_buf && arr->storage.rec_buf->has_managed) {
      const HeyRecordArrayBuf *buf = arr->storage.rec_buf;
      const unsigned char *base = (const unsigned char *)(const void *)(buf + 1);
      if (buf->desc) {
        const HeyFlatRecordDesc *desc = buf->desc;
        for (size_t i = 0; i < arr->count; i++) {
          const unsigned char *row = base + i * (size_t)buf->elem_bytes;
          for (uint32_t k = 0; k < buf->field_count; k++) {
            if (desc->slot_kinds[k] == HEY_FLAT_SLOT_VALUE) {
              const HeyValue *sv = (const HeyValue *)(const void *)(row + desc->offsets[k] - HEY_JSON_SHAPED_VALUES_OFFSET);
              if (hey_value_has_region_storage(*sv)) return 1;
            }
          }
        }
      } else {
        const HeyValue *vals = (const HeyValue *)(const void *)base;
        size_t total = arr->count * (size_t)buf->field_count;
        for (size_t i = 0; i < total; i++) {
          if (hey_value_has_region_storage(vals[i])) return 1;
        }
      }
    }
    return 0;
  }
  if ((value.kind == HEY_CALLABLE || value.kind == HEY_ACTOR_DEFINITION) && value.as.callable_value) {
    return hey_value_has_region_storage(value.as.callable_value->environment);
  }
  return 0;
}

/* Deep-promote VALUE onto the normal heap while regions are suspended. Caller retains ownership of input VALUE. */
HEY_RT_INTERNAL HeyValue hey_region_promote_value_suspended(HeyValue value) {
  if (!hey_value_has_region_storage(value)) return hey_value_clone(value);
  if (value.kind == HEY_STRING) {
    return hey_string_from_range(hey_string_value_data(&value), hey_string_value_length(&value));
  }
  if ((value.kind == HEY_JSON && value.as.json_value) ||
      (value.kind == HEY_ARRAY && value.as.array_value) ||
      ((value.kind == HEY_CALLABLE || value.kind == HEY_ACTOR_DEFINITION) && value.as.callable_value)) {
    if (hey_rt_container_ops && hey_rt_container_ops->promote_region_value) {
      return hey_rt_container_ops->promote_region_value(value);
    }
  }
  return hey_value_clone(value);
}

HEY_RT_INTERNAL HeyValue hey_region_promote_value(HeyValue value) {
  if (!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED)) return hey_value_clone(value);
  HeyRegionSuspend susp = hey_region_suspend_begin();
  HeyValue out = hey_region_promote_value_suspended(value);
  hey_region_suspend_end(susp);
  return out;
}

HeyValue *hey_llvm_region_promote_value(HeyValue *value) {
  if (!value || ((uintptr_t)value & 1u) != 0u) return value;
  int box_in_arena = hey_box_cell_in_region(value);
  if (!box_in_arena && !hey_value_has_region_storage(*value)) return value;
  HeyRegionSuspend susp = hey_region_suspend_begin();
  HeyValue promoted = hey_region_promote_value_suspended(*value);
  HeyValue *heap_box = hey_llvm_box_value(promoted);
  hey_region_suspend_end(susp);
  if (!box_in_arena) hey_llvm_release_value_ptr(value);
  return heap_box;
}

HeyStr hey_llvm_region_promote_str(const HeyStr *value) {
  if (!value) return hey_str_empty();
  HeyStr cur = *value;
  if (!__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED)) return cur;
  if (hey_str_class(&cur) != HEY_STR_OWNED) return cur;
  const char *data = hey_str_data(&cur);
  HeyStringBacking *backing = hey_sds_header(data);
  if (!hey_string_backing_in_region(backing)) return cur;
  HeyRegionSuspend susp = hey_region_suspend_begin();
  HeyStr out = hey_str_from_bytes(data, hey_str_length(&cur));
  hey_region_suspend_end(susp);
  HeyTlsArena *arena = hey_tls_arena_get(0);
  if (!arena || arena->zero_rc_depth == 0) hey_str_release(&cur);
  return out;
}

HEY_RT_INTERNAL void hey_region_stats_enable(int enabled) {
  hey_region_stats_enabled = enabled ? 1 : 0;
}

HEY_RT_INTERNAL void hey_region_stats_report(void) {
  fprintf(stderr, "hey-region-stats opened=%llu outlived=%llu objects=%llu\n",
          (unsigned long long)atomic_load(&hey_region_stat_opened),
          (unsigned long long)atomic_load(&hey_region_stat_outlived),
          (unsigned long long)atomic_load(&hey_region_stat_objects));
}
/* ============================== end REGIONS ============================== */

/* Core box allocation/move shims (co-located with box pool in rt_core). */
__attribute__((noinline)) static HeyValue *hey_box_cell_alloc(const HeyBoxPool *pool) {
  int cacheline_cells = pool ? (int)pool->cacheline_cells : (hey_current_worker_index != SIZE_MAX);
  if (!cacheline_cells) return (HeyValue *)hey_xmalloc(sizeof(HeyValue));
  void *cell = NULL;
  if (posix_memalign(&cell, HEY_RUNQ_LINE, HEY_RUNQ_LINE) != 0 || !cell) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  hey_alloc_note_xmalloc(sizeof(HeyValue));
  return (HeyValue *)cell;
}

HEY_RT_INTERNAL HeyValue *hey_llvm_box_value(HeyValue value) {
  if (__builtin_expect(__atomic_load_n(&hey_zero_rc_ever_opened, __ATOMIC_RELAXED) != 0, 0)) {
    HeyValue *arena_box = (HeyValue *)hey_region_carve_zero_rc_box();
    if (__builtin_expect(arena_box != NULL, 0)) {
      *arena_box = hey_value_for_storage(value);
      arena_box->box_refs = 0;
      return arena_box;
    }
  }
  HeyBoxPool *pool = hey_box_pool_current(0);
  HeyValue *box = HEY_BOX_CELL_REUSE && pool ? pool->head : NULL;
  if (box) {
    pool->head = (HeyValue *)(void *)box->as.array_value;
    pool->count -= 1;
    hey_alloc_note_xmalloc(sizeof(HeyValue));
  } else {
    if (__builtin_expect(hey_opt_profile_enabled && !pool, 0)) pool = hey_box_pool_current(1);
    box = hey_box_cell_alloc(pool);
  }
  *box = hey_value_for_storage(value);
  box->box_refs = 0;
  if (hey_alloc_stats_enabled) hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_BOXES_MADE, 1);
  if (pool && pool != &hey_box_pool_ended &&
      __builtin_expect(--pool->box_sample_countdown <= 0, 0) &&
      hey_rt_opt_profile_ops && hey_rt_opt_profile_ops->note_box_sample_slow) {
    hey_rt_opt_profile_ops->note_box_sample_slow(pool->opt_sketch, &pool->box_sample_countdown,
                                                 (uintptr_t)__builtin_return_address(0));
  }
  return box;
}

HeyValue *hey_runtime_box_value(HeyValue value) {
  return hey_llvm_box_value(value);
}

HEY_RT_INTERNAL HeyValue hey_runtime_take_boxed_value(HeyValue *boxed, HeyValue fallback) {
  if (!boxed) return fallback;
  hey_value_release(fallback);
  if (!hey_box_is_sole(boxed)) {
    HeyValue out = hey_value_clone(*boxed);
    out.box_refs = 0;
    hey_llvm_release_value_ptr(boxed);
    return out;
  }
  HeyValue out = *boxed;
  out.box_refs = 0;
  hey_box_cell_retire(boxed);
  return out;
}

#ifdef HEY_VALUE_LAYOUT_COMPACT16
HEY_RT_INTERNAL HeyCompactBytes *hey_compact_bytes_new(unsigned char *data, size_t length, HeyBytesBacking *backing) {
  HeyCompactBytes *cb = (HeyCompactBytes *)hey_small_take(sizeof(HeyCompactBytes));
  atomic_init(&cb->refs, 1u);
  cb->data = data;
  cb->length = length;
  cb->backing = backing;
  return cb;
}

HEY_RT_INTERNAL void hey_compact_bytes_retain(HeyCompactBytes *cb) {
  if (cb) atomic_fetch_add_explicit(&cb->refs, 1u, memory_order_relaxed);
}

HEY_RT_INTERNAL void hey_compact_bytes_release(HeyCompactBytes *cb) {
  if (cb && atomic_fetch_sub_explicit(&cb->refs, 1u, memory_order_acq_rel) == 1u) {
    hey_bytes_backing_release(cb->backing);
    hey_small_give(cb, sizeof(HeyCompactBytes));
  }
}
#endif

__attribute__((noinline)) static void hey_value_release_rare(HeyValue value) {
  if (value.kind == HEY_ACTOR) {
    if (hey_rt_actor_ops && hey_rt_actor_ops->unref) hey_rt_actor_ops->unref(value.as.actor_value);
  } else if (value.kind == HEY_BYTES) {
#ifdef HEY_VALUE_LAYOUT_COMPACT16
    hey_compact_bytes_release(value.as.bytes_box);
#else
    hey_bytes_backing_release(value.as.bytes_value.backing);
#endif
  } else if (value.kind == HEY_BIGINT) {
    if (hey_rt_bigint_ops && hey_rt_bigint_ops->release) hey_rt_bigint_ops->release(value.as.bigint_value);
  } else if (value.kind == HEY_SECRET) {
    if (hey_rt_secret_ops && hey_rt_secret_ops->release) hey_rt_secret_ops->release(value.as.secret_value);
  } else if (value.kind == HEY_TENSOR) {
    if (hey_rt_tensor_ops && hey_rt_tensor_ops->release) hey_rt_tensor_ops->release(value.as.tensor_value);
  } else if (value.kind == HEY_NATIVE_HANDLE) {
    if (hey_rt_native_handle_ops && hey_rt_native_handle_ops->release) hey_rt_native_handle_ops->release(value.as.native_handle_value);
  } else if (value.kind == HEY_IO_HANDLE) {
    HeyIoHandle *handle = value.as.io_handle_value;
    if (handle && atomic_fetch_sub_explicit(&handle->refs, 1, memory_order_acq_rel) == 1) {
      pthread_mutex_lock(&handle->mutex);
      if (!handle->closed) {
        if (hey_io_kind_is_actor_governed(handle->io_kind) && (handle->file || handle->fd >= 0))
          hey_alloc_stats_add(&hey_alloc_stats.io_handle_closes, 1); /* real close of a governed fd (poisoned husks are closed==1 and skip this) */
        if (handle->io_kind == HEY_IO_TLS && handle->tls_state) {
          hey_tls_state_release(handle->tls_state);
          handle->tls_state = NULL;
        }
        if (handle->file) fclose(handle->file);
        else if (handle->fd >= 0) close(handle->fd);
        free(handle->rbuf);
        handle->rbuf = NULL;
        if (handle->io_kind == HEY_IO_CANCEL && handle->pid >= 0) close((int)handle->pid);
      }
      if (handle->mapping_backing) {
        hey_bytes_backing_release(handle->mapping_backing);
        handle->mapping_backing = NULL;
        handle->mapping_length = 0;
      }
      if (handle->tls_state) {
        hey_tls_state_release(handle->tls_state);
        handle->tls_state = NULL;
      }
      handle->closed = 1;
      handle->file = NULL;
      handle->fd = -1;
      pthread_mutex_unlock(&handle->mutex);
      pthread_mutex_destroy(&handle->mutex);
      free(handle->path);
      free(handle);
    }
  }
  else if (value.kind == HEY_CALLABLE || value.kind == HEY_ACTOR_DEFINITION) {
    HeyCallable *callable = value.as.callable_value;
    if (callable &&
        atomic_load_explicit(&callable->refs, memory_order_relaxed) < HEY_IMMORTAL_REFS_SZ &&
        atomic_fetch_sub_explicit(&callable->refs, 1, memory_order_acq_rel) == 1) {
      hey_value_release(callable->environment);
      free(callable->name);
      free(callable->source);
      free(callable->source_path);
      free(callable);
    }
  }
}

void hey_value_release(HeyValue value) {
  if (__builtin_expect(hey_scheduler_profile_enabled, 0)) atomic_fetch_add_explicit(&hey_scheduler_profile.value_release_calls, 1, memory_order_relaxed);
  if (__builtin_expect(hey_alloc_stats_enabled, 0)) hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_RELEASES, 1);  /* gated: see hey_alloc_stats_enabled */
  if (value.kind == HEY_INT || value.kind == HEY_BOOL || value.kind == HEY_NIL || value.kind == HEY_FLOAT) return;
  if (value.kind == HEY_STRING) {
#ifdef HEY_RUNTIME_TEST_HOOKS
    if (hey_violate_string_backing_enabled && hey_value_str_is_owned_sds(&value))
      hey_str_release_last(hey_string_value_data(&value));
    else
#endif
      hey_value_str_release(&value);
    return;
  }
  if (value.kind == HEY_JSON) {
    if (hey_rt_container_ops && hey_rt_container_ops->release_object) hey_rt_container_ops->release_object(value.as.json_value);
    return;
  }
  if (value.kind == HEY_ARRAY) {
    if (hey_rt_container_ops && hey_rt_container_ops->release_array) hey_rt_container_ops->release_array(value.as.array_value);
    return;
  }
  hey_value_release_rare(value);
}


void hey_allocations_reset(void) {
  hey_fast_json_puts = 0;
  hey_fast_array_appends = 0;
  /* Relaxed atomic stores; iterating the struct as an array of atomics keeps this in step with the field list. */
  _Atomic unsigned long long *fields = (_Atomic unsigned long long *)&hey_alloc_stats;
  for (size_t i = 0; i < HEY_ALLOC_STATS_FIELD_COUNT; i++) {
    atomic_store_explicit(&fields[i], 0, memory_order_relaxed);
  }
  /* Zero EVERY shard: callers assert exact equality (test/regression_llvm_array_borrow_reads.sh expects a literal 10/10). */
  for (int f = 0; f < HEY_SHARD_FIELD_COUNT; f++) {
    atomic_store_explicit(&hey_alloc_shard0.fields[f], 0, memory_order_relaxed);
  }
  HeyAllocShard *extra = atomic_load_explicit(&hey_alloc_shards_extra, memory_order_acquire);
  if (extra) {
    for (size_t s = 0; s < HEY_ALLOC_SHARD_COUNT - 1u; s++) {
      for (int f = 0; f < HEY_SHARD_FIELD_COUNT; f++) {
        atomic_store_explicit(&extra[s].fields[f], 0, memory_order_relaxed);
      }
    }
  }
}

__attribute__((noinline)) static void hey_llvm_release_value_ptr_slow(HeyValue *value) {
  unsigned int refs = __atomic_load_n(&value->box_refs, __ATOMIC_RELAXED);
  if (__builtin_expect(refs >= HEY_IMMORTAL_REFS32, 0)) return;
  if (__builtin_expect((refs & HEY_RC_SHARED_ATOMIC_BIT32) != 0u, 0)) {
    unsigned int prev = __atomic_fetch_sub(&value->box_refs, 1u, __ATOMIC_ACQ_REL);
    if ((prev & ~HEY_RC_SHARED_ATOMIC_BIT32) != 0u) return;
  } else if (refs != 0u) {
    value->box_refs = refs - 1u;
    return;
  }
  if (__builtin_expect(!hey_alloc_stats_enabled && !hey_scheduler_profile_enabled, 1)) {
    HeyKind k = value->kind;
    if (k == HEY_INT || k == HEY_FLOAT || k == HEY_BOOL || k == HEY_NIL) {
      hey_box_cell_retire(value);
      return;
    }
    if (k == HEY_JSON) {
      if (hey_rt_container_ops && hey_rt_container_ops->release_object) hey_rt_container_ops->release_object(value->as.json_value);
      hey_box_cell_retire(value);
      return;
    }
    if (k == HEY_STRING) {
      hey_value_str_release(value);
      hey_box_cell_retire(value);
      return;
    }
    if (k == HEY_ARRAY) {
      if (hey_rt_container_ops && hey_rt_container_ops->release_array) hey_rt_container_ops->release_array(value->as.array_value);
      hey_box_cell_retire(value);
      return;
    }
  }
  hey_value_release(*value);
  hey_box_cell_retire(value);
}

void hey_llvm_value_release_inline(HeyValue *v) {
  if (!v) return;
  hey_value_release(*v);
  *v = hey_nil();
}

HeyValue *hey_llvm_value_clone_box(const HeyValue *v) {
  return hey_llvm_box_value(v ? hey_value_clone(*v) : hey_nil());
}

#define HEY_IMMORTAL_INT_MIN (-1024)
#define HEY_IMMORTAL_INT_COUNT 4096
#define HEY_IMM_I1(x) { .kind = HEY_INT, .box_refs = HEY_IMMORTAL_REFS32, .as.int_value = (long)(x) }
#define HEY_IMM_I4(x) HEY_IMM_I1(x), HEY_IMM_I1((x)+1), HEY_IMM_I1((x)+2), HEY_IMM_I1((x)+3)
#define HEY_IMM_I16(x) HEY_IMM_I4(x), HEY_IMM_I4((x)+4), HEY_IMM_I4((x)+8), HEY_IMM_I4((x)+12)
#define HEY_IMM_I64(x) HEY_IMM_I16(x), HEY_IMM_I16((x)+16), HEY_IMM_I16((x)+32), HEY_IMM_I16((x)+48)
#define HEY_IMM_I256(x) HEY_IMM_I64(x), HEY_IMM_I64((x)+64), HEY_IMM_I64((x)+128), HEY_IMM_I64((x)+192)
#define HEY_IMM_I1024(x) HEY_IMM_I256(x), HEY_IMM_I256((x)+256), HEY_IMM_I256((x)+512), HEY_IMM_I256((x)+768)
static const HeyValue hey_immortal_ints[HEY_IMMORTAL_INT_COUNT] = {
  HEY_IMM_I1024(-1024),
  HEY_IMM_I1024(0),
  HEY_IMM_I1024(1024),
  HEY_IMM_I1024(2048),
};
#undef HEY_IMM_I1024
#undef HEY_IMM_I256
#undef HEY_IMM_I64
#undef HEY_IMM_I16
#undef HEY_IMM_I4
#undef HEY_IMM_I1

HEY_RT_INTERNAL HeyValue *hey_llvm_box_int(int64_t value) {
  if (__builtin_expect((uint64_t)(value - HEY_IMMORTAL_INT_MIN) < (uint64_t)HEY_IMMORTAL_INT_COUNT &&
                       !hey_alloc_stats_enabled && !hey_opt_profile_enabled, 1)) {
    return (HeyValue *)&hey_immortal_ints[value - HEY_IMMORTAL_INT_MIN];
  }
  return hey_llvm_box_value(hey_i64_to_value(value));
}

void hey_llvm_release_value_ptr(HeyValue *value) {
  if (__builtin_expect(!value || ((uintptr_t)value & 1u) != 0u, 0)) return;
  unsigned int br = __atomic_load_n(&value->box_refs, __ATOMIC_RELAXED);
  if (__builtin_expect(br == 0u, 1)) {
    if (__builtin_expect(!hey_alloc_stats_enabled && !hey_scheduler_profile_enabled, 1)) {
      HeyKind k = value->kind;
      if (k == HEY_INT || k == HEY_FLOAT || k == HEY_BOOL || k == HEY_NIL) {
        hey_box_cell_retire(value);
        return;
      }
      if (k == HEY_STRING) {
        hey_value_str_release(value);
        hey_box_cell_retire(value);
        return;
      }
    }
    hey_llvm_release_value_ptr_slow(value);
    return;
  }
  if (__builtin_expect(br >= HEY_IMMORTAL_REFS32, 0)) return;
  if (__builtin_expect((br & HEY_RC_SHARED_ATOMIC_BIT32) == 0u, 1)) {
    value->box_refs = br - 1u;
    return;
  }
  hey_llvm_release_value_ptr_slow(value);
}

void hey_box_assert_sole(const HeyValue *box, const char *site) {
  if (!box || ((uintptr_t)box & 1u) != 0u || !hey_rc_assert_enabled) return;
  unsigned int refs = __atomic_load_n(&box->box_refs, __ATOMIC_ACQUIRE);
  if (refs == 0u) return;
  fprintf(stderr, "hey: box_refs=%u at %s; an _owned shim was handed a SHARED box, which would mutate a value someone else still holds\n",
          refs, site ? site : "?");
  abort();
}

/* The retain half of the box refcount pair: thread-local boxes use non-atomic ++ even under multi-worker serve;
 * boxes published across threads via global slots carry sticky HEY_RC_SHARED_ATOMIC_BIT32.
 * PRECONDITION: `value` MUST be a genuine heap-allocated box (from hey_llvm_box_value) or an immortal sentinel
 * (box_refs >= HEY_IMMORTAL_REFS32) — NEVER a borrowed interior container slot (e.g. &obj->entries[i].value or
 * &arr->items[i]). Borrowed HeyValue * inputs must be materialized via hey_llvm_box_value(hey_value_clone(*val)). */
HeyValue *hey_llvm_box_retain(HeyValue *value) {
  if (__builtin_expect(!value || ((uintptr_t)value & 1u) != 0u, 0)) return value;
  unsigned int br = __atomic_load_n(&value->box_refs, __ATOMIC_RELAXED);
  if (__builtin_expect(br >= HEY_IMMORTAL_REFS32, 0)) return value;
  if (__builtin_expect((br & HEY_RC_SHARED_ATOMIC_BIT32) == 0u, 1)) {
    value->box_refs = br + 1u;
    return value;
  }
  __atomic_fetch_add(&value->box_refs, 1u, __ATOMIC_RELAXED);
  return value;
}

static pthread_mutex_t hey_global_slot_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t hey_global_slot_cond = PTHREAD_COND_INITIALIZER;
typedef struct HeyGlobalInitOwner {
  uint8_t *state_ptr;
  pthread_t owner;
  struct HeyGlobalInitOwner *next;
} HeyGlobalInitOwner;
static HeyGlobalInitOwner *hey_global_init_owners = NULL;

HeyValue *hey_llvm_global_slot_load(void *slot_ptr) {
  if (!slot_ptr) return NULL;
  HeyValue **slot = (HeyValue **)slot_ptr;
  pthread_mutex_lock(&hey_global_slot_mutex);
  HeyValue *cur = *slot;
  if (cur && ((uintptr_t)cur & 1u) == 0u &&
      __atomic_load_n(&cur->box_refs, __ATOMIC_RELAXED) < HEY_IMMORTAL_REFS32) {
    __atomic_fetch_add(&cur->box_refs, 1u, __ATOMIC_RELAXED);
  }
  pthread_mutex_unlock(&hey_global_slot_mutex);
  return cur;
}

HeyValue *hey_llvm_global_slot_load_lazy(void *slot_ptr, uint8_t *state_ptr, void (*init_fn)(void)) {
  if (!slot_ptr) return NULL;
  if (state_ptr && init_fn && __atomic_load_n(state_ptr, __ATOMIC_ACQUIRE) != 2u) {
    pthread_t self = pthread_self();
    pthread_mutex_lock(&hey_global_slot_mutex);
    for (;;) {
      uint8_t st = __atomic_load_n(state_ptr, __ATOMIC_RELAXED);
      if (st == 2u) {
        pthread_mutex_unlock(&hey_global_slot_mutex);
        break;
      }
      if (st == 1u) {
        for (HeyGlobalInitOwner *o = hey_global_init_owners; o != NULL; o = o->next) {
          if (o->state_ptr == state_ptr && pthread_equal(o->owner, self)) {
            pthread_mutex_unlock(&hey_global_slot_mutex);
            hey_runtime_fail(HEY_FAILURE_NATIVE, "cyclic module constant initialization");
            return NULL;
          }
        }
        pthread_cond_wait(&hey_global_slot_cond, &hey_global_slot_mutex);
        continue;
      }
      __atomic_store_n(state_ptr, 1u, __ATOMIC_RELAXED);
      HeyGlobalInitOwner entry = { state_ptr, self, hey_global_init_owners };
      hey_global_init_owners = &entry;
      pthread_mutex_unlock(&hey_global_slot_mutex);
      uint8_t *volatile v_state_ptr = state_ptr;
      HeyRuntimeRecovery recovery;
      hey_runtime_recovery_push(&recovery);
      if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
        hey_runtime_recovery_pop(&recovery, 1);
        pthread_mutex_lock(&hey_global_slot_mutex);
        HeyGlobalInitOwner **pp = &hey_global_init_owners;
        while (*pp != NULL) {
          if (*pp == &entry) {
            *pp = entry.next;
            break;
          }
          pp = &(*pp)->next;
        }
        __atomic_store_n(v_state_ptr, 0u, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&hey_global_slot_cond);
        pthread_mutex_unlock(&hey_global_slot_mutex);
        hey_runtime_recovery_resume_outer();
        return NULL;
      }
      init_fn();
      hey_runtime_recovery_pop(&recovery, 0);
      pthread_mutex_lock(&hey_global_slot_mutex);
      HeyGlobalInitOwner **pp = &hey_global_init_owners;
      while (*pp != NULL) {
        if (*pp == &entry) {
          *pp = entry.next;
          break;
        }
        pp = &(*pp)->next;
      }
      __atomic_store_n(v_state_ptr, 2u, __ATOMIC_RELEASE);
      pthread_cond_broadcast(&hey_global_slot_cond);
      pthread_mutex_unlock(&hey_global_slot_mutex);
      break;
    }
  }
  return hey_llvm_global_slot_load(slot_ptr);
}

void hey_llvm_global_slot_store(void *slot_ptr, HeyValue *value) {
  if (!slot_ptr) return;
  int promoted_temp = 0;
  if (value && ((uintptr_t)value & 1u) == 0u) {
    if (__builtin_expect(__atomic_load_n(&hey_regions_ever_opened, __ATOMIC_RELAXED), 0) &&
        (hey_box_cell_in_region(value) || hey_value_has_region_storage(*value))) {
      HeyRegionSuspend susp = hey_region_suspend_begin();
      HeyValue hval = hey_region_promote_value_suspended(*value);
      value = hey_llvm_box_value(hval);
      hey_region_suspend_end(susp);
      promoted_temp = 1;
    }
    if (hey_rt_container_ops && hey_rt_container_ops->prepare_global_share) {
      hey_rt_container_ops->prepare_global_share(value);
    }
    if (!promoted_temp) {
      unsigned int br = __atomic_load_n(&value->box_refs, __ATOMIC_RELAXED);
      if (br < HEY_IMMORTAL_REFS32) {
        if ((br & HEY_RC_SHARED_ATOMIC_BIT32) != 0u) {
          __atomic_fetch_add(&value->box_refs, 1u, __ATOMIC_RELAXED);
        } else {
          __atomic_store_n(&value->box_refs, (br + 1u) | HEY_RC_SHARED_ATOMIC_BIT32, __ATOMIC_RELEASE);
        }
      }
    } else {
      __atomic_store_n(&value->box_refs, HEY_RC_SHARED_ATOMIC_BIT32, __ATOMIC_RELEASE);
    }
  }
  HeyValue **slot = (HeyValue **)slot_ptr;
  pthread_mutex_lock(&hey_global_slot_mutex);
  HeyValue *old = *slot;
  *slot = value;
  pthread_mutex_unlock(&hey_global_slot_mutex);
  if (old && ((uintptr_t)old & 1u) == 0u) {
    hey_llvm_release_value_ptr(old);
  }
}

/* Every raw String compiled code owns is an SDS String (docs/agents/sds-strings.md): release its header. */
void hey_llvm_release_string_ptr(char *text) {
#ifdef HEY_RUNTIME_TEST_HOOKS
  if (hey_violate_string_release_enabled) return;
#else
  (void)hey_violate_string_release_enabled;
#endif
  if (!text) return;
  hey_sds_release(text);
}



HeyValue *hey_llvm_allocations_reset_value(void) {
  hey_allocations_reset();
  return hey_llvm_box_value(hey_nil());
}




/* Test introspection (test/runtime/small_pages_test.c and native tests include this file). */
__attribute__((unused)) static size_t hey_small_debug_pages_mapped(void) {
  return atomic_load_explicit(&hey_small_pages_mapped, memory_order_relaxed);
}

__attribute__((unused)) static size_t hey_small_debug_return_calls(void) {
  pthread_mutex_lock(&hey_small_lock);
  size_t calls = hey_small_return_calls;
  pthread_mutex_unlock(&hey_small_lock);
  return calls;
}

/* Live blocks per class in this thread's pages, after collecting what other threads freed. */
__attribute__((unused)) static void hey_small_debug_live(size_t live[HEY_SMALL_CLASSES]) {
  HeyBoxPool *pool = hey_box_pool_current(1);
  HeySmallHeap *heap = pool ? pool->small_heap : NULL;
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) {
    live[c] = 0;
    if (!heap) continue;
    HeySmallPage *lists[3] = {heap->current[c] == &hey_small_empty_page ? NULL : heap->current[c], heap->available[c], heap->full[c]};
    for (int l = 0; l < 3; l++) {
      for (HeySmallPage *page = lists[l]; page; page = l == 0 ? NULL : page->next) {
        hey_small_collect(page);
        live[c] += page->used;
      }
    }
  }
}

/* Abandoned pages still waiting for an owner or their last free. */
__attribute__((unused)) static size_t hey_small_debug_abandoned(void) {
  size_t n = 0;
  pthread_mutex_lock(&hey_small_lock);
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++)
    for (HeySmallPage *page = hey_small_abandoned[c]; page; page = page->next) n++;
  pthread_mutex_unlock(&hey_small_lock);
  return n;
}

/* Adopt every abandoned page into this thread's heap (each one leaves at once if it is empty). */
__attribute__((unused)) static void hey_small_debug_adopt_all(void) {
  HeyBoxPool *pool = hey_box_pool_current(1);
  if (!pool) return;
  if (!pool->small_heap) pool->small_heap = hey_small_heap_acquire();
  HeySmallHeap *heap = pool->small_heap;
  uintptr_t self = (uintptr_t)pthread_self();
  for (unsigned int c = 0; c < HEY_SMALL_CLASSES; c++) {
    for (;;) {
      pthread_mutex_lock(&hey_small_lock);
      HeySmallPage *page = hey_small_abandoned[c];
      if (page) {
        hey_small_list_remove(&hey_small_abandoned[c], page);
        atomic_store_explicit(&page->abandoned, 0, memory_order_relaxed);
      }
      pthread_mutex_unlock(&hey_small_lock);
      if (!page) break;
      hey_small_page_own(heap, page, self);
      hey_small_collect(page);
      if (hey_small_page_idle(page)) hey_small_page_retire(page);
      else hey_small_list_push(&heap->available[c], page, HEY_SMALL_LIST_AVAILABLE);
    }
  }
}

