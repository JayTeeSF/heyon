// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"

_Noreturn JYT_RT_INTERNAL void jyt_rc_assert_fail(const char *kind, const char *site,
                                         const void *header, size_t observed,
                                         const char *expected) {
  fprintf(stderr,
          "hey: JYT_RC_ASSERT violation: kind=%s site=%s header=%p refs=%zu expected=%s\n",
          kind, site, header, observed, expected);
  fflush(stderr);
  abort();
}

#ifdef JYT_RUNTIME_TEST_HOOKS
uint8_t jyt_array_fast_bypass = 1;
#else
uint8_t jyt_array_fast_bypass = 0;
#endif
atomic_int jyt_concurrent_user_threads = ATOMIC_VAR_INIT(0);
JytAllocStats jyt_alloc_stats = {0};

/* O(1) acyclicity assert per immutability_plan.md I5 (child != parent backing); catches only direct self-store; JYT_RC_ASSERT-gated to keep the timed lane clean */
JYT_RT_INTERNAL void jyt_rc_assert_acyclic(const void *parent_header, JytValue child,
                                  const char *site) {
  if (!jyt_rc_assert_enabled || !parent_header) return;
  const void *child_header = NULL;
  if (child.kind == JYT_JSON) child_header = (const void *)child.as.json_value;
  else if (child.kind == JYT_ARRAY) child_header = (const void *)child.as.array_value;
  if (child_header && child_header == parent_header)
    jyt_rc_assert_fail("acyclicity", site, parent_header, 0,
                       "child backing != parent backing (self-embedding store)");
}

/* Copy-on-write is always on: cloning a backed object or array bumps `refs`, and a mutation copies the
 * backing unless refs == 1. */

/* The one uniqueness test. Each header passes its own count -- a record's is 32-bit and an array's is
 * size_t, so the old read of the first word as a size_t would now take in the record's next field. */
JYT_RT_INTERNAL int jyt_rc_count_is_unique(size_t refs) {
  if (refs >= JYT_IMMORTAL_REFS_SZ) return 0;
  if (refs & JYT_RC_SHARED_ATOMIC_BIT_SZ) return 0; /* sticky shared-atomic: always COW */
#ifdef JYT_RUNTIME_TEST_HOOKS
  if (jyt_violate_cow_uniqueness_enabled) return 1;  /* falsification: always in place */
  if (jyt_rc_cow_force_shared) return 0;             /* falsification: always copy */
#endif
  return refs == 1;
}

JYT_RT_INTERNAL int jyt_rc_object_is_unique(const JytJsonObject *object) {
  return object ? jyt_rc_count_is_unique((size_t)__atomic_load_n(&object->refs, __ATOMIC_ACQUIRE)) : 0;
}

JYT_RT_INTERNAL int jyt_rc_array_is_unique(const JytJsonArray *array) {
  return array ? jyt_rc_count_is_unique(__atomic_load_n(&array->refs, __ATOMIC_ACQUIRE)) : 0;
}

/* String clones always bump the backing count; test hooks (gates' build) FORCE_COPY (output must stay byte-identical) and VIOLATE_STRING_BACKING (alias battery must go red) */
static int jyt_rc_string_force_copy = 0;
static int jyt_violate_string_backing_enabled = 0;
/* JYT_VIOLATE_STRING_RELEASE makes jyt_llvm_release_string_ptr a no-op, restoring the owned-cstr leak on a REPAIRED binary so every memory arm can be watched failing without a scratch compiler */
static int jyt_violate_string_release_enabled = 0;
/* JYT_VIOLATE_BOX_ISOLATION shares one raw box across the mailbox handoff so TSAN can be watched reporting on the non-atomic box_refs. */
/* jyt_violate_box_isolation_enabled is declared in jyt_rt_internal.h. */
static JytValue *jyt_box_isolation_violation_box = NULL;

/* BOX REUSE. Every boxed temporary is one 32-byte JytValue cell, born in jyt_llvm_box_value and dying in
 * jyt_llvm_release_value_ptr; untyped code makes and drops several per expression. A dead cell is kept on
 * its thread's short free list and handed to the next box instead of going back through malloc and free.
 * A box never crosses a thread (box_refs is non-atomic for that reason), and a cell released on another
 * thread simply joins that thread's list. The list is capped at JYT_BOX_POOL_CAP cells per thread, and it
 * is RETURNED to malloc when its thread ends (a thread-specific destructor) and, for the main thread, at
 * jyt_runtime_shutdown -- so a finished program holds no parked cell and allocation accounting sees none.
 * The list is reached as FAST THREAD-LOCAL STATE describes: an initial-exec _Thread_local pointer on ELF,
 * the thread-specific slot on Darwin (where a _Thread_local read is a call that measured 2.6% of the
 * self-compile); the pthread key exists on both for its exit destructor. It is off until jyt_runtime_init has
 * made its key, and off under the memory debuggers -- Guard Malloc, malloc scribbling, ASan -- and the
 * JYT_VIOLATE_* modes, because a reused cell would hide exactly the use-after-free those exist to catch. */
#define JYT_BOX_POOL_CAP 4096u
/* Under AddressSanitizer box cells are not reused (a reused cell would hide a use-after-free), while the pool
 * itself stays on because it carries the thread's small block heap, which ASan checks through poisoning. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define JYT_BOX_CELL_REUSE 0
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) && !defined(JYT_BOX_CELL_REUSE)
#define JYT_BOX_CELL_REUSE 0
#endif
#ifndef JYT_BOX_CELL_REUSE
#define JYT_BOX_CELL_REUSE 1
#endif
/* SMALL BLOCK PAGES: the header blocks of records, arrays and inline String backings are 32 bytes to 1 KiB,
 * allocated and freed at a high rate by ordinary programs. They come from the runtime's own size-class pages
 * (free-list sharding, after mimalloc: Leijen, Zorn and de Moura, MSR-TR-2019-18), not from malloc:
 *   - a page is JYT_SMALL_PAGE_BYTES, aligned to its size, and holds blocks of one 16-byte class after its header;
 *   - each thread owns a heap with one current page per class; an allocation is one thread-slot read (the box
 *     pool's), then a free-list pop or a bump of the current page;
 *   - a free finds the page by masking the address (after a bitmap test that the address is one of ours, so a
 *     malloc block handed here is freed by free()); the page's owner pushes the block on the page's own list;
 *     any other thread pushes it on the page's atomic thread_free list, which the owner collects on a miss;
 *   - a page that empties goes back to a small global pool, and beyond it its memory goes back to the system
 *     (madvise, or a fresh mapping over it on Darwin; the range stays ours, so no header is ever unmapped);
 *   - a thread that ends abandons its pages with live blocks; the free that empties one retires it, and a
 *     later miss of the same class may adopt one first.
 * Blocks are not malloc blocks: nothing may free() or realloc() one (jyt_string_backing_grow moves its block).
 * Off under malloc debugging and every JYT_VIOLATE_* falsification mode (the box pool's switches). Under
 * AddressSanitizer the pages stay on and poison every block that is free or not yet handed out, and a second
 * free of a block is reported, so the sanitizer runs test the allocator that ships. */
/* 16-byte classes from 32 to 256 bytes, then 64-byte classes to 1 KiB: a medium String (a line, a short
 * document) is a page block too instead of a malloc call. */
#ifdef JYT_VALUE_LAYOUT_COMPACT16
#define JYT_SMALL_FINE_CLASSES 16u
#define JYT_SMALL_CLASSES 28u
#else
#define JYT_SMALL_FINE_CLASSES 15u
#define JYT_SMALL_CLASSES 27u
#endif
/* JYT_SMALL_MAX_BYTES is defined in jyt_rt_internal.h. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define JYT_SMALL_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) && !defined(JYT_SMALL_ASAN)
#define JYT_SMALL_ASAN 1
#endif
#ifdef JYT_SMALL_ASAN
#include <sanitizer/asan_interface.h>
#define JYT_SMALL_POISON(at, bytes) ASAN_POISON_MEMORY_REGION((at), (bytes))
#define JYT_SMALL_UNPOISON(at, bytes) ASAN_UNPOISON_MEMORY_REGION((at), (bytes))
#else
#define JYT_SMALL_POISON(at, bytes) ((void)(at), (void)(bytes))
#define JYT_SMALL_UNPOISON(at, bytes) ((void)(at), (void)(bytes))
#endif
#define JYT_SMALL_PAGE_SHIFT 16u
#define JYT_SMALL_PAGE_BYTES ((size_t)1 << JYT_SMALL_PAGE_SHIFT)
/* Empty pages kept for reuse instead of being returned to the system, across all threads. */
#define JYT_SMALL_POOL_PAGES 16u
/* Fresh pages are cut from segments of this many pages, mapped at once. */
#define JYT_SMALL_SEGMENT_PAGES 64u
/* JYT_REGION_CHUNK_SHIFT and JYT_REGION_CHUNK_BYTES are defined in jyt_rt_internal.h. */
#define JYT_REGION_POOL_CHUNKS 2u
#define JYT_REGION_FREE_FRAME_CAP 64u
#define JYT_SLAB_OWNED_BIAS (UINT64_C(1) << 62)

typedef struct JytArenaSlab {
  uintptr_t owner_id;
  struct JytArenaSlab *next;
  size_t size;
  size_t used;
  size_t zero_rc_watermark;
  size_t local_live;
  _Atomic uint64_t pin_state;
  uint32_t open_scopes;
  uint32_t has_outlived;
} JytArenaSlab;
#define JYT_REGION_CHUNK_HEADER ((sizeof(JytArenaSlab) + 15u) & ~(size_t)15u)

struct JytTlsArena;
typedef struct JytRegion {
  struct JytRegion *previous;
  struct JytTlsArena *arena;
  JytArenaSlab *saved_slab;
  JytArenaSlab *oversize;
  size_t saved_used;
  size_t frame_live;
  uint64_t saved_pin_state;
  size_t saved_watermark;
  uint8_t zero_rc;
} JytRegion;

typedef struct JytTlsArena {
  JytRegion *active;
  JytArenaSlab *head_slab;
  JytArenaSlab *pool_head;
  size_t pool_count;
  JytRegion *free_frames;
  uint32_t free_frame_count;
  uint32_t frame_depth;
  uint32_t zero_rc_depth;
} JytTlsArena;

static void jyt_tls_arena_drain(JytTlsArena *arena);

struct JytSmallHeap;
static void jyt_small_heap_release(struct JytSmallHeap *heap);

typedef struct JytBoxPool {
  JytValue *head;
  unsigned int count;
  /* Decided once when this thread first boxes a value; workers isolate cells. */
  unsigned int cacheline_cells;
  uintptr_t self_id;               /* Cached (uintptr_t)pthread_self() for fast jyt_small_give ownership checks */
  struct JytSmallHeap *small_heap; /* SMALL BLOCK PAGES: this thread's heap, made on first use */
  JytOptThreadSketch *opt_sketch;  /* JYT_OPT_PROFILE=1: NULL when off (default) */
  int64_t box_sample_countdown;    /* JYT_OPT_PROFILE=1: thread-local Poisson countdown */
  JytTlsArena arena;               /* Fast stack-disciplined 2 MiB TLS bump arena */
} JytBoxPool;
static int jyt_box_pool_ready = 0;
static pthread_key_t jyt_box_pool_key;
static pthread_t jyt_box_pool_main_thread;
static JytBoxPool jyt_box_pool_main = {.box_sample_countdown = INT64_MAX};
#if JYT_FAST_TLS || defined(__APPLE__)
#define JYT_BOX_POOL_TLS 1
#define jyt_box_pool_tls_get() ((JytBoxPool *)jyt_hot_tls.box_pool)
#define jyt_box_pool_tls_set(p) (jyt_hot_tls.box_pool = (void *)(p))
#else
#define JYT_BOX_POOL_TLS 0
#endif
#if !JYT_FAST_TLS && defined(__APPLE__)
/* MAIN STACK SHORTCUT. Without fast thread-local storage every box made or retired asks pthread_getspecific
 * (a call through a library stub) for its thread's list. Threads' stacks never overlap, so a frame inside the
 * main thread's stack proves the caller is the main thread, and one compare finds its list. Only the main
 * thread writes jyt_box_main_stack.span: the stack's size once its key holds the main list, 0 before and once
 * its key's destructor ends that list, so the shortcut always answers what the key would. Any other stack (another thread,
 * a signal stack) asks the key. */
#define JYT_BOX_MAIN_SHORTCUT 1
static struct {
  uintptr_t low;
  _Atomic uintptr_t span; /* span is 0 while the main thread's key does not hold the main list */
  uintptr_t stack_bytes;
} jyt_box_main_stack;
#else
#define JYT_BOX_MAIN_SHORTCUT 0
#endif

static void (*jyt_small_heap_release_hook)(struct JytSmallHeap *) = NULL;
static void (*jyt_tls_arena_drain_hook)(JytTlsArena *) = NULL;

static void jyt_box_pool_drain(JytBoxPool *pool) {
  if (!pool) return;
  while (pool->head) {
    JytValue *next = (JytValue *)(void *)pool->head->as.array_value;
    jyt_small_give(pool->head, sizeof(JytValue));
    pool->head = next;
  }
  pool->count = 0;
  if (jyt_tls_arena_drain_hook) {
    jyt_tls_arena_drain_hook(&pool->arena);
  }
  if (pool->small_heap && jyt_small_heap_release_hook) {
    jyt_small_heap_release_hook(pool->small_heap);
  }
  pool->small_heap = NULL;
}

/* What an ending thread sees after its pool is drained: never a reused cell (the count is at the cap) and no small
 * block heap (jyt_small_take_slow refuses it), so a later thread-exit destructor that boxes or allocates gets
 * plain malloc blocks and no page can keep the dead thread as its owner. It is shared by every ending thread and
 * never written. */
static JytBoxPool jyt_box_pool_ended = {.count = JYT_BOX_POOL_CAP};

JYT_RT_INTERNAL int jyt_box_pool_is_ended_opaque(const void *pool) {
  return pool == (const void *)&jyt_box_pool_ended;
}

JYT_RT_INTERNAL JytOptThreadSketch **jyt_box_pool_opt_sketch_slot(void *pool) {
  return &((JytBoxPool *)pool)->opt_sketch;
}

JYT_RT_INTERNAL int64_t *jyt_box_pool_countdown_slot(void *pool) {
  return &((JytBoxPool *)pool)->box_sample_countdown;
}

JYT_RT_INTERNAL void jyt_box_pool_thread_end(void *pool) {
  /* The system clears a key before each destructor pass, so the ended marker is put back every pass: a later
   * destructor in a later pass must still find it. */
  if (pool == &jyt_box_pool_ended) {
    pthread_setspecific(jyt_box_pool_key, &jyt_box_pool_ended);
    return;
  }
#if JYT_BOX_MAIN_SHORTCUT
  if (pool == &jyt_box_pool_main) atomic_store_explicit(&jyt_box_main_stack.span, 0, memory_order_relaxed);
#endif
  if (__builtin_expect(((JytBoxPool *)pool)->opt_sketch != NULL, 0) &&
      jyt_rt_opt_profile_ops && jyt_rt_opt_profile_ops->detach_sketch) {
    jyt_rt_opt_profile_ops->detach_sketch(pool);
  }
  jyt_box_pool_drain((JytBoxPool *)pool);
  if (pool != &jyt_box_pool_main) free(pool);
  pthread_setspecific(jyt_box_pool_key, &jyt_box_pool_ended);
#if JYT_BOX_POOL_TLS
  jyt_box_pool_tls_set(&jyt_box_pool_ended);
#endif
}

/* A worker thread's list sits alone on a cache line: the lists of different threads, allocated a few bytes apart, shared lines, and every box made or freed on one worker invalidated its neighbours' lists. */
static void *jyt_box_pool_alloc_aligned(void) {
  size_t bytes = (sizeof(JytBoxPool) + JYT_RUNQ_LINE - 1) & ~(size_t)(JYT_RUNQ_LINE - 1);
  void *p = NULL;
  if (posix_memalign(&p, JYT_RUNQ_LINE, bytes) != 0) return NULL;
  memset(p, 0, bytes);
  ((JytBoxPool *)p)->box_sample_countdown = INT64_MAX;
  return p;
}

/* The calling thread's list, made on first use when CREATE is set; NULL when reuse is off. */
__attribute__((noinline)) static JytBoxPool *jyt_box_pool_current_slow(int create) {
  if (!jyt_box_pool_ready) return NULL;
#if JYT_BOX_POOL_TLS
  JytBoxPool *pool = jyt_box_pool_tls_get();
  if (!pool) pool = (JytBoxPool *)pthread_getspecific(jyt_box_pool_key);
#else
  JytBoxPool *pool = (JytBoxPool *)pthread_getspecific(jyt_box_pool_key);
#endif
  if (pool) {
#if JYT_BOX_POOL_TLS
    jyt_box_pool_tls_set(pool);
#endif
    return pool;
  }
  if (!create) return NULL;
  pthread_t self = pthread_self();
  pool = pthread_equal(self, jyt_box_pool_main_thread) ? &jyt_box_pool_main : (JytBoxPool *)jyt_box_pool_alloc_aligned();
  /* Compute the worker-vs-ordinary allocation policy here, not on every new box.
   * Darwin _Thread_local reads are calls and the actor send path is latency-sensitive. */
  if (pool) {
    pool->cacheline_cells = jyt_current_worker_index != SIZE_MAX;
    pool->self_id = (uintptr_t)self;
  }
  if (pool && pthread_setspecific(jyt_box_pool_key, pool) != 0) {
    if (pool != &jyt_box_pool_main) free(pool);
    pool = NULL;
  }
  if (__builtin_expect(jyt_opt_profile_enabled, 0) && pool &&
      jyt_rt_opt_profile_ops && jyt_rt_opt_profile_ops->attach_sketch) {
    jyt_rt_opt_profile_ops->attach_sketch(pool);
  }
#if JYT_BOX_MAIN_SHORTCUT
  if (pool == &jyt_box_pool_main) atomic_store_explicit(&jyt_box_main_stack.span, jyt_box_main_stack.stack_bytes, memory_order_relaxed);
#endif
#if JYT_BOX_POOL_TLS
  jyt_box_pool_tls_set(pool);
#endif
  return pool;
}

static inline JytBoxPool *jyt_box_pool_current(int create) {
#if JYT_BOX_MAIN_SHORTCUT
  /* The span is set only once the main list exists, so a hit also answers jyt_box_pool_ready. */
  if (__builtin_expect((uintptr_t)__builtin_frame_address(0) - jyt_box_main_stack.low <
                           atomic_load_explicit(&jyt_box_main_stack.span, memory_order_relaxed),
                       1)) {
    return &jyt_box_pool_main;
  }
#endif
#if JYT_BOX_POOL_TLS
  JytBoxPool *pool = jyt_box_pool_tls_get();
  if (__builtin_expect(pool != NULL, 1)) return pool;
#endif
  return jyt_box_pool_current_slow(create);
}

JYT_RT_INTERNAL void *jyt_box_pool_current_opaque(int create) {
  return (void *)jyt_box_pool_current(create);
}

static inline int jyt_box_cell_in_region(const void *box) {
  if (__builtin_expect(!__atomic_load_n(&jyt_zero_rc_ever_opened, __ATOMIC_RELAXED), 1)) return 0;
  return jyt_region_owns_box_cell(box);
}

/* Retire a box CELL whose payload is already gone (released, or moved into a container by a consuming
 * shim). The cell joins its thread's free list exactly as jyt_llvm_release_value_ptr's does, so a shim
 * that takes its argument box hands the cell to the next box instead of to free(). A plain free() here
 * starved the list: every consumed box was then paid for twice, once by free and once by the malloc of
 * the next box. */
JYT_RT_INTERNAL void jyt_box_cell_retire(JytValue *box) {
  if (!box) return;
  if (__builtin_expect(jyt_box_cell_in_region(box), 0)) return;
  if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_BOXES_RETIRED, 1);
  JytBoxPool *pool = jyt_box_pool_current(1);
  if (JYT_BOX_CELL_REUSE && pool && pool->count < JYT_BOX_POOL_CAP) {
    /* See BOX REUSE: the dead cell links the free list through its payload word. */
    box->kind = JYT_NIL;
    box->as.array_value = (JytJsonArray *)(void *)pool->head;
    pool->head = box;
    pool->count += 1;
    return;
  }
  jyt_small_give(box, sizeof(JytValue));
}

/* The size class of a block of `bytes` (17 to 256), or JYT_SMALL_CLASSES when it has none. */
static inline unsigned int jyt_small_class(size_t bytes) {
#ifdef JYT_SMALL_CACHE_OFF
  (void)bytes;
  return JYT_SMALL_CLASSES;
#endif
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  if (bytes == 0 || bytes > JYT_SMALL_MAX_BYTES) return JYT_SMALL_CLASSES;
  if (bytes <= 256) return (unsigned int)((bytes + 15) / 16) - 1;
  return JYT_SMALL_FINE_CLASSES - 1u + (unsigned int)((bytes - 256 + 63) / 64);
#else
  if (bytes < 17 || bytes > JYT_SMALL_MAX_BYTES) return JYT_SMALL_CLASSES;
  if (bytes <= 256) return (unsigned int)((bytes + 15) / 16) - 2;
  return JYT_SMALL_FINE_CLASSES - 1u + (unsigned int)((bytes - 256 + 63) / 64);
#endif
}

static inline size_t jyt_small_class_bytes(unsigned int c) {
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  return c < JYT_SMALL_FINE_CLASSES ? ((size_t)c + 1) * 16 : 256 + ((size_t)c - (JYT_SMALL_FINE_CLASSES - 1u)) * 64;
#else
  return c < JYT_SMALL_FINE_CLASSES ? ((size_t)c + 2) * 16 : 256 + ((size_t)c - (JYT_SMALL_FINE_CLASSES - 1u)) * 64;
#endif
}

typedef struct JytSmallHeap JytSmallHeap;
typedef struct JytSmallPage {
  /* Owner-only: the free list, the uncut tail, and the blocks not yet freed (counting remote frees that
   * thread_free still holds, so a page is empty only once those are collected). */
  void *free;
  char *bump;
  char *end;
  uint32_t used;
  uint8_t cls;
  uint8_t list; /* JYT_SMALL_LIST_*: which of its heap's lists holds the page */
  /* Shared with other threads. */
  _Atomic(void *) thread_free;
  atomic_uintptr_t owner;          /* the owning thread's pthread_self, 0 while abandoned or pooled */
  _Atomic(JytSmallHeap *) heap;    /* the owning heap, NULL while abandoned or pooled */
  atomic_int full;                 /* the owner found no free block: a remote free must queue the page */
  atomic_int queued;               /* the page sits on its heap's delayed stack */
  atomic_int remote_inflight;      /* remote frees between their first and last touch of this header */
  atomic_int abandoned;            /* on jyt_small_abandoned; written only under jyt_small_lock */
  struct JytSmallPage *delayed_next;
  struct JytSmallPage *prev, *next;
} JytSmallPage;
#define JYT_SMALL_PAGE_HEADER (((sizeof(JytSmallPage) + 63u) / 64u) * 64u)
enum { JYT_SMALL_LIST_CURRENT = 0, JYT_SMALL_LIST_AVAILABLE = 1, JYT_SMALL_LIST_FULL = 2, JYT_SMALL_LIST_NONE = 3 };

struct JytSmallHeap {
  JytSmallPage *current[JYT_SMALL_CLASSES];
  JytSmallPage *available[JYT_SMALL_CLASSES]; /* pages with free blocks, not current */
  JytSmallPage *full[JYT_SMALL_CLASSES];      /* pages that had none when last current */
  _Atomic(JytSmallPage *) delayed;            /* pages that received a remote free */
  atomic_size_t remote_frees_pending;         /* remote frees waiting for owner collection */
  atomic_int releasing;                       /* set while the owner thread is tearing down this heap */
  JytSmallHeap *next_free;
};

/* The current page of a class with nothing in it, so the fast path needs no NULL test. */
static JytSmallPage jyt_small_empty_page;

/* Which 64 KiB granules are small pages: a two-level bitmap over a 48-bit address space. A first-level slot
 * covers 4 GiB and is published once; bits are set before a page is first used and cleared before it is
 * unmapped, and no live block can be in a page then. */
#define JYT_SMALL_MAP_SLOTS ((size_t)1 << 16)
static _Atomic(_Atomic(atomic_uchar *) *) jyt_small_map = NULL;
static pthread_mutex_t jyt_small_lock = PTHREAD_MUTEX_INITIALIZER;
static JytSmallPage *jyt_small_pool;                       /* empty pages, under jyt_small_lock */
static size_t jyt_small_pool_count;
#define JYT_SMALL_RETURN_BATCH 16u
static JytSmallPage *jyt_small_returning[JYT_SMALL_RETURN_BATCH];
static size_t jyt_small_returning_count;
static JytSmallPage *jyt_small_abandoned[JYT_SMALL_CLASSES]; /* under jyt_small_lock */
static char *jyt_small_segment_next, *jyt_small_segment_end; /* under jyt_small_lock */
static JytSmallHeap *jyt_small_free_heaps;                 /* under jyt_small_lock; heaps are never freed */
static atomic_size_t jyt_small_pages_mapped; /* pages holding memory: in use or pooled, not returned */
/* Pages whose memory went back to the system; under jyt_small_lock. The registry is allocator metadata in
 * memory the allocator maps itself, like its pages, never heap memory that would outlive the program. */
static JytSmallPage **jyt_small_cold;
static size_t jyt_small_cold_count, jyt_small_cold_capacity;
static size_t jyt_small_return_calls; /* system calls that returned page memory; under jyt_small_lock */
static atomic_size_t jyt_arena_return_calls; /* munmap calls returning arena slab pages to OS */
static void jyt_tls_arena_drain(JytTlsArena *arena);

/* A free block's link to the next one lives in its first word, which stays poisoned under ASan between uses. */
static inline void *jyt_small_link(void *block) {
  JYT_SMALL_UNPOISON(block, sizeof(void *));
  void *next = *(void **)block;
  JYT_SMALL_POISON(block, sizeof(void *));
  return next;
}
static inline void jyt_small_set_link(void *block, void *next) {
  JYT_SMALL_UNPOISON(block, sizeof(void *));
  *(void **)block = next;
  JYT_SMALL_POISON(block, sizeof(void *));
}

static inline JytSmallPage *jyt_small_page_of(const void *block) {
  uintptr_t address = (uintptr_t)block;
  if (address >> 48) return NULL;
  _Atomic(atomic_uchar *) *table = atomic_load_explicit(&jyt_small_map, memory_order_acquire);
  if (!table) return NULL;
  atomic_uchar *bits = atomic_load_explicit(&table[address >> 32], memory_order_acquire);
  if (!bits) return NULL;
  uintptr_t granule = (address >> JYT_SMALL_PAGE_SHIFT) & 0xffffu;
  if (!((atomic_load_explicit(&bits[granule >> 3], memory_order_relaxed) >> (granule & 7u)) & 1u)) return NULL;
  return (JytSmallPage *)(address & ~(uintptr_t)(JYT_SMALL_PAGE_BYTES - 1));
}

static int jyt_small_map_mark(JytSmallPage *page, int on) {
  uintptr_t address = (uintptr_t)page;
  if (address >> 48) return 0;
  _Atomic(atomic_uchar *) *table = atomic_load_explicit(&jyt_small_map, memory_order_acquire);
  if (!table) {
    _Atomic(atomic_uchar *) *fresh_table = (_Atomic(atomic_uchar *) *)calloc(JYT_SMALL_MAP_SLOTS, sizeof(_Atomic(atomic_uchar *)));
    if (!fresh_table) return 0;
    _Atomic(atomic_uchar *) *expected_table = NULL;
    if (atomic_compare_exchange_strong_explicit(&jyt_small_map, &expected_table, fresh_table, memory_order_acq_rel, memory_order_acquire)) table = fresh_table;
    else { free(fresh_table); table = expected_table; }
  }
  _Atomic(atomic_uchar *) *slot = &table[address >> 32];
  atomic_uchar *bits = atomic_load_explicit(slot, memory_order_acquire);
  if (!bits) {
    atomic_uchar *fresh = (atomic_uchar *)calloc((size_t)1 << 13, 1);
    if (!fresh) return 0;
    atomic_uchar *expected = NULL;
    if (atomic_compare_exchange_strong_explicit(slot, &expected, fresh, memory_order_acq_rel, memory_order_acquire)) bits = fresh;
    else { free(fresh); bits = expected; }
  }
  uintptr_t granule = (address >> JYT_SMALL_PAGE_SHIFT) & 0xffffu;
  unsigned char bit = (unsigned char)(1u << (granule & 7u));
  if (on) atomic_fetch_or_explicit(&bits[granule >> 3], bit, memory_order_release);
  else atomic_fetch_and_explicit(&bits[granule >> 3], (unsigned char)~bit, memory_order_release);
  return 1;
}

static void jyt_small_list_push(JytSmallPage **head, JytSmallPage *page, int list) {
  page->prev = NULL;
  page->next = *head;
  if (*head) (*head)->prev = page;
  *head = page;
  page->list = (uint8_t)list;
}

static void jyt_small_list_remove(JytSmallPage **head, JytSmallPage *page) {
  if (page->prev) page->prev->next = page->next;
  else *head = page->next;
  if (page->next) page->next->prev = page->prev;
  page->prev = page->next = NULL;
  page->list = JYT_SMALL_LIST_NONE;
}

/* An empty page, from the pool or a segment; NULL when the system has none to give. Called under the lock. */
static JytSmallPage *jyt_small_page_fresh_locked(void) {
  if (jyt_small_pool) {
    JytSmallPage *page = jyt_small_pool;
    jyt_small_pool = page->next;
    jyt_small_pool_count--;
    return page;
  }
  if (jyt_small_returning_count) return jyt_small_returning[--jyt_small_returning_count]; /* still mapped */
  if (jyt_small_cold_count) {
    JytSmallPage *page = jyt_small_cold[--jyt_small_cold_count];
    atomic_fetch_add_explicit(&jyt_small_pages_mapped, 1, memory_order_relaxed);
    return page;
  }
  if (jyt_small_segment_next == jyt_small_segment_end) {
    size_t bytes = JYT_SMALL_SEGMENT_PAGES * JYT_SMALL_PAGE_BYTES;
    size_t span = bytes + JYT_SMALL_PAGE_BYTES;
    unsigned char *raw = (unsigned char *)mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    if (raw == MAP_FAILED) return NULL;
    uintptr_t start = ((uintptr_t)raw + JYT_SMALL_PAGE_BYTES - 1) & ~(uintptr_t)(JYT_SMALL_PAGE_BYTES - 1);
    size_t before = (size_t)(start - (uintptr_t)raw);
    size_t after = span - before - bytes;
    if (before) munmap(raw, before);
    if (after) munmap((unsigned char *)start + bytes, after);
    if ((start + bytes) >> 48) { munmap((void *)start, bytes); return NULL; }
    jyt_small_segment_next = (char *)start;
    jyt_small_segment_end = (char *)start + bytes;
  }
  JytSmallPage *page = (JytSmallPage *)(void *)jyt_small_segment_next;
  if (!jyt_small_map_mark(page, 1)) return NULL;
  jyt_small_segment_next += JYT_SMALL_PAGE_BYTES;
  atomic_fetch_add_explicit(&jyt_small_pages_mapped, 1, memory_order_relaxed);
  return page;
}

/* Pages past the pool wait here, still holding their memory, until a batch is full; then the whole batch goes
 * back to the system at once, one call per run of adjacent pages instead of one per page. A page waiting here is
 * reused before a cold one, so memory that is freed and soon needed again is never returned and faulted back in.
 * The pool and one batch bound what stays mapped. Under jyt_small_lock. */

/* Make room for N more cold pages; 0 when the registry cannot grow. Called under the lock. */
static int jyt_small_cold_reserve_locked(size_t n) {
  if (jyt_small_cold_count + n <= jyt_small_cold_capacity) return 1;
  size_t capacity = jyt_small_cold_capacity ? jyt_small_cold_capacity : 4096 / sizeof *jyt_small_cold;
  while (capacity < jyt_small_cold_count + n) capacity *= 2;
  void *mapped = mmap(NULL, capacity * sizeof *jyt_small_cold, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (mapped == MAP_FAILED) return 0;
  JytSmallPage **grown = (JytSmallPage **)mapped;
  if (jyt_small_cold_count) memcpy(grown, jyt_small_cold, jyt_small_cold_count * sizeof *grown);
  if (jyt_small_cold) munmap(jyt_small_cold, jyt_small_cold_capacity * sizeof *grown);
  jyt_small_cold = grown;
  jyt_small_cold_capacity = capacity;
  return 1;
}

/* Give the memory of RUN pages starting at FIRST back to the system, keeping the address range ours. */
static int jyt_small_return_run(JytSmallPage *first, size_t run) {
  size_t bytes = run * JYT_SMALL_PAGE_BYTES;
  jyt_small_return_calls++;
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
static void jyt_small_return_batch_locked(void) {
  size_t n = jyt_small_returning_count;
  jyt_small_returning_count = 0;
  for (size_t i = 1; i < n; i++) {
    JytSmallPage *page = jyt_small_returning[i];
    size_t j = i;
    while (j > 0 && (uintptr_t)jyt_small_returning[j - 1] > (uintptr_t)page) { jyt_small_returning[j] = jyt_small_returning[j - 1]; j--; }
    jyt_small_returning[j] = page;
  }
  int registry = jyt_small_cold_reserve_locked(n);
  size_t i = 0;
  while (i < n) {
    size_t run = 1;
    while (i + run < n && (char *)jyt_small_returning[i + run] == (char *)jyt_small_returning[i] + run * JYT_SMALL_PAGE_BYTES) run++;
    int returned = registry && jyt_small_return_run(jyt_small_returning[i], run) == 0;
    for (size_t k = i; k < i + run; k++) {
      JytSmallPage *page = jyt_small_returning[k];
      if (returned) {
        jyt_small_cold[jyt_small_cold_count++] = page;
        atomic_fetch_sub_explicit(&jyt_small_pages_mapped, 1, memory_order_relaxed);
      } else {
        page->next = jyt_small_pool;
        jyt_small_pool = page;
        jyt_small_pool_count++;
      }
    }
    i += run;
  }
}

/* An empty page leaves its heap: back to the pool, or once the pool is full into the batch that goes back to
 * the system together. The address range stays ours (never munmap): nothing can fail half way, and on Linux no
 * mapping splits. */
static void jyt_small_page_retire_locked(JytSmallPage *page) {
  atomic_store_explicit(&page->owner, 0, memory_order_relaxed);
  atomic_store_explicit(&page->heap, NULL, memory_order_relaxed);
  atomic_store_explicit(&page->abandoned, 0, memory_order_relaxed);
  page->list = JYT_SMALL_LIST_NONE;
  if (jyt_small_pool_count < JYT_SMALL_POOL_PAGES) {
    page->next = jyt_small_pool;
    jyt_small_pool = page;
    jyt_small_pool_count++;
    return;
  }
  jyt_small_returning[jyt_small_returning_count++] = page;
  if (jyt_small_returning_count == JYT_SMALL_RETURN_BATCH) jyt_small_return_batch_locked();
}

static void jyt_small_page_retire(JytSmallPage *page) {
  pthread_mutex_lock(&jyt_small_lock);
  jyt_small_page_retire_locked(page);
  pthread_mutex_unlock(&jyt_small_lock);
}

/* Move the blocks other threads freed onto the owner's list. */
static void jyt_small_collect(JytSmallPage *page) {
  void *list = atomic_exchange_explicit(&page->thread_free, NULL, memory_order_seq_cst);
  while (list) {
    void *next = jyt_small_link(list);
    jyt_small_set_link(list, page->free);
    page->free = list;
    page->used--;
    list = next;
  }
}

/* No block is live and no other thread is still touching the header: the page may leave. */
static inline int jyt_small_page_idle(JytSmallPage *page) {
  return page->used == 0 && atomic_load_explicit(&page->remote_inflight, memory_order_acquire) == 0 &&
         atomic_load_explicit(&page->queued, memory_order_acquire) == 0;
}

static void jyt_small_page_own(JytSmallHeap *heap, JytSmallPage *page, uintptr_t self) {
  atomic_store_explicit(&page->heap, heap, memory_order_relaxed);
  atomic_store_explicit(&page->full, 0, memory_order_relaxed);
  atomic_store_explicit(&page->owner, self, memory_order_release);
}

/* Take the page out of whichever heap list holds it. */
static void jyt_small_page_unlist(JytSmallHeap *heap, JytSmallPage *page) {
  unsigned int c = page->cls;
  if (page->list == JYT_SMALL_LIST_AVAILABLE) jyt_small_list_remove(&heap->available[c], page);
  else if (page->list == JYT_SMALL_LIST_FULL) jyt_small_list_remove(&heap->full[c], page);
  else if (page->list == JYT_SMALL_LIST_CURRENT && heap->current[c] == page) {
    heap->current[c] = &jyt_small_empty_page;
    page->list = JYT_SMALL_LIST_NONE;
  }
}

#define JYT_SMALL_REMOTE_SWEEP_THRESHOLD 256u

/* Pages that other threads freed into come back collected (available, current, or retired when empty). */
static void jyt_small_take_delayed(JytSmallHeap *heap, uintptr_t self) {
  JytSmallPage *page = atomic_exchange_explicit(&heap->delayed, NULL, memory_order_acquire);
  while (page) {
    JytSmallPage *next = page->delayed_next;
    int mine = atomic_load_explicit(&page->owner, memory_order_acquire) == self;
    atomic_store_explicit(&page->queued, 0, memory_order_seq_cst);
    if (mine) {
      jyt_small_collect(page);
      if (page->list == JYT_SMALL_LIST_AVAILABLE && jyt_small_page_idle(page)) {
        jyt_small_page_unlist(heap, page);
        jyt_small_page_retire(page);
      } else if (page->list == JYT_SMALL_LIST_FULL && page->free) {
        jyt_small_list_remove(&heap->full[page->cls], page);
        atomic_store_explicit(&page->full, 0, memory_order_relaxed);
        if (jyt_small_page_idle(page)) jyt_small_page_retire(page);
        else jyt_small_list_push(&heap->available[page->cls], page, JYT_SMALL_LIST_AVAILABLE);
      }
    }
    page = next;
  }
}

__attribute__((noinline)) static void jyt_small_drain_remote(JytSmallHeap *heap) {
  atomic_store_explicit(&heap->remote_frees_pending, 0, memory_order_relaxed);
  uintptr_t self = (uintptr_t)pthread_self();
  jyt_small_take_delayed(heap, self);
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
    JytSmallPage *cur = heap->current[c];
    if (cur != &jyt_small_empty_page && atomic_load_explicit(&cur->thread_free, memory_order_relaxed) != NULL) {
      jyt_small_collect(cur);
    }
    JytSmallPage *page = heap->available[c];
    while (page) {
      JytSmallPage *next = page->next;
      if (atomic_load_explicit(&page->thread_free, memory_order_relaxed) != NULL) jyt_small_collect(page);
      if (jyt_small_page_idle(page)) {
        jyt_small_list_remove(&heap->available[c], page);
        jyt_small_page_retire(page);
      }
      page = next;
    }
  }
}

static JytSmallHeap *jyt_small_heap_acquire(void) {
  if (!jyt_small_heap_release_hook) jyt_small_heap_release_hook = jyt_small_heap_release;
  pthread_mutex_lock(&jyt_small_lock);
  JytSmallHeap *heap = jyt_small_free_heaps;
  if (heap) jyt_small_free_heaps = heap->next_free;
  pthread_mutex_unlock(&jyt_small_lock);
  if (!heap) {
    heap = (JytSmallHeap *)calloc(1, sizeof(JytSmallHeap));
    if (!heap) return NULL;
  }
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
    heap->current[c] = &jyt_small_empty_page;
    heap->available[c] = heap->full[c] = NULL;
  }
  atomic_store_explicit(&heap->remote_frees_pending, 0, memory_order_relaxed);
  atomic_store_explicit(&heap->releasing, 0, memory_order_relaxed);
  heap->next_free = NULL;
  return heap;
}

/* The miss path of class C: collect, then another page of this heap, then an abandoned page, then a fresh one.
 * Returns a block, or NULL when no page can be had (the caller falls back to malloc). */
__attribute__((noinline)) static void *jyt_small_take_slow(JytBoxPool *pool, unsigned int c);

/* Direct fixed-class small allocator helper: preserves JYT_SMALL_ASAN unpoisoning and JYT_VIOLATE_* malloc fallback. */
static inline void *jyt_small_take_class_inline(unsigned int c, size_t size) {
#ifndef JYT_SMALL_CACHE_OFF
  JytBoxPool *pool = jyt_box_pool_current(1);
  if (__builtin_expect(pool != NULL, 1)) {
    JytSmallHeap *heap = pool->small_heap;
    if (__builtin_expect(heap != NULL, 1)) {
      if (__builtin_expect(atomic_load_explicit(&heap->remote_frees_pending, memory_order_relaxed) >= JYT_SMALL_REMOTE_SWEEP_THRESHOLD, 0)) {
        jyt_small_drain_remote(heap);
      }
      JytSmallPage *page = heap->current[c];
      void *block = page->free;
      if (__builtin_expect(block != NULL, 1)) {
        page->free = jyt_small_link(block);
        page->used++;
        JYT_SMALL_UNPOISON(block, size);
        return block;
      }
      if (__builtin_expect((size_t)(page->end - page->bump) >= size, 1)) {
        block = page->bump;
        page->bump += size;
        page->used++;
        JYT_SMALL_UNPOISON(block, size);
        return block;
      }
    }
    void *block = jyt_small_take_slow(pool, c);
    if (block) return block;
  }
#else
  (void)c;
#endif
  void *block = malloc(size);
  if (!block) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  return block;
}

#ifdef JYT_VALUE_LAYOUT_COMPACT16
void *jyt_small_alloc_class_0(void) { return jyt_small_take_class_inline(0u, 16u); }
void *jyt_small_alloc_class_1(void) { return jyt_small_take_class_inline(1u, 32u); }
void *jyt_small_alloc_class_2(void) { return jyt_small_take_class_inline(2u, 48u); }
void *jyt_small_alloc_class_3(void) { return jyt_small_take_class_inline(3u, 64u); }
void *jyt_small_alloc_class_4(void) { return jyt_small_take_class_inline(4u, 80u); }
void *jyt_small_alloc_class_5(void) { return jyt_small_take_class_inline(5u, 96u); }
#else
void *jyt_small_alloc_class_0(void) { return jyt_small_take_class_inline(0u, 32u); }
void *jyt_small_alloc_class_1(void) { return jyt_small_take_class_inline(1u, 48u); }
void *jyt_small_alloc_class_2(void) { return jyt_small_take_class_inline(2u, 64u); }
void *jyt_small_alloc_class_3(void) { return jyt_small_take_class_inline(3u, 80u); }
void *jyt_small_alloc_class_4(void) { return jyt_small_take_class_inline(4u, 96u); }
void *jyt_small_alloc_class_5(void) { return jyt_small_take_class_inline(5u, 112u); }
#endif

void jyt_small_free_block(void *block, size_t bytes) {
  jyt_small_give(block, bytes);
}

static inline JytValue *jyt_llvm_small_box_finish(void *raw, JytValue value) {
  JytValue *box = (JytValue *)raw;
  *box = value;
  box->box_refs = 0;
  jyt_alloc_note_xmalloc(sizeof(JytValue));
  if (__builtin_expect(jyt_alloc_stats_enabled, 0)) {
    jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_BOXES_MADE, 1);
  }
  return box;
}

JytValue *jyt_llvm_small_box_init_i64(void *raw, int64_t value) {
  JytValue out = {0};
  out.kind = JYT_INT;
  out.as.int_value = (long)value;
  return jyt_llvm_small_box_finish(raw, out);
}

JytValue *jyt_llvm_small_box_init_f64(void *raw, double value) {
  JytValue out = {0};
  out.kind = JYT_FLOAT;
  out.as.float_value = value;
  return jyt_llvm_small_box_finish(raw, out);
}

JytValue *jyt_llvm_small_box_init_bool(void *raw, int64_t value) {
  JytValue out = {0};
  out.kind = JYT_BOOL;
  out.as.bool_value = value != 0 ? 1 : 0;
  return jyt_llvm_small_box_finish(raw, out);
}

/* A block of at least `bytes`. The caller accounts for it exactly as it accounted for the malloc this replaces,
 * and gives it back with jyt_small_give, never free(). */
JYT_RT_INTERNAL void *jyt_small_take(size_t bytes) {
  unsigned int c = jyt_small_class(bytes);
  if (c < JYT_SMALL_CLASSES) {
    return jyt_small_take_class_inline(c, jyt_small_class_bytes(c));
  }
  void *block = malloc(bytes);
  if (!block) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  return block;
}

__attribute__((noinline)) static void *jyt_small_take_slow(JytBoxPool *pool, unsigned int c) {
  JytSmallHeap *heap = pool->small_heap;
  if (!heap) {
    if (pool == &jyt_box_pool_ended) return NULL; /* the thread is ending: malloc, never a page it would own */
    heap = jyt_small_heap_acquire();
    if (!heap) return NULL;
    pool->small_heap = heap;
  }
  uintptr_t self = (uintptr_t)pthread_self();
  JytSmallPage *page = heap->current[c];
  if (page != &jyt_small_empty_page) {
    jyt_small_collect(page);
    if (!page->free) {
      /* Full: park it where a remote free can find it. The flag goes up before the last look at thread_free,
       * so a remote free either lands in that look or sees the flag and queues the page. */
      heap->current[c] = &jyt_small_empty_page;
      jyt_small_list_push(&heap->full[c], page, JYT_SMALL_LIST_FULL);
      atomic_store_explicit(&page->full, 1, memory_order_seq_cst);
      if (atomic_load_explicit(&page->thread_free, memory_order_seq_cst)) {
        jyt_small_collect(page);
        jyt_small_list_remove(&heap->full[c], page);
        atomic_store_explicit(&page->full, 0, memory_order_relaxed);
        heap->current[c] = page;
        page->list = JYT_SMALL_LIST_CURRENT;
      }
    }
  }
  page = heap->current[c];
  if (page == &jyt_small_empty_page) {
    atomic_store_explicit(&heap->remote_frees_pending, 0, memory_order_relaxed);
    jyt_small_take_delayed(heap, self);
    if (heap->available[c]) {
      page = heap->available[c];
      jyt_small_list_remove(&heap->available[c], page);
      jyt_small_collect(page);
    } else {
      pthread_mutex_lock(&jyt_small_lock);
      page = jyt_small_abandoned[c];
      int adopted = page != NULL;
      if (adopted) {
        jyt_small_list_remove(&jyt_small_abandoned[c], page);
        atomic_store_explicit(&page->abandoned, 0, memory_order_relaxed);
      } else {
        page = jyt_small_page_fresh_locked();
      }
      pthread_mutex_unlock(&jyt_small_lock);
      if (!page) return NULL;
      if (adopted) {
        jyt_small_page_own(heap, page, self); /* adopted: its blocks, and the frees made while it had no owner */
        jyt_small_collect(page);
      } else {
        page->free = NULL;
        page->bump = (char *)page + JYT_SMALL_PAGE_HEADER;
        page->end = (char *)page + JYT_SMALL_PAGE_BYTES;
        page->used = 0;
        page->cls = (uint8_t)c;
        atomic_store_explicit(&page->thread_free, NULL, memory_order_relaxed);
        atomic_store_explicit(&page->queued, 0, memory_order_relaxed);
        atomic_store_explicit(&page->remote_inflight, 0, memory_order_relaxed);
        atomic_store_explicit(&page->abandoned, 0, memory_order_relaxed);
        page->delayed_next = NULL;
        JYT_SMALL_POISON(page->bump, (size_t)(page->end - page->bump));
        jyt_small_page_own(heap, page, self);
      }
    }
    heap->current[c] = page;
    page->list = JYT_SMALL_LIST_CURRENT;
  }
  void *block = page->free;
  size_t size = jyt_small_class_bytes(c);
  if (block) {
    page->free = jyt_small_link(block);
  } else {
    if ((size_t)(page->end - page->bump) < size) return NULL;
    block = page->bump;
    page->bump += size;
  }
  page->used++;
  JYT_SMALL_UNPOISON(block, size);
  return block;
}

/* A local free that emptied the page or landed in a full one. */
__attribute__((noinline)) static void jyt_small_give_local_slow(JytSmallPage *page) {
  JytSmallHeap *heap = atomic_load_explicit(&page->heap, memory_order_relaxed);
  unsigned int c = page->cls;
  if (page->list == JYT_SMALL_LIST_FULL) {
    jyt_small_list_remove(&heap->full[c], page);
    atomic_store_explicit(&page->full, 0, memory_order_relaxed);
    jyt_small_list_push(&heap->available[c], page, JYT_SMALL_LIST_AVAILABLE);
  }
  if (page->list != JYT_SMALL_LIST_CURRENT && jyt_small_page_idle(page)) {
    jyt_small_page_unlist(heap, page);
    jyt_small_page_retire(page);
  }
}

__attribute__((noinline)) static void jyt_small_give_remote(JytSmallPage *page, void *block) {
  /* The header stays valid while remote_inflight is up: the owner does not retire a page a free is touching. */
  atomic_fetch_add_explicit(&page->remote_inflight, 1, memory_order_seq_cst);
  JYT_SMALL_POISON(block, jyt_small_class_bytes(page->cls));
  void *head = atomic_load_explicit(&page->thread_free, memory_order_relaxed);
  do {
    jyt_small_set_link(block, head);
  } while (!atomic_compare_exchange_weak_explicit(&page->thread_free, &head, block, memory_order_seq_cst, memory_order_relaxed));
  if ((head == NULL || atomic_load_explicit(&page->full, memory_order_seq_cst)) &&
      !atomic_exchange_explicit(&page->queued, 1, memory_order_acq_rel)) {
    JytSmallHeap *heap = atomic_load_explicit(&page->heap, memory_order_acquire);
    if (heap && !atomic_load_explicit(&heap->releasing, memory_order_seq_cst)) {
      JytSmallPage *top = atomic_load_explicit(&heap->delayed, memory_order_relaxed);
      do {
        page->delayed_next = top;
      } while (!atomic_compare_exchange_weak_explicit(&heap->delayed, &top, page, memory_order_release, memory_order_relaxed));
      atomic_fetch_add_explicit(&heap->remote_frees_pending, 1, memory_order_relaxed);
    } else {
      atomic_store_explicit(&page->queued, 0, memory_order_release);
    }
  } else {
    JytSmallHeap *heap = atomic_load_explicit(&page->heap, memory_order_acquire);
    if (heap && !atomic_load_explicit(&heap->releasing, memory_order_relaxed)) {
      atomic_fetch_add_explicit(&heap->remote_frees_pending, 1, memory_order_relaxed);
    }
  }
  /* A page whose thread has ended has no owner to collect it: the free that leaves it empty retires it. The
   * check runs under the lock that guards abandoned pages, and the in-flight count drops inside it, so exactly
   * one free -- the last to leave -- can see the page empty and quiet. */
  if (atomic_load_explicit(&page->owner, memory_order_seq_cst) == 0) {
    pthread_mutex_lock(&jyt_small_lock);
    if (atomic_load_explicit(&page->abandoned, memory_order_relaxed)) {
      jyt_small_collect(page);
      int last = atomic_fetch_sub_explicit(&page->remote_inflight, 1, memory_order_acq_rel) == 1;
      if (last && page->used == 0 && atomic_load_explicit(&page->queued, memory_order_acquire) == 0) {
        jyt_small_list_remove(&jyt_small_abandoned[page->cls], page);
        jyt_small_page_retire_locked(page);
      }
      pthread_mutex_unlock(&jyt_small_lock);
      return;
    }
    pthread_mutex_unlock(&jyt_small_lock);
  }
  atomic_fetch_sub_explicit(&page->remote_inflight, 1, memory_order_seq_cst);
  /* The owner may have ended between the owner check above and the drop just made: if this free was still in
   * flight when the ending thread looked, the page was abandoned rather than retired, perhaps already empty.
   * Look again; under the lock the abandonment is complete, so an empty abandoned page is retired here. The
   * header stays mapped for ever, and the abandoned flag is only trusted under the lock. */
  if (atomic_load_explicit(&page->owner, memory_order_seq_cst) == 0) {
    pthread_mutex_lock(&jyt_small_lock);
    if (atomic_load_explicit(&page->abandoned, memory_order_relaxed)) {
      jyt_small_collect(page);
      if (jyt_small_page_idle(page)) {
        jyt_small_list_remove(&jyt_small_abandoned[page->cls], page);
        jyt_small_page_retire_locked(page);
      }
    }
    pthread_mutex_unlock(&jyt_small_lock);
  }
}

/* Give back a block from jyt_small_take (or any malloc block, which is freed). `bytes` is what the caller
 * asked for; a page knows its own class, so a block whose layout changed class since (a record unshaped in
 * place) needs nothing from the caller. */
JYT_RT_INTERNAL void jyt_small_give(void *block, size_t bytes) {
  (void)bytes;
  if (!block) return;
  JytSmallPage *page = jyt_small_page_of(block);
  if (!page) { free(block); return; }
#ifdef JYT_SMALL_ASAN
  if (__asan_address_is_poisoned(block)) {
    fprintf(stderr, "hey: small block %p freed twice\n", block);
    abort();
  }
#endif
  JytBoxPool *pool = jyt_box_pool_current(0);
  uintptr_t self_id = (pool && pool->self_id) ? pool->self_id : (uintptr_t)pthread_self();
  if (atomic_load_explicit(&page->owner, memory_order_relaxed) == self_id) {
    JYT_SMALL_POISON(block, jyt_small_class_bytes(page->cls));
    jyt_small_set_link(block, page->free);
    page->free = block;
    JytSmallHeap *heap = atomic_load_explicit(&page->heap, memory_order_relaxed);
    if (--page->used == 0 || page->list == JYT_SMALL_LIST_FULL) jyt_small_give_local_slow(page);
    if (heap && __builtin_expect(atomic_load_explicit(&heap->remote_frees_pending, memory_order_relaxed) >= JYT_SMALL_REMOTE_SWEEP_THRESHOLD, 0)) {
      jyt_small_drain_remote(heap);
    }
    return;
  }
  jyt_small_give_remote(page, block);
}

/* Whether BLOCK came from a small page (and so must not be passed to free or realloc). */
static int jyt_small_owns(const void *block) { return jyt_small_page_of(block) != NULL; }

/* Abandoned pages that became empty without a free noticing (a free that raced the abandonment) leave now. */
static void jyt_small_sweep_abandoned_locked(void) {
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
    JytSmallPage *page = jyt_small_abandoned[c];
    while (page) {
      JytSmallPage *next = page->next;
      jyt_small_collect(page);
      if (jyt_small_page_idle(page)) {
        jyt_small_list_remove(&jyt_small_abandoned[c], page);
        jyt_small_page_retire_locked(page);
      }
      page = next;
    }
  }
}

/* The thread is ending (or the runtime shutting down). First no remote free may still be about to queue one of
 * this heap's pages: the full flags drop, every in-flight remote free is waited out, and the delayed stack is
 * emptied, so no page stays queued on a heap with no owner. Then, under the lock, each page drops its owner
 * and either leaves (empty) or is abandoned; a free arriving later finds owner 0 and settles it there. */
static void jyt_small_heap_release(JytSmallHeap *heap) {
  if (!heap) return;
  uintptr_t self = (uintptr_t)pthread_self();
  atomic_store_explicit(&heap->releasing, 1, memory_order_seq_cst);
  for (int pass = 0; pass < 2; pass++) {
    for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
      JytSmallPage *lists[3] = {heap->current[c] == &jyt_small_empty_page ? NULL : heap->current[c], heap->available[c], heap->full[c]};
      for (int l = 0; l < 3; l++) {
        for (JytSmallPage *page = lists[l]; page; page = l == 0 ? NULL : page->next) {
          if (pass == 0) atomic_store_explicit(&page->full, 0, memory_order_seq_cst);
          else while (atomic_load_explicit(&page->remote_inflight, memory_order_seq_cst)) sched_yield();
        }
      }
    }
  }
  jyt_small_take_delayed(heap, self);
  atomic_store_explicit(&heap->remote_frees_pending, 0, memory_order_relaxed);
  pthread_mutex_lock(&jyt_small_lock);
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
    JytSmallPage *lists[3] = {heap->current[c] == &jyt_small_empty_page ? NULL : heap->current[c], heap->available[c], heap->full[c]};
    heap->current[c] = &jyt_small_empty_page;
    heap->available[c] = heap->full[c] = NULL;
    for (int l = 0; l < 3; l++) {
      JytSmallPage *page = lists[l];
      while (page) {
        JytSmallPage *next = l == 0 ? NULL : page->next;
        page->list = JYT_SMALL_LIST_NONE;
        atomic_store_explicit(&page->heap, NULL, memory_order_release);
        atomic_store_explicit(&page->owner, 0, memory_order_seq_cst);
        jyt_small_collect(page);
        if (jyt_small_page_idle(page)) {
          jyt_small_page_retire_locked(page);
        } else {
          jyt_small_list_push(&jyt_small_abandoned[c], page, JYT_SMALL_LIST_NONE);
          atomic_store_explicit(&page->abandoned, 1, memory_order_relaxed);
        }
        page = next;
      }
    }
  }
  jyt_small_sweep_abandoned_locked();
  /* A thread ending gives back what waits to be returned, so nothing stays resident for threads that are gone. */
  if (jyt_small_returning_count) jyt_small_return_batch_locked();
  heap->next_free = jyt_small_free_heaps;
  jyt_small_free_heaps = heap;
  pthread_mutex_unlock(&jyt_small_lock);
}

#if !defined(_WIN32)
typedef void (*JytMiProcessInfoFn)(size_t *, size_t *, size_t *, size_t *, size_t *, size_t *, size_t *, size_t *);
typedef void (*JytMiCollectFn)(bool);

static pthread_once_t jyt_alloc_dlsym_once = PTHREAD_ONCE_INIT;
static JytMiProcessInfoFn jyt_mi_process_info_fn = NULL;
static JytMiCollectFn jyt_mi_collect_fn = NULL;

static void jyt_alloc_dlsym_init(void) {
  jyt_mi_process_info_fn = (JytMiProcessInfoFn)dlsym(RTLD_DEFAULT, "mi_process_info");
  jyt_mi_collect_fn = (JytMiCollectFn)dlsym(RTLD_DEFAULT, "mi_collect");
}
#endif

JYT_RT_INTERNAL void jyt_alloc_selflog_snapshot(JytAllocSelflog *out) {
  if (!out) return;
  memset(out, 0, sizeof(*out));
  pthread_mutex_lock(&jyt_small_lock);
  out->small_pages_mapped = atomic_load_explicit(&jyt_small_pages_mapped, memory_order_relaxed);
  out->small_pool_pages = jyt_small_pool_count + jyt_small_returning_count;
  out->small_return_calls = jyt_small_return_calls + atomic_load_explicit(&jyt_arena_return_calls, memory_order_relaxed);
  pthread_mutex_unlock(&jyt_small_lock);
#if !defined(_WIN32)
  pthread_once(&jyt_alloc_dlsym_once, jyt_alloc_dlsym_init);
  if (jyt_mi_process_info_fn) {
    size_t committed = 0, peak_commit = 0;
    jyt_mi_process_info_fn(NULL, NULL, NULL, NULL, NULL, &committed, &peak_commit, NULL);
    out->has_mimalloc = 1;
    out->mi_committed_bytes = committed;
    out->mi_reserved_bytes = peak_commit;
  }
#endif
}

JYT_RT_INTERNAL void jyt_thread_idle_collect(void) {
  JytBoxPool *pool = jyt_box_pool_current(0);
  if (pool && pool != &jyt_box_pool_ended) {
    while (pool->count > 64 && pool->head) {
      JytValue *next = (JytValue *)(void *)pool->head->as.array_value;
      jyt_small_give(pool->head, sizeof(JytValue));
      pool->head = next;
      pool->count--;
    }
    JytSmallHeap *heap = pool->small_heap;
    if (heap) {
      uintptr_t self = (uintptr_t)pthread_self();
      atomic_store_explicit(&heap->remote_frees_pending, 0, memory_order_relaxed);
      jyt_small_take_delayed(heap, self);
      for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
        JytSmallPage *page = heap->full[c];
        while (page) {
          JytSmallPage *next = page->next;
          if (atomic_load_explicit(&page->thread_free, memory_order_acquire) != NULL) jyt_small_collect(page);
          if (page->free || jyt_small_page_idle(page)) {
            jyt_small_list_remove(&heap->full[c], page);
            atomic_store_explicit(&page->full, 0, memory_order_seq_cst);
            if (atomic_load_explicit(&page->thread_free, memory_order_seq_cst) != NULL) jyt_small_collect(page);
            if (jyt_small_page_idle(page)) jyt_small_page_retire(page);
            else jyt_small_list_push(&heap->available[c], page, JYT_SMALL_LIST_AVAILABLE);
          }
          page = next;
        }
        page = heap->available[c];
        while (page) {
          JytSmallPage *next = page->next;
          if (atomic_load_explicit(&page->thread_free, memory_order_acquire) != NULL) jyt_small_collect(page);
          if (jyt_small_page_idle(page)) {
            jyt_small_list_remove(&heap->available[c], page);
            jyt_small_page_retire(page);
          }
          page = next;
        }
        JytSmallPage *cur = heap->current[c];
        if (cur != &jyt_small_empty_page) {
          if (atomic_load_explicit(&cur->thread_free, memory_order_acquire) != NULL) jyt_small_collect(cur);
          if (jyt_small_page_idle(cur)) {
            jyt_small_page_unlist(heap, cur);
            jyt_small_page_retire(cur);
          }
        }
      }
      pthread_mutex_lock(&jyt_small_lock);
      jyt_small_sweep_abandoned_locked();
      if (jyt_small_returning_count > 0) jyt_small_return_batch_locked();
      pthread_mutex_unlock(&jyt_small_lock);
    }
    if (!pool->arena.active) jyt_tls_arena_drain(&pool->arena);
  }
#if !defined(_WIN32)
  pthread_once(&jyt_alloc_dlsym_once, jyt_alloc_dlsym_init);
  if (jyt_mi_collect_fn) jyt_mi_collect_fn(false);
#endif
}

/* A bare box_refs bump from a second thread: the unsynchronised write is the isolation violation this hook plants. */
JYT_RT_INTERNAL void jyt_box_isolation_violation_touch(void) {
  JytValue *box = jyt_box_isolation_violation_box;
  if (!box) return;
  box->box_refs++;
}

/* The clone predicate, in ONE place, so the falsification hook has exactly one site to perturb */
JYT_RT_INTERNAL int jyt_string_clone_is_bump(void) {
#ifdef JYT_RUNTIME_TEST_HOOKS
  if (jyt_rc_string_force_copy) return 0;  /* falsification: always deep copy */
#else
  (void)jyt_rc_string_force_copy;
#endif
  return 1;
}

/* Value-semantics falsification hook and the acyclicity invariant are declared in jyt_rt_internal.h. */

JYT_RT_INTERNAL void jyt_alloc_stats_add(_Atomic unsigned long long *field, unsigned long long amount) {
  /* Lock-free relaxed fetch-add: these counters never gate correctness, so only RMW atomicity is required */
  atomic_fetch_add_explicit(field, amount, memory_order_relaxed);
}

/* Shard ids are recycled at thread exit; the destructor returns the ID but NOT the counts, so no count is lost */
static void jyt_alloc_shard_return(void *pointer) {
  JytAllocShard *shard = (JytAllocShard *)pointer;
  jyt_alloc_shard_tls = NULL;
  if (!shard || shard == &jyt_alloc_shard0) return;
  JytAllocShard *extra = atomic_load_explicit(&jyt_alloc_shards_extra, memory_order_acquire);
  if (!extra) return;
  size_t index = (size_t)(shard - extra) + 1u;
  pthread_mutex_lock(&jyt_alloc_shard_mutex);
  if (jyt_alloc_shard_free_count < JYT_ALLOC_SHARD_COUNT) {
    jyt_alloc_shard_free[jyt_alloc_shard_free_count++] = index;
  }
  pthread_mutex_unlock(&jyt_alloc_shard_mutex);
}

static void jyt_alloc_shard_key_init(void) {
  if (pthread_key_create(&jyt_alloc_shard_key, jyt_alloc_shard_return) == 0) __atomic_store_n(&jyt_alloc_shard_key_ready, 1, __ATOMIC_RELEASE);
}

JYT_RT_INTERNAL JytAllocShard *jyt_alloc_shard_acquire(void) {
  pthread_once(&jyt_alloc_shard_once, jyt_alloc_shard_key_init);
  size_t index = 0;  /* shared fallback when the pool is exhausted */
  JytAllocShard *extra = NULL;
  pthread_mutex_lock(&jyt_alloc_shard_mutex);
  if (jyt_alloc_shard_free_count > 0) index = jyt_alloc_shard_free[--jyt_alloc_shard_free_count];
  else if (jyt_alloc_shard_next < JYT_ALLOC_SHARD_COUNT) index = jyt_alloc_shard_next++;
  if (index > 0) {
    extra = atomic_load_explicit(&jyt_alloc_shards_extra, memory_order_relaxed);
    if (!extra) {
      void *mem = NULL;
      size_t bytes = (JYT_ALLOC_SHARD_COUNT - 1u) * sizeof(JytAllocShard);
      if (posix_memalign(&mem, JYT_ALLOC_SHARD_LINE, bytes) == 0 && mem) {
        memset(mem, 0, bytes);
        extra = (JytAllocShard *)mem;
        atomic_store_explicit(&jyt_alloc_shards_extra, extra, memory_order_release);
      } else {
        index = 0;
      }
    }
  }
  pthread_mutex_unlock(&jyt_alloc_shard_mutex);
  JytAllocShard *shard = (index > 0 && extra) ? &extra[index - 1u] : &jyt_alloc_shard0;
  jyt_alloc_shard_tls = shard;
  /* The shared fallback is bound too, so an exhausted pool does not send this thread back through the mutex on
   * every bump; the destructor ignores it. */
  if (__atomic_load_n(&jyt_alloc_shard_key_ready, __ATOMIC_ACQUIRE)) pthread_setspecific(jyt_alloc_shard_key, shard);
  return shard;
}

/* Bind this thread's shard up front so the first hot-loop bump does not pay the mutex; gated, since with stats off it would only burn shard ids */
JYT_RT_INTERNAL void jyt_alloc_shard_bind_thread(void) {
  if (!jyt_alloc_stats_enabled) return;
  (void)jyt_alloc_shard_local();
}


JYT_RT_INTERNAL char *jyt_strdup(const char *value) {
  if (!value) value = "";
  size_t len = strlen(value);
  char *copy = (char *)malloc(len + 1);
  if (!copy) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  memcpy(copy, value, len + 1);
  jyt_alloc_note_strdup(len + 1);
  return copy;
}

JYT_RT_INTERNAL void *jyt_xmalloc(size_t size) {
  void *ptr = malloc(size);
  if (!ptr) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  jyt_alloc_note_xmalloc(size);
  return ptr;
}

/* A realloc is counted as an xmalloc call on purpose: xmalloc_calls is the before/after evidence for representation changes */
JYT_RT_INTERNAL void *jyt_xrealloc(void *ptr, size_t size) {
  void *grown = realloc(ptr, size);
  if (!grown) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  jyt_alloc_note_xmalloc(size);
  return grown;
}

JYT_RT_INTERNAL int jyt_hex_nibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return 10 + c - 'a';
  if (c >= 'A' && c <= 'F') return 10 + c - 'A';
  return -1;
}

JYT_RT_INTERNAL char *jyt_bytes_to_hex(const unsigned char *data, size_t length) {
  static const char digits[] = "0123456789abcdef";
  char *out = (char *)jyt_xmalloc(length * 2 + 1);
  for (size_t i = 0; i < length; i++) {
    out[i * 2] = digits[(data[i] >> 4) & 0x0f];
    out[i * 2 + 1] = digits[data[i] & 0x0f];
  }
  out[length * 2] = '\0';
  return out;
}

JYT_RT_INTERNAL int jyt_bytes_are_utf8(const unsigned char *data, size_t length) {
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

JYT_RT_INTERNAL unsigned long long jyt_now_ns(void) {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return ((unsigned long long)ts.tv_sec * 1000000000ULL) + (unsigned long long)ts.tv_nsec;
}

/* Result record constructors live in jyt_rt_containers.c (rt_containers). */

/* Result.error_with delegates to result_record_value in stdlib/Result.hey.
 * Code and message are ordinary values; neither is a C-string constraint. */

/* Under AddressSanitizer a pooled slab is poisoned and only carved bytes are unpoisoned, so any read or write
 * of region memory after its region returned it is reported. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer)
#define JYT_REGION_ASAN 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__)
#define JYT_REGION_ASAN 1
#endif
#ifdef JYT_REGION_ASAN
#include <sanitizer/asan_interface.h>
#define JYT_REGION_POISON(at, bytes) ASAN_POISON_MEMORY_REGION((at), (bytes))
#define JYT_REGION_UNPOISON(at, bytes) ASAN_UNPOISON_MEMORY_REGION((at), (bytes))
#else
#define JYT_REGION_POISON(at, bytes) ((void)(at), (void)(bytes))
#define JYT_REGION_UNPOISON(at, bytes) ((void)(at), (void)(bytes))
#endif

/* Two-level bitmap over 2 MiB granules in a 48-bit address space (4096 top slots -> 32768-granule leaf bitmaps).
 * Any box cell carved inside a Zero-RC arena is recognized in O(1) without touching box_refs or walking slabs. */
#define JYT_ARENA_MAP_SLOTS ((size_t)1 << 12)
static _Atomic(_Atomic(atomic_uchar *) *) jyt_arena_map = NULL;
static _Thread_local JytTlsArena jyt_tls_arena_fallback;
static atomic_ullong jyt_region_stat_opened;
static atomic_ullong jyt_region_stat_outlived;
static atomic_ullong jyt_region_stat_objects;

static int jyt_arena_map_mark(const void *base, size_t bytes, int on) {
  _Atomic(atomic_uchar *) *table = atomic_load_explicit(&jyt_arena_map, memory_order_acquire);
  if (!table) {
    if (!on) return 1;
    _Atomic(atomic_uchar *) *fresh_table = (_Atomic(atomic_uchar *) *)calloc(JYT_ARENA_MAP_SLOTS, sizeof(_Atomic(atomic_uchar *)));
    if (!fresh_table) return 0;
    _Atomic(atomic_uchar *) *expected_table = NULL;
    if (atomic_compare_exchange_strong_explicit(&jyt_arena_map, &expected_table, fresh_table, memory_order_acq_rel, memory_order_acquire)) table = fresh_table;
    else { free(fresh_table); table = expected_table; }
  }
  uintptr_t addr = (uintptr_t)base;
  size_t count = bytes >> JYT_REGION_CHUNK_SHIFT;
  for (size_t i = 0; i < count; i++, addr += JYT_REGION_CHUNK_BYTES) {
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
    uintptr_t granule = (addr >> JYT_REGION_CHUNK_SHIFT) & 0x7fffu;
    unsigned char mask = (unsigned char)(1u << (granule & 7u));
    if (on) atomic_fetch_or_explicit(&bits[granule >> 3], mask, memory_order_release);
    else atomic_fetch_and_explicit(&bits[granule >> 3], (unsigned char)~mask, memory_order_release);
  }
  return 1;
}

JYT_RT_INTERNAL int jyt_region_owns_box_cell(const void *box) {
  if (!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED) || !box) return 0;
  _Atomic(atomic_uchar *) *table = atomic_load_explicit(&jyt_arena_map, memory_order_acquire);
  if (!table) return 0;
  uintptr_t addr = (uintptr_t)box;
  if (addr >> 48) return 0;
  const atomic_uchar *bits = atomic_load_explicit(&table[addr >> 36], memory_order_acquire);
  if (!bits) return 0;
  uintptr_t granule = (addr >> JYT_REGION_CHUNK_SHIFT) & 0x7fffu;
  return ((atomic_load_explicit(&bits[granule >> 3], memory_order_relaxed) >> (granule & 7u)) & 1u) != 0;
}

__attribute__((noinline)) static JytTlsArena *jyt_tls_arena_fallback_ptr(void) {
  return &jyt_tls_arena_fallback;
}

static inline JytTlsArena *jyt_tls_arena_get(int create) {
  JytBoxPool *pool = jyt_box_pool_current(create);
  if (__builtin_expect(pool != NULL && pool != &jyt_box_pool_ended, 1)) return &pool->arena;
  return create || __atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED) ? jyt_tls_arena_fallback_ptr() : NULL;
}

static inline JytRegion *jyt_region_current(void) {
  if (!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED)) return NULL;
  JytTlsArena *arena = jyt_tls_arena_get(0);
  return arena ? arena->active : NULL;
}

JYT_RT_INTERNAL void *jyt_region_current_ptr(void) {
  return jyt_region_current();
}

JYT_RT_INTERNAL void *jyt_region_current_opaque(void) {
  return jyt_region_current();
}

static JytArenaSlab *jyt_arena_slab_map(JytTlsArena *arena, size_t size) {
  if (arena && size == JYT_REGION_CHUNK_BYTES && arena->pool_head) {
    JytArenaSlab *pooled = arena->pool_head;
    JYT_REGION_UNPOISON(pooled, JYT_REGION_CHUNK_HEADER);
    arena->pool_head = pooled->next;
    arena->pool_count--;
    pooled->next = NULL;
    return pooled;
  }
  size_t span = size + JYT_REGION_CHUNK_BYTES;
  unsigned char *raw = (unsigned char *)mmap(NULL, span, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
  if (raw == MAP_FAILED) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  uintptr_t start = ((uintptr_t)raw + JYT_REGION_CHUNK_BYTES - 1) & ~(uintptr_t)(JYT_REGION_CHUNK_BYTES - 1);
  size_t before = (size_t)(start - (uintptr_t)raw);
  size_t after = span - before - size;
  if (before) munmap(raw, before);
  if (after) munmap((unsigned char *)start + size, after);
  if (!jyt_arena_map_mark((void *)start, size, 1)) {
    munmap((void *)start, size);
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  JYT_REGION_POISON((unsigned char *)start + JYT_REGION_CHUNK_HEADER, size - JYT_REGION_CHUNK_HEADER);
  return (JytArenaSlab *)start;
}

static void jyt_arena_slab_init_owned(JytArenaSlab *slab, JytTlsArena *arena, size_t size, size_t watermark) {
  __atomic_store_n(&slab->owner_id, (uintptr_t)arena, __ATOMIC_RELAXED);
  slab->next = NULL;
  slab->size = size;
  slab->used = JYT_REGION_CHUNK_HEADER;
  slab->zero_rc_watermark = watermark;
  slab->local_live = 0;
  atomic_init(&slab->pin_state, JYT_SLAB_OWNED_BIAS);
  slab->open_scopes = 0;
  slab->has_outlived = 0;
}

static void jyt_arena_slab_release_mapped(JytArenaSlab *slab) {
  jyt_arena_map_mark(slab, slab->size, 0);
  munmap(slab, slab->size);
  atomic_fetch_add_explicit(&jyt_arena_return_calls, 1, memory_order_relaxed);
}

static void jyt_arena_slab_recycle(JytTlsArena *arena, JytArenaSlab *slab) {
  if (arena && slab->size == JYT_REGION_CHUNK_BYTES && arena->pool_count < JYT_REGION_POOL_CHUNKS) {
    if (slab->used > JYT_REGION_CHUNK_HEADER) {
      JYT_REGION_POISON((unsigned char *)slab + JYT_REGION_CHUNK_HEADER, slab->used - JYT_REGION_CHUNK_HEADER);
    }
    __atomic_store_n(&slab->owner_id, 0, __ATOMIC_RELAXED);
    slab->next = arena->pool_head;
    arena->pool_head = slab;
    arena->pool_count++;
    return;
  }
  jyt_arena_slab_release_mapped(slab);
}

static inline size_t jyt_arena_slab_live_count(JytArenaSlab *slab) {
  uint64_t st = atomic_load_explicit(&slab->pin_state, memory_order_acquire);
  uint64_t rem = JYT_SLAB_OWNED_BIAS - st;
  return slab->local_live > rem ? slab->local_live - (size_t)rem : 0;
}

static void jyt_arena_slab_detach(JytArenaSlab *slab) {
  __atomic_store_n(&slab->owner_id, 0, __ATOMIC_RELEASE);
  uint64_t delta = JYT_SLAB_OWNED_BIAS - (uint64_t)slab->local_live;
  if (atomic_fetch_sub_explicit(&slab->pin_state, delta, memory_order_acq_rel) == delta) {
    jyt_arena_slab_release_mapped(slab);
  }
}

__attribute__((noinline)) static void *jyt_region_carve_slow(JytTlsArena *arena, size_t aligned, int track_live) {
  JytRegion *region = arena->active;
  if (!region) return NULL;
  if (aligned + JYT_REGION_CHUNK_HEADER > JYT_REGION_CHUNK_BYTES) {
    size_t size = (aligned + JYT_REGION_CHUNK_HEADER + JYT_REGION_CHUNK_BYTES - 1) & ~(JYT_REGION_CHUNK_BYTES - 1);
    JytArenaSlab *own = jyt_arena_slab_map(arena, size);
    jyt_arena_slab_init_owned(own, arena, size, arena->zero_rc_depth > 0 ? JYT_REGION_CHUNK_HEADER : SIZE_MAX);
    own->used = JYT_REGION_CHUNK_HEADER + aligned;
    own->next = region->oversize;
    region->oversize = own;
    if (track_live && arena->zero_rc_depth == 0) own->local_live = 1;
    void *at = (unsigned char *)own + JYT_REGION_CHUNK_HEADER;
    JYT_REGION_UNPOISON(at, aligned);
    if (__builtin_expect(jyt_region_stats_enabled, 0) && track_live) {
      atomic_fetch_add_explicit(&jyt_region_stat_objects, 1, memory_order_relaxed);
    }
    return at;
  }
  JytArenaSlab *fresh = jyt_arena_slab_map(arena, JYT_REGION_CHUNK_BYTES);
  jyt_arena_slab_init_owned(fresh, arena, JYT_REGION_CHUNK_BYTES,
                            arena->zero_rc_depth > 0 ? JYT_REGION_CHUNK_HEADER : SIZE_MAX);
  fresh->next = arena->head_slab;
  arena->head_slab = fresh;
  void *at = (unsigned char *)fresh + JYT_REGION_CHUNK_HEADER;
  fresh->used = JYT_REGION_CHUNK_HEADER + aligned;
  if (track_live && arena->zero_rc_depth == 0) fresh->local_live = 1;
  JYT_REGION_UNPOISON(at, aligned);
  if (__builtin_expect(jyt_region_stats_enabled, 0) && track_live) {
    atomic_fetch_add_explicit(&jyt_region_stat_objects, 1, memory_order_relaxed);
  }
  return at;
}

JYT_RT_INTERNAL void *jyt_region_carve_object(size_t bytes) {
  if (!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED)) return NULL;
  JytTlsArena *arena = jyt_tls_arena_get(0);
  if (!arena || !arena->active) return NULL;
  size_t aligned = (bytes + 15u) & ~(size_t)15u;
  JytArenaSlab *slab = arena->head_slab;
  if (__builtin_expect(slab != NULL && slab->size - slab->used >= aligned, 1)) {
    void *at = (unsigned char *)slab + slab->used;
    slab->used += aligned;
    if (arena->zero_rc_depth == 0) {
      slab->local_live++;
      if (arena->active->saved_slab == slab) arena->active->frame_live++;
    }
    JYT_REGION_UNPOISON(at, aligned);
    if (__builtin_expect(jyt_region_stats_enabled, 0)) {
      atomic_fetch_add_explicit(&jyt_region_stat_objects, 1, memory_order_relaxed);
    }
    return at;
  }
  return jyt_region_carve_slow(arena, aligned, 1);
}

/* Carve an untracked auxiliary backing buffer (entries, hash index, array storage) for OWNER_HDR when OWNER_HDR
 * belongs to the currently active arena. In RC-tracked scopes, carves from OWNER_HDR's own 2 MiB slab so if
 * OWNER_HDR outlives jyt_region_pop its auxiliary buffer stays mapped with it; in Zero-RC scopes, carves from
 * head_slab (and overflows seamlessly). Returns NULL when heap fallback should be used. */
JYT_RT_INTERNAL void *jyt_region_carve_aux_for(const void *owner_hdr, size_t bytes) {
  if (!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED) || !owner_hdr) return NULL;
  JytTlsArena *arena = jyt_tls_arena_get(0);
  if (!arena || !arena->active) return NULL;
  if (!jyt_region_owns_box_cell(owner_hdr)) return NULL;
  size_t aligned = (bytes + 15u) & ~(size_t)15u;
  if (arena->zero_rc_depth > 0) {
    JytArenaSlab *slab = arena->head_slab;
    if (__builtin_expect(slab != NULL && slab->size - slab->used >= aligned, 1)) {
      void *at = (unsigned char *)slab + slab->used;
      slab->used += aligned;
      JYT_REGION_UNPOISON(at, aligned);
      return at;
    }
    return jyt_region_carve_slow(arena, aligned, 0);
  }
  if (aligned > 1024u) return NULL;
  JytArenaSlab *owner_slab = (JytArenaSlab *)((uintptr_t)owner_hdr & ~(uintptr_t)(JYT_REGION_CHUNK_BYTES - 1));
  if (__atomic_load_n(&owner_slab->owner_id, __ATOMIC_RELAXED) != (uintptr_t)arena) return NULL;
  if (owner_slab->size - owner_slab->used < aligned) return NULL;
  void *at = (unsigned char *)owner_slab + owner_slab->used;
  owner_slab->used += aligned;
  JYT_REGION_UNPOISON(at, aligned);
  return at;
}

static inline void jyt_hot_tls_sync_zrc(JytTlsArena *arena) {
  jyt_hot_tls.zero_rc_arena = (arena && arena->zero_rc_depth > 0 && arena->active) ? (void *)arena : NULL;
}

/* Carve a 32-byte JytValue box cell directly from the active Zero-RC arena slab; NULL when not in Zero-RC mode. */
JYT_RT_INTERNAL void *jyt_region_carve_zero_rc_box(void) {
  if (__builtin_expect(!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED), 1)) return NULL;
  JytTlsArena *arena = (JytTlsArena *)jyt_hot_tls.zero_rc_arena;
  if (__builtin_expect(!arena, 1)) return NULL;
  size_t aligned = (sizeof(JytValue) + 15u) & ~(size_t)15u;
  JytArenaSlab *slab = arena->head_slab;
  if (__builtin_expect(slab != NULL && slab->size - slab->used >= aligned, 1)) {
    void *at = (unsigned char *)slab + slab->used;
    slab->used += aligned;
    JYT_REGION_UNPOISON(at, aligned);
    return at;
  }
  return jyt_region_carve_slow(arena, aligned, 0);
}

/* Single-bump Zero-RC carve for a fused object+box pair; also outputs the slab pointer for O(1) child-box checks. */
JYT_RT_INTERNAL void *jyt_region_carve_arena_zrc(void *arena_ptr, size_t aligned_bytes, void **out_slab, size_t *out_slab_size) {
  JytTlsArena *arena = (JytTlsArena *)arena_ptr;
  if (__builtin_expect(!arena, 0)) return NULL;
  JytArenaSlab *slab = arena->head_slab;
  if (__builtin_expect(slab != NULL && slab->size - slab->used >= aligned_bytes, 1)) {
    void *at = (unsigned char *)slab + slab->used;
    slab->used += aligned_bytes;
    JYT_REGION_UNPOISON(at, aligned_bytes);
    if (out_slab) *out_slab = slab;
    if (out_slab_size) *out_slab_size = slab->size;
    if (__builtin_expect(jyt_region_stats_enabled, 0)) {
      atomic_fetch_add_explicit(&jyt_region_stat_objects, 1, memory_order_relaxed);
    }
    return at;
  }
  void *at = jyt_region_carve_slow(arena, aligned_bytes, 1);
  if (out_slab) *out_slab = arena->head_slab;
  if (out_slab_size) *out_slab_size = arena->head_slab ? arena->head_slab->size : 0u;
  return at;
}

JYT_RT_INTERNAL void *jyt_region_carve_zero_rc_bytes(size_t aligned_bytes, void **out_slab, size_t *out_slab_size) {
  return jyt_region_carve_arena_zrc(jyt_hot_tls.zero_rc_arena, aligned_bytes, out_slab, out_slab_size);
}

JYT_RT_INTERNAL void jyt_region_object_died(const void *object) {
  JytArenaSlab *slab = (JytArenaSlab *)((uintptr_t)object & ~(uintptr_t)(JYT_REGION_CHUNK_BYTES - 1));
  uintptr_t owner = __atomic_load_n(&slab->owner_id, __ATOMIC_ACQUIRE);
  if (__builtin_expect(owner != 0, 1)) {
    JytTlsArena *arena = jyt_tls_arena_get(0);
    if (__builtin_expect((uintptr_t)arena == owner, 1)) {
      size_t off = (size_t)((const unsigned char *)object - (const unsigned char *)slab);
      if (off >= slab->zero_rc_watermark) return;
      slab->local_live--;
      for (JytRegion *r = arena->active; r; r = r->previous) {
        if (r->saved_slab == slab && off >= r->saved_used) {
          if (r->frame_live > 0) r->frame_live--;
          break;
        }
      }
      return;
    }
  }
  if (atomic_fetch_sub_explicit(&slab->pin_state, 1, memory_order_acq_rel) == 1) {
    jyt_arena_slab_release_mapped(slab);
  }
}

static void *jyt_region_push_impl(int count_stats) {
  if (!jyt_tls_arena_drain_hook) {
    jyt_tls_arena_drain_hook = jyt_tls_arena_drain;
    jyt_rt_register_shutdown_hook(jyt_arena_shutdown, 95);
  }
  if (!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED)) {
    __atomic_store_n(&jyt_regions_ever_opened, 1, __ATOMIC_RELAXED);
  }
  JytTlsArena *arena = jyt_tls_arena_get(1);
  JytArenaSlab *slab = arena->head_slab;
  if (__builtin_expect(slab == NULL, 0)) {
    slab = jyt_arena_slab_map(arena, JYT_REGION_CHUNK_BYTES);
    jyt_arena_slab_init_owned(slab, arena, JYT_REGION_CHUNK_BYTES, SIZE_MAX);
    arena->head_slab = slab;
  }
  JytRegion *frame = arena->free_frames;
  if (__builtin_expect(frame != NULL, 1)) {
    arena->free_frames = frame->previous;
    arena->free_frame_count--;
  } else {
    frame = (JytRegion *)malloc(sizeof(JytRegion));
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
  if (count_stats && __builtin_expect(jyt_region_stats_enabled, 0)) {
    atomic_fetch_add_explicit(&jyt_region_stat_opened, 1, memory_order_relaxed);
  }
  return frame;
}

static void jyt_region_pop_impl(void *opaque, int count_stats) {
  JytRegion *frame = (JytRegion *)opaque;
  if (!frame) return;
  JytTlsArena *arena = jyt_tls_arena_get(0);
  if (!arena || arena->active != frame) return;
  arena->active = frame->previous;
  if (frame->zero_rc) arena->zero_rc_depth--;
  jyt_hot_tls_sync_zrc(arena);

  int outlived_any = 0;
  JytArenaSlab *ov = frame->oversize;
  while (ov) {
    JytArenaSlab *next_ov = ov->next;
    ov->next = NULL;
    if (jyt_arena_slab_live_count(ov) == 0) {
      jyt_arena_slab_release_mapped(ov);
    } else {
      outlived_any = 1;
      jyt_arena_slab_detach(ov);
    }
    ov = next_ov;
  }

  while (arena->head_slab && arena->head_slab != frame->saved_slab) {
    JytArenaSlab *top = arena->head_slab;
    arena->head_slab = top->next;
    top->next = NULL;
    if (jyt_arena_slab_live_count(top) == 0 && !top->has_outlived) {
      jyt_arena_slab_recycle(arena, top);
    } else {
      outlived_any = 1;
      jyt_arena_slab_detach(top);
    }
  }

  JytArenaSlab *saved = frame->saved_slab;
  if (saved) {
    if (saved->open_scopes > 0) saved->open_scopes--;
    saved->zero_rc_watermark = frame->saved_watermark;
    uint64_t pin_now = atomic_load_explicit(&saved->pin_state, memory_order_acquire);
    uint64_t rem_now = JYT_SLAB_OWNED_BIAS - pin_now;
    size_t cur_live = saved->local_live > rem_now ? saved->local_live - (size_t)rem_now : 0;
    int no_frame_survivors = (frame->frame_live == 0) && (pin_now == frame->saved_pin_state || cur_live == 0);
    if (__builtin_expect(no_frame_survivors && !saved->has_outlived, 1)) {
      if (saved->used > frame->saved_used) {
        JYT_REGION_POISON((unsigned char *)saved + frame->saved_used, saved->used - frame->saved_used);
      }
      saved->used = frame->saved_used;
    } else {
      if (!no_frame_survivors) {
        outlived_any = 1;
        if (frame->frame_live > 0) {
          for (JytRegion *r = frame->previous; r; r = r->previous) {
            if (r->saved_slab == saved) {
              r->frame_live += frame->frame_live;
              break;
            }
          }
        }
      }
      if (saved->open_scopes == 0) {
        if (cur_live == 0) {
          if (saved->used > JYT_REGION_CHUNK_HEADER) {
            JYT_REGION_POISON((unsigned char *)saved + JYT_REGION_CHUNK_HEADER, saved->used - JYT_REGION_CHUNK_HEADER);
          }
          saved->used = JYT_REGION_CHUNK_HEADER;
          saved->local_live = 0;
          atomic_store_explicit(&saved->pin_state, JYT_SLAB_OWNED_BIAS, memory_order_relaxed);
          saved->has_outlived = 0;
        } else {
          arena->head_slab = saved->next;
          saved->next = NULL;
          jyt_arena_slab_detach(saved);
        }
      } else {
        saved->has_outlived = 1;
      }
    }
  }

  if (outlived_any && count_stats) {
    atomic_fetch_add_explicit(&jyt_region_stat_outlived, 1, memory_order_relaxed);
  }
  if (arena->frame_depth > 0) arena->frame_depth--;
  if (__builtin_expect(arena->free_frame_count < JYT_REGION_FREE_FRAME_CAP, 1)) {
    frame->previous = arena->free_frames;
    arena->free_frames = frame;
    arena->free_frame_count++;
  } else {
    free(frame);
  }
}

void *jyt_region_push(void) {
  return jyt_region_push_impl(1);
}

void jyt_region_pop(void *opaque) {
  jyt_region_pop_impl(opaque, 1);
}

__attribute__((noinline)) JYT_RT_INTERNAL void *jyt_region_push_turn(void) {
  return jyt_region_push_impl(0);
}

__attribute__((noinline)) JYT_RT_INTERNAL void jyt_region_pop_turn(void *opaque) {
  jyt_region_pop_impl(opaque, 0);
}

void jyt_region_mark_zero_rc(void *opaque) {
  JytRegion *frame = (JytRegion *)opaque;
  if (!frame || frame->zero_rc) return;
  JytTlsArena *arena = jyt_tls_arena_get(0);
  if (!arena || arena->active != frame) return;
  frame->zero_rc = 1;
  arena->zero_rc_depth++;
  if (!__atomic_load_n(&jyt_zero_rc_ever_opened, __ATOMIC_RELAXED)) {
    __atomic_store_n(&jyt_zero_rc_ever_opened, 1, __ATOMIC_RELAXED);
  }
  jyt_hot_tls_sync_zrc(arena);
  if (arena->head_slab && arena->head_slab->zero_rc_watermark == SIZE_MAX) {
    arena->head_slab->zero_rc_watermark = frame->saved_used;
  }
}

void *jyt_region_token_arena(void *opaque) {
  JytRegion *frame = (JytRegion *)opaque;
  return frame ? (void *)frame->arena : NULL;
}

__attribute__((noinline)) static void jyt_region_reset_mark_slow(JytTlsArena *arena, JytRegion *frame) {
  JytArenaSlab *ov = frame->oversize;
  frame->oversize = NULL;
  while (ov) {
    JytArenaSlab *next_ov = ov->next;
    ov->next = NULL;
    if (jyt_arena_slab_live_count(ov) == 0) jyt_arena_slab_release_mapped(ov);
    else jyt_arena_slab_detach(ov);
    ov = next_ov;
  }
  while (arena->head_slab && arena->head_slab != frame->saved_slab) {
    JytArenaSlab *top = arena->head_slab;
    arena->head_slab = top->next;
    top->next = NULL;
    if (jyt_arena_slab_live_count(top) == 0 && !top->has_outlived) jyt_arena_slab_recycle(arena, top);
    else jyt_arena_slab_detach(top);
  }
  JytArenaSlab *saved = frame->saved_slab;
  if (saved) {
    uint64_t pin_now = atomic_load_explicit(&saved->pin_state, memory_order_acquire);
    uint64_t rem_now = JYT_SLAB_OWNED_BIAS - pin_now;
    size_t cur_live = saved->local_live > rem_now ? saved->local_live - (size_t)rem_now : 0;
    int no_frame_survivors = (frame->frame_live == 0) && (pin_now == frame->saved_pin_state || cur_live == 0);
    if (no_frame_survivors && !saved->has_outlived) {
      if (saved->used > frame->saved_used) {
        JYT_REGION_POISON((unsigned char *)saved + frame->saved_used, saved->used - frame->saved_used);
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

void jyt_region_reset_mark(void *opaque) {
  JytRegion *frame = (JytRegion *)opaque;
  if (__builtin_expect(!frame, 0)) return;
  JytTlsArena *arena = frame->arena;
  if (__builtin_expect(!arena || arena->active != frame, 0)) return;
  JytArenaSlab *saved = frame->saved_slab;
  if (__builtin_expect(frame->oversize == NULL &&
                       arena->head_slab == saved &&
                       saved != NULL &&
                       frame->frame_live == 0 &&
                       !saved->has_outlived &&
                       atomic_load_explicit(&saved->pin_state, memory_order_relaxed) == frame->saved_pin_state, 1)) {
    if (saved->used > frame->saved_used) {
      JYT_REGION_POISON((unsigned char *)saved + frame->saved_used, saved->used - frame->saved_used);
      saved->used = frame->saved_used;
    }
    return;
  }
  jyt_region_reset_mark_slow(arena, frame);
}

__attribute__((noinline)) JYT_RT_INTERNAL void jyt_region_unwind_to(void *saved) {
  JytTlsArena *arena = jyt_tls_arena_get(0);
  if (!arena) return;
  while (arena->active && arena->active != (JytRegion *)saved) {
    jyt_region_pop_impl(arena->active, 0);
  }
}

JYT_RT_INTERNAL JytRegionSuspend jyt_region_suspend_begin(void) {
  JytRegionSuspend s = {NULL, 0};
  if (!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED)) return s;
  JytTlsArena *arena = jyt_tls_arena_get(0);
  if (!arena || !arena->active) return s;
  s.active = arena->active;
  s.zero_rc_depth = arena->zero_rc_depth;
  arena->active = NULL;
  arena->zero_rc_depth = 0;
  jyt_hot_tls_sync_zrc(arena);
  return s;
}

JYT_RT_INTERNAL void jyt_region_suspend_end(JytRegionSuspend saved) {
  if (!saved.active) return;
  JytTlsArena *arena = jyt_tls_arena_get(0);
  if (!arena) return;
  arena->active = (JytRegion *)saved.active;
  arena->zero_rc_depth = saved.zero_rc_depth;
  jyt_hot_tls_sync_zrc(arena);
}

typedef struct JytParkedArena {
  JytRegion *active;
  JytArenaSlab *head_slab;
  uint32_t frame_depth;
  uint32_t zero_rc_depth;
} JytParkedArena;

static void jyt_arena_rebind_owner(JytTlsArena *arena) {
  for (JytArenaSlab *s = arena->head_slab; s; s = s->next) {
    __atomic_store_n(&s->owner_id, (uintptr_t)arena, __ATOMIC_RELEASE);
  }
  for (JytRegion *r = arena->active; r; r = r->previous) {
    for (JytArenaSlab *ov = r->oversize; ov; ov = ov->next) {
      __atomic_store_n(&ov->owner_id, (uintptr_t)arena, __ATOMIC_RELEASE);
    }
  }
}

JYT_RT_INTERNAL void jyt_region_fiber_clean(void) {
  if (!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED)) return;
  JytTlsArena *arena = jyt_tls_arena_get(0);
  if (!arena) return;
  while (arena->active) jyt_region_pop_impl(arena->active, 0);
}

void *jyt_region_fiber_save(void) {
  if (!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED)) return NULL;
  JytTlsArena *arena = jyt_tls_arena_get(0);
  if (!arena || !arena->active) return NULL;
  JytParkedArena *parked = (JytParkedArena *)malloc(sizeof(JytParkedArena));
  if (!parked) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  parked->active = arena->active;
  parked->head_slab = arena->head_slab;
  parked->frame_depth = arena->frame_depth;
  parked->zero_rc_depth = arena->zero_rc_depth;
  arena->active = NULL;
  arena->head_slab = NULL;
  arena->frame_depth = 0;
  arena->zero_rc_depth = 0;
  jyt_hot_tls_sync_zrc(arena);
  return parked;
}

void jyt_region_fiber_restore(void *opaque) {
  JytTlsArena *arena = jyt_tls_arena_get(opaque != NULL);
  if (!arena) return;
  while (arena->active) jyt_region_pop_impl(arena->active, 0);
  if (!opaque) return;
  JytParkedArena *parked = (JytParkedArena *)opaque;
  JytArenaSlab *old_slab = arena->head_slab;
  arena->head_slab = NULL;
  while (old_slab) {
    JytArenaSlab *next = old_slab->next;
    old_slab->next = NULL;
    if (jyt_arena_slab_live_count(old_slab) == 0 && old_slab->open_scopes == 0 && !old_slab->has_outlived) {
      jyt_arena_slab_recycle(arena, old_slab);
    } else {
      jyt_arena_slab_detach(old_slab);
    }
    old_slab = next;
  }
  arena->active = parked->active;
  arena->head_slab = parked->head_slab;
  arena->frame_depth = parked->frame_depth;
  arena->zero_rc_depth = parked->zero_rc_depth;
  jyt_hot_tls_sync_zrc(arena);
  jyt_arena_rebind_owner(arena);
  free(parked);
}

static void jyt_tls_arena_drain(JytTlsArena *arena) {
  if (!arena) return;
  while (arena->active) jyt_region_pop_impl(arena->active, 0);
  JytArenaSlab *slab = arena->head_slab;
  arena->head_slab = NULL;
  while (slab) {
    JytArenaSlab *next = slab->next;
    slab->next = NULL;
    if (jyt_arena_slab_live_count(slab) == 0) jyt_arena_slab_release_mapped(slab);
    else jyt_arena_slab_detach(slab);
    slab = next;
  }
  JytArenaSlab *pooled = arena->pool_head;
  arena->pool_head = NULL;
  arena->pool_count = 0;
  while (pooled) {
    JytArenaSlab *next = pooled->next;
    jyt_arena_slab_release_mapped(pooled);
    pooled = next;
  }
  JytRegion *ff = arena->free_frames;
  arena->free_frames = NULL;
  arena->free_frame_count = 0;
  while (ff) {
    JytRegion *next = ff->previous;
    free(ff);
    ff = next;
  }
}

JYT_RT_INTERNAL void jyt_arena_shutdown(void) {
  jyt_tls_arena_drain(&jyt_tls_arena_fallback);
  _Atomic(atomic_uchar *) *table = atomic_load_explicit(&jyt_arena_map, memory_order_acquire);
  if (!table) {
    __atomic_store_n(&jyt_regions_ever_opened, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&jyt_zero_rc_ever_opened, 0, __ATOMIC_RELAXED);
    return;
  }
  int any_remaining = 0;
  for (size_t s = 0; s < JYT_ARENA_MAP_SLOTS; s++) {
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
    atomic_store_explicit(&jyt_arena_map, NULL, memory_order_release);
    free(table);
    __atomic_store_n(&jyt_regions_ever_opened, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&jyt_zero_rc_ever_opened, 0, __ATOMIC_RELAXED);
  }
}

static int jyt_value_has_region_storage(JytValue value) {
  if (value.kind == JYT_STRING) {
    if (!jyt_value_str_is_owned_sds(&value)) return 0;
    return jyt_string_backing_in_region(jyt_sds_header(jyt_string_value_data(&value)));
  }
  if (value.kind == JYT_JSON && value.as.json_value) {
    JytJsonObject *obj = value.as.json_value;
    if (jyt_json_object_is_shaped(obj)) {
      if (obj->capacity & JYT_JSON_SHAPED_REGION_FLAG) return 1;
      JytValue *vals = jyt_json_shaped_values(obj);
      for (uint32_t i = 0; i < obj->count; i++) {
        if (jyt_value_has_region_storage(vals[i])) return 1;
      }
      return 0;
    }
    if (jyt_json_object_is_flat(obj)) {
      if (obj->capacity & JYT_JSON_SHAPED_REGION_FLAG) return 1;
      const JytFlatRecordDesc *desc = jyt_json_flat_desc(obj);
      if ((desc->flags & 1u) != 0u) {
        for (uint32_t i = 0; i < obj->count; i++) {
          if (desc->slot_kinds[i] == JYT_FLAT_SLOT_VALUE) {
            JytValue *sv = (JytValue *)(void *)((unsigned char *)obj + desc->offsets[i]);
            if (jyt_value_has_region_storage(*sv)) return 1;
          }
        }
      }
      return 0;
    }
    if (obj->in_region != 0) return 1;
    for (uint32_t i = 0; i < obj->count; i++) {
      if (!obj->keys_borrowed && obj->entries[i].key &&
          jyt_string_backing_in_region(jyt_sds_header(obj->entries[i].key))) return 1;
      if (jyt_value_has_region_storage(obj->entries[i].value)) return 1;
    }
    return 0;
  }
  if (value.kind == JYT_ARRAY && value.as.array_value) {
    JytJsonArray *arr = value.as.array_value;
    if (jyt_json_array_in_region(arr) || jyt_json_array_storage_in_region(arr)) return 1;
    JytArrayRepr arr_repr = jyt_json_array_repr(arr);
    if (arr_repr == JYT_ARRAY_REPR_BOXED && arr->storage.items) {
      for (size_t i = 0; i < arr->count; i++) {
        if (jyt_value_has_region_storage(arr->storage.items[i])) return 1;
      }
    } else if (arr_repr == JYT_ARRAY_REPR_RECORD && arr->storage.rec_buf && arr->storage.rec_buf->has_managed) {
      const JytRecordArrayBuf *buf = arr->storage.rec_buf;
      const unsigned char *base = (const unsigned char *)(const void *)(buf + 1);
      if (buf->desc) {
        const JytFlatRecordDesc *desc = buf->desc;
        for (size_t i = 0; i < arr->count; i++) {
          const unsigned char *row = base + i * (size_t)buf->elem_bytes;
          for (uint32_t k = 0; k < buf->field_count; k++) {
            if (desc->slot_kinds[k] == JYT_FLAT_SLOT_VALUE) {
              const JytValue *sv = (const JytValue *)(const void *)(row + desc->offsets[k] - JYT_JSON_SHAPED_VALUES_OFFSET);
              if (jyt_value_has_region_storage(*sv)) return 1;
            }
          }
        }
      } else {
        const JytValue *vals = (const JytValue *)(const void *)base;
        size_t total = arr->count * (size_t)buf->field_count;
        for (size_t i = 0; i < total; i++) {
          if (jyt_value_has_region_storage(vals[i])) return 1;
        }
      }
    }
    return 0;
  }
  if ((value.kind == JYT_CALLABLE || value.kind == JYT_ACTOR_DEFINITION) && value.as.callable_value) {
    return jyt_value_has_region_storage(value.as.callable_value->environment);
  }
  return 0;
}

/* Deep-promote VALUE onto the normal heap while regions are suspended. Caller retains ownership of input VALUE. */
JYT_RT_INTERNAL JytValue jyt_region_promote_value_suspended(JytValue value) {
  if (!jyt_value_has_region_storage(value)) return jyt_value_clone(value);
  if (value.kind == JYT_STRING) {
    return jyt_string_from_range(jyt_string_value_data(&value), jyt_string_value_length(&value));
  }
  if ((value.kind == JYT_JSON && value.as.json_value) ||
      (value.kind == JYT_ARRAY && value.as.array_value) ||
      ((value.kind == JYT_CALLABLE || value.kind == JYT_ACTOR_DEFINITION) && value.as.callable_value)) {
    if (jyt_rt_container_ops && jyt_rt_container_ops->promote_region_value) {
      return jyt_rt_container_ops->promote_region_value(value);
    }
  }
  return jyt_value_clone(value);
}

JYT_RT_INTERNAL JytValue jyt_region_promote_value(JytValue value) {
  if (!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED)) return jyt_value_clone(value);
  JytRegionSuspend susp = jyt_region_suspend_begin();
  JytValue out = jyt_region_promote_value_suspended(value);
  jyt_region_suspend_end(susp);
  return out;
}

JytValue *jyt_llvm_region_promote_value(JytValue *value) {
  if (!value || ((uintptr_t)value & 1u) != 0u) return value;
  int box_in_arena = jyt_box_cell_in_region(value);
  if (!box_in_arena && !jyt_value_has_region_storage(*value)) return value;
  JytRegionSuspend susp = jyt_region_suspend_begin();
  JytValue promoted = jyt_region_promote_value_suspended(*value);
  JytValue *heap_box = jyt_llvm_box_value(promoted);
  jyt_region_suspend_end(susp);
  if (!box_in_arena) jyt_llvm_release_value_ptr(value);
  return heap_box;
}

JytStr jyt_llvm_region_promote_str(const JytStr *value) {
  if (!value) return jyt_str_empty();
  JytStr cur = *value;
  if (!__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED)) return cur;
  if (jyt_str_class(&cur) != JYT_STR_OWNED) return cur;
  const char *data = jyt_str_data(&cur);
  JytStringBacking *backing = jyt_sds_header(data);
  if (!jyt_string_backing_in_region(backing)) return cur;
  JytRegionSuspend susp = jyt_region_suspend_begin();
  JytStr out = jyt_str_from_bytes(data, jyt_str_length(&cur));
  jyt_region_suspend_end(susp);
  JytTlsArena *arena = jyt_tls_arena_get(0);
  if (!arena || arena->zero_rc_depth == 0) jyt_str_release(&cur);
  return out;
}

JYT_RT_INTERNAL void jyt_region_stats_enable(int enabled) {
  jyt_region_stats_enabled = enabled ? 1 : 0;
}

JYT_RT_INTERNAL void jyt_region_stats_report(void) {
  fprintf(stderr, "hey-region-stats opened=%llu outlived=%llu objects=%llu\n",
          (unsigned long long)atomic_load(&jyt_region_stat_opened),
          (unsigned long long)atomic_load(&jyt_region_stat_outlived),
          (unsigned long long)atomic_load(&jyt_region_stat_objects));
}
/* ============================== end REGIONS ============================== */

/* Core box allocation/move shims (co-located with box pool in rt_core). */
__attribute__((noinline)) static JytValue *jyt_box_cell_alloc(const JytBoxPool *pool) {
  int cacheline_cells = pool ? (int)pool->cacheline_cells : (jyt_current_worker_index != SIZE_MAX);
  if (!cacheline_cells) return (JytValue *)jyt_xmalloc(sizeof(JytValue));
  void *cell = NULL;
  if (posix_memalign(&cell, JYT_RUNQ_LINE, JYT_RUNQ_LINE) != 0 || !cell) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  jyt_alloc_note_xmalloc(sizeof(JytValue));
  return (JytValue *)cell;
}

JYT_RT_INTERNAL JytValue *jyt_llvm_box_value(JytValue value) {
  if (__builtin_expect(__atomic_load_n(&jyt_zero_rc_ever_opened, __ATOMIC_RELAXED) != 0, 0)) {
    JytValue *arena_box = (JytValue *)jyt_region_carve_zero_rc_box();
    if (__builtin_expect(arena_box != NULL, 0)) {
      *arena_box = jyt_value_for_storage(value);
      arena_box->box_refs = 0;
      return arena_box;
    }
  }
  JytBoxPool *pool = jyt_box_pool_current(0);
  JytValue *box = JYT_BOX_CELL_REUSE && pool ? pool->head : NULL;
  if (box) {
    pool->head = (JytValue *)(void *)box->as.array_value;
    pool->count -= 1;
    jyt_alloc_note_xmalloc(sizeof(JytValue));
  } else {
    if (__builtin_expect(jyt_opt_profile_enabled && !pool, 0)) pool = jyt_box_pool_current(1);
    box = jyt_box_cell_alloc(pool);
  }
  *box = jyt_value_for_storage(value);
  box->box_refs = 0;
  if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_BOXES_MADE, 1);
  if (pool && pool != &jyt_box_pool_ended &&
      __builtin_expect(--pool->box_sample_countdown <= 0, 0) &&
      jyt_rt_opt_profile_ops && jyt_rt_opt_profile_ops->note_box_sample_slow) {
    jyt_rt_opt_profile_ops->note_box_sample_slow(pool->opt_sketch, &pool->box_sample_countdown,
                                                 (uintptr_t)__builtin_return_address(0));
  }
  return box;
}

JytValue *jyt_runtime_box_value(JytValue value) {
  return jyt_llvm_box_value(value);
}

JYT_RT_INTERNAL JytValue jyt_runtime_take_boxed_value(JytValue *boxed, JytValue fallback) {
  if (!boxed) return fallback;
  jyt_value_release(fallback);
  if (!jyt_box_is_sole(boxed)) {
    JytValue out = jyt_value_clone(*boxed);
    out.box_refs = 0;
    jyt_llvm_release_value_ptr(boxed);
    return out;
  }
  JytValue out = *boxed;
  out.box_refs = 0;
  jyt_box_cell_retire(boxed);
  return out;
}

#ifdef JYT_VALUE_LAYOUT_COMPACT16
JYT_RT_INTERNAL JytCompactBytes *jyt_compact_bytes_new(unsigned char *data, size_t length, JytBytesBacking *backing) {
  JytCompactBytes *cb = (JytCompactBytes *)jyt_small_take(sizeof(JytCompactBytes));
  atomic_init(&cb->refs, 1u);
  cb->data = data;
  cb->length = length;
  cb->backing = backing;
  return cb;
}

JYT_RT_INTERNAL void jyt_compact_bytes_retain(JytCompactBytes *cb) {
  if (cb) atomic_fetch_add_explicit(&cb->refs, 1u, memory_order_relaxed);
}

JYT_RT_INTERNAL void jyt_compact_bytes_release(JytCompactBytes *cb) {
  if (cb && atomic_fetch_sub_explicit(&cb->refs, 1u, memory_order_acq_rel) == 1u) {
    jyt_bytes_backing_release(cb->backing);
    jyt_small_give(cb, sizeof(JytCompactBytes));
  }
}
#endif

__attribute__((noinline)) static void jyt_value_release_rare(JytValue value) {
  if (value.kind == JYT_ACTOR) {
    if (jyt_rt_actor_ops && jyt_rt_actor_ops->unref) jyt_rt_actor_ops->unref(value.as.actor_value);
  } else if (value.kind == JYT_BYTES) {
#ifdef JYT_VALUE_LAYOUT_COMPACT16
    jyt_compact_bytes_release(value.as.bytes_box);
#else
    jyt_bytes_backing_release(value.as.bytes_value.backing);
#endif
  } else if (value.kind == JYT_BIGINT) {
    if (jyt_rt_bigint_ops && jyt_rt_bigint_ops->release) jyt_rt_bigint_ops->release(value.as.bigint_value);
  } else if (value.kind == JYT_SECRET) {
    if (jyt_rt_secret_ops && jyt_rt_secret_ops->release) jyt_rt_secret_ops->release(value.as.secret_value);
  } else if (value.kind == JYT_TENSOR) {
    if (jyt_rt_tensor_ops && jyt_rt_tensor_ops->release) jyt_rt_tensor_ops->release(value.as.tensor_value);
  } else if (value.kind == JYT_NATIVE_HANDLE) {
    if (jyt_rt_native_handle_ops && jyt_rt_native_handle_ops->release) jyt_rt_native_handle_ops->release(value.as.native_handle_value);
  } else if (value.kind == JYT_IO_HANDLE) {
    JytIoHandle *handle = value.as.io_handle_value;
    if (handle && atomic_fetch_sub_explicit(&handle->refs, 1, memory_order_acq_rel) == 1) {
      pthread_mutex_lock(&handle->mutex);
      if (!handle->closed) {
        if (jyt_io_kind_is_actor_governed(handle->io_kind) && (handle->file || handle->fd >= 0))
          jyt_alloc_stats_add(&jyt_alloc_stats.io_handle_closes, 1); /* real close of a governed fd (poisoned husks are closed==1 and skip this) */
        if (handle->io_kind == JYT_IO_TLS && handle->tls_state) {
          jyt_tls_state_release(handle->tls_state);
          handle->tls_state = NULL;
        }
        if (handle->file) fclose(handle->file);
        else if (handle->fd >= 0) close(handle->fd);
        free(handle->rbuf);
        handle->rbuf = NULL;
        if (handle->io_kind == JYT_IO_CANCEL && handle->pid >= 0) close((int)handle->pid);
      }
      if (handle->mapping_backing) {
        jyt_bytes_backing_release(handle->mapping_backing);
        handle->mapping_backing = NULL;
        handle->mapping_length = 0;
      }
      if (handle->tls_state) {
        jyt_tls_state_release(handle->tls_state);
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
  else if (value.kind == JYT_CALLABLE || value.kind == JYT_ACTOR_DEFINITION) {
    JytCallable *callable = value.as.callable_value;
    if (callable && atomic_fetch_sub_explicit(&callable->refs, 1, memory_order_acq_rel) == 1) {
      jyt_value_release(callable->environment);
      free(callable->name);
      free(callable->source);
      free(callable->source_path);
      free(callable);
    }
  }
}

void jyt_value_release(JytValue value) {
  if (__builtin_expect(jyt_scheduler_profile_enabled, 0)) atomic_fetch_add_explicit(&jyt_scheduler_profile.value_release_calls, 1, memory_order_relaxed);
  if (__builtin_expect(jyt_alloc_stats_enabled, 0)) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_RELEASES, 1);  /* gated: see jyt_alloc_stats_enabled */
  if (value.kind == JYT_INT || value.kind == JYT_BOOL || value.kind == JYT_NIL || value.kind == JYT_FLOAT) return;
  if (value.kind == JYT_STRING) {
#ifdef JYT_RUNTIME_TEST_HOOKS
    if (jyt_violate_string_backing_enabled && jyt_value_str_is_owned_sds(&value))
      jyt_str_release_last(jyt_string_value_data(&value));
    else
#endif
      jyt_value_str_release(&value);
    return;
  }
  if (value.kind == JYT_JSON) {
    if (jyt_rt_container_ops && jyt_rt_container_ops->release_object) jyt_rt_container_ops->release_object(value.as.json_value);
    return;
  }
  if (value.kind == JYT_ARRAY) {
    if (jyt_rt_container_ops && jyt_rt_container_ops->release_array) jyt_rt_container_ops->release_array(value.as.array_value);
    return;
  }
  jyt_value_release_rare(value);
}


void jyt_allocations_reset(void) {
  jyt_fast_json_puts = 0;
  jyt_fast_array_appends = 0;
  /* Relaxed atomic stores; iterating the struct as an array of atomics keeps this in step with the field list. */
  _Atomic unsigned long long *fields = (_Atomic unsigned long long *)&jyt_alloc_stats;
  for (size_t i = 0; i < JYT_ALLOC_STATS_FIELD_COUNT; i++) {
    atomic_store_explicit(&fields[i], 0, memory_order_relaxed);
  }
  /* Zero EVERY shard: callers assert exact equality (test/regression_llvm_array_borrow_reads.sh expects a literal 10/10). */
  for (int f = 0; f < JYT_SHARD_FIELD_COUNT; f++) {
    atomic_store_explicit(&jyt_alloc_shard0.fields[f], 0, memory_order_relaxed);
  }
  JytAllocShard *extra = atomic_load_explicit(&jyt_alloc_shards_extra, memory_order_acquire);
  if (extra) {
    for (size_t s = 0; s < JYT_ALLOC_SHARD_COUNT - 1u; s++) {
      for (int f = 0; f < JYT_SHARD_FIELD_COUNT; f++) {
        atomic_store_explicit(&extra[s].fields[f], 0, memory_order_relaxed);
      }
    }
  }
}

__attribute__((noinline)) static void jyt_llvm_release_value_ptr_slow(JytValue *value) {
  unsigned int refs = __atomic_load_n(&value->box_refs, __ATOMIC_RELAXED);
  if (__builtin_expect(refs >= JYT_IMMORTAL_REFS32, 0)) return;
  if (__builtin_expect((refs & JYT_RC_SHARED_ATOMIC_BIT32) != 0u, 0)) {
    unsigned int prev = __atomic_fetch_sub(&value->box_refs, 1u, __ATOMIC_ACQ_REL);
    if ((prev & ~JYT_RC_SHARED_ATOMIC_BIT32) != 0u) return;
  } else if (refs != 0u) {
    value->box_refs = refs - 1u;
    return;
  }
  if (__builtin_expect(!jyt_alloc_stats_enabled && !jyt_scheduler_profile_enabled, 1)) {
    JytKind k = value->kind;
    if (k == JYT_INT || k == JYT_FLOAT || k == JYT_BOOL || k == JYT_NIL) {
      jyt_box_cell_retire(value);
      return;
    }
    if (k == JYT_JSON) {
      if (jyt_rt_container_ops && jyt_rt_container_ops->release_object) jyt_rt_container_ops->release_object(value->as.json_value);
      jyt_box_cell_retire(value);
      return;
    }
    if (k == JYT_STRING) {
      jyt_value_str_release(value);
      jyt_box_cell_retire(value);
      return;
    }
    if (k == JYT_ARRAY) {
      if (jyt_rt_container_ops && jyt_rt_container_ops->release_array) jyt_rt_container_ops->release_array(value->as.array_value);
      jyt_box_cell_retire(value);
      return;
    }
  }
  jyt_value_release(*value);
  jyt_box_cell_retire(value);
}

void jyt_llvm_value_release_inline(JytValue *v) {
  if (!v) return;
  jyt_value_release(*v);
  *v = jyt_nil();
}

JytValue *jyt_llvm_value_clone_box(const JytValue *v) {
  return jyt_llvm_box_value(v ? jyt_value_clone(*v) : jyt_nil());
}

#define JYT_IMMORTAL_INT_MIN (-1024)
#define JYT_IMMORTAL_INT_COUNT 4096
#define JYT_IMM_I1(x) { .kind = JYT_INT, .box_refs = JYT_IMMORTAL_REFS32, .as.int_value = (long)(x) }
#define JYT_IMM_I4(x) JYT_IMM_I1(x), JYT_IMM_I1((x)+1), JYT_IMM_I1((x)+2), JYT_IMM_I1((x)+3)
#define JYT_IMM_I16(x) JYT_IMM_I4(x), JYT_IMM_I4((x)+4), JYT_IMM_I4((x)+8), JYT_IMM_I4((x)+12)
#define JYT_IMM_I64(x) JYT_IMM_I16(x), JYT_IMM_I16((x)+16), JYT_IMM_I16((x)+32), JYT_IMM_I16((x)+48)
#define JYT_IMM_I256(x) JYT_IMM_I64(x), JYT_IMM_I64((x)+64), JYT_IMM_I64((x)+128), JYT_IMM_I64((x)+192)
#define JYT_IMM_I1024(x) JYT_IMM_I256(x), JYT_IMM_I256((x)+256), JYT_IMM_I256((x)+512), JYT_IMM_I256((x)+768)
static const JytValue jyt_immortal_ints[JYT_IMMORTAL_INT_COUNT] = {
  JYT_IMM_I1024(-1024),
  JYT_IMM_I1024(0),
  JYT_IMM_I1024(1024),
  JYT_IMM_I1024(2048),
};
#undef JYT_IMM_I1024
#undef JYT_IMM_I256
#undef JYT_IMM_I64
#undef JYT_IMM_I16
#undef JYT_IMM_I4
#undef JYT_IMM_I1

JYT_RT_INTERNAL JytValue *jyt_llvm_box_int(int64_t value) {
  if (__builtin_expect((uint64_t)(value - JYT_IMMORTAL_INT_MIN) < (uint64_t)JYT_IMMORTAL_INT_COUNT &&
                       !jyt_alloc_stats_enabled && !jyt_opt_profile_enabled, 1)) {
    return (JytValue *)&jyt_immortal_ints[value - JYT_IMMORTAL_INT_MIN];
  }
  return jyt_llvm_box_value(jyt_i64_to_value(value));
}

void jyt_llvm_release_value_ptr(JytValue *value) {
  if (__builtin_expect(!value || ((uintptr_t)value & 1u) != 0u, 0)) return;
  unsigned int br = __atomic_load_n(&value->box_refs, __ATOMIC_RELAXED);
  if (__builtin_expect(br == 0u, 1)) {
    if (__builtin_expect(!jyt_alloc_stats_enabled && !jyt_scheduler_profile_enabled, 1)) {
      JytKind k = value->kind;
      if (k == JYT_INT || k == JYT_FLOAT || k == JYT_BOOL || k == JYT_NIL) {
        jyt_box_cell_retire(value);
        return;
      }
      if (k == JYT_STRING) {
        jyt_value_str_release(value);
        jyt_box_cell_retire(value);
        return;
      }
    }
    jyt_llvm_release_value_ptr_slow(value);
    return;
  }
  if (__builtin_expect(br >= JYT_IMMORTAL_REFS32, 0)) return;
  if (__builtin_expect((br & JYT_RC_SHARED_ATOMIC_BIT32) == 0u, 1)) {
    value->box_refs = br - 1u;
    return;
  }
  jyt_llvm_release_value_ptr_slow(value);
}

void jyt_box_assert_sole(const JytValue *box, const char *site) {
  if (!box || ((uintptr_t)box & 1u) != 0u || !jyt_rc_assert_enabled) return;
  unsigned int refs = __atomic_load_n(&box->box_refs, __ATOMIC_ACQUIRE);
  if (refs == 0u) return;
  fprintf(stderr, "hey: box_refs=%u at %s; an _owned shim was handed a SHARED box, which would mutate a value someone else still holds\n",
          refs, site ? site : "?");
  abort();
}

/* The retain half of the box refcount pair: thread-local boxes use non-atomic ++ even under multi-worker serve;
 * boxes published across threads via global slots carry sticky JYT_RC_SHARED_ATOMIC_BIT32.
 * PRECONDITION: `value` MUST be a genuine heap-allocated box (from jyt_llvm_box_value) or an immortal sentinel
 * (box_refs >= JYT_IMMORTAL_REFS32) — NEVER a borrowed interior container slot (e.g. &obj->entries[i].value or
 * &arr->items[i]). Borrowed JytValue * inputs must be materialized via jyt_llvm_box_value(jyt_value_clone(*val)). */
JytValue *jyt_llvm_box_retain(JytValue *value) {
  if (__builtin_expect(!value || ((uintptr_t)value & 1u) != 0u, 0)) return value;
  unsigned int br = __atomic_load_n(&value->box_refs, __ATOMIC_RELAXED);
  if (__builtin_expect(br >= JYT_IMMORTAL_REFS32, 0)) return value;
  if (__builtin_expect((br & JYT_RC_SHARED_ATOMIC_BIT32) == 0u, 1)) {
    value->box_refs = br + 1u;
    return value;
  }
  __atomic_fetch_add(&value->box_refs, 1u, __ATOMIC_RELAXED);
  return value;
}

static pthread_mutex_t jyt_global_slot_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jyt_global_slot_cond = PTHREAD_COND_INITIALIZER;
typedef struct JytGlobalInitOwner {
  uint8_t *state_ptr;
  pthread_t owner;
  struct JytGlobalInitOwner *next;
} JytGlobalInitOwner;
static JytGlobalInitOwner *jyt_global_init_owners = NULL;

JytValue *jyt_llvm_global_slot_load(void *slot_ptr) {
  if (!slot_ptr) return NULL;
  JytValue **slot = (JytValue **)slot_ptr;
  pthread_mutex_lock(&jyt_global_slot_mutex);
  JytValue *cur = *slot;
  if (cur && ((uintptr_t)cur & 1u) == 0u &&
      __atomic_load_n(&cur->box_refs, __ATOMIC_RELAXED) < JYT_IMMORTAL_REFS32) {
    __atomic_fetch_add(&cur->box_refs, 1u, __ATOMIC_RELAXED);
  }
  pthread_mutex_unlock(&jyt_global_slot_mutex);
  return cur;
}

JytValue *jyt_llvm_global_slot_load_lazy(void *slot_ptr, uint8_t *state_ptr, void (*init_fn)(void)) {
  if (!slot_ptr) return NULL;
  if (state_ptr && init_fn && __atomic_load_n(state_ptr, __ATOMIC_ACQUIRE) != 2u) {
    pthread_t self = pthread_self();
    pthread_mutex_lock(&jyt_global_slot_mutex);
    for (;;) {
      uint8_t st = __atomic_load_n(state_ptr, __ATOMIC_RELAXED);
      if (st == 2u) {
        pthread_mutex_unlock(&jyt_global_slot_mutex);
        break;
      }
      if (st == 1u) {
        for (JytGlobalInitOwner *o = jyt_global_init_owners; o != NULL; o = o->next) {
          if (o->state_ptr == state_ptr && pthread_equal(o->owner, self)) {
            pthread_mutex_unlock(&jyt_global_slot_mutex);
            jyt_runtime_fail(JYT_FAILURE_NATIVE, "cyclic module constant initialization");
            return NULL;
          }
        }
        pthread_cond_wait(&jyt_global_slot_cond, &jyt_global_slot_mutex);
        continue;
      }
      __atomic_store_n(state_ptr, 1u, __ATOMIC_RELAXED);
      JytGlobalInitOwner entry = { state_ptr, self, jyt_global_init_owners };
      jyt_global_init_owners = &entry;
      pthread_mutex_unlock(&jyt_global_slot_mutex);
      uint8_t *volatile v_state_ptr = state_ptr;
      JytRuntimeRecovery recovery;
      jyt_runtime_recovery_push(&recovery);
      if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
        jyt_runtime_recovery_pop(&recovery, 1);
        pthread_mutex_lock(&jyt_global_slot_mutex);
        JytGlobalInitOwner **pp = &jyt_global_init_owners;
        while (*pp != NULL) {
          if (*pp == &entry) {
            *pp = entry.next;
            break;
          }
          pp = &(*pp)->next;
        }
        __atomic_store_n(v_state_ptr, 0u, __ATOMIC_RELEASE);
        pthread_cond_broadcast(&jyt_global_slot_cond);
        pthread_mutex_unlock(&jyt_global_slot_mutex);
        jyt_runtime_recovery_resume_outer();
        return NULL;
      }
      init_fn();
      jyt_runtime_recovery_pop(&recovery, 0);
      pthread_mutex_lock(&jyt_global_slot_mutex);
      JytGlobalInitOwner **pp = &jyt_global_init_owners;
      while (*pp != NULL) {
        if (*pp == &entry) {
          *pp = entry.next;
          break;
        }
        pp = &(*pp)->next;
      }
      __atomic_store_n(v_state_ptr, 2u, __ATOMIC_RELEASE);
      pthread_cond_broadcast(&jyt_global_slot_cond);
      pthread_mutex_unlock(&jyt_global_slot_mutex);
      break;
    }
  }
  return jyt_llvm_global_slot_load(slot_ptr);
}

void jyt_llvm_global_slot_store(void *slot_ptr, JytValue *value) {
  if (!slot_ptr) return;
  int promoted_temp = 0;
  if (value && ((uintptr_t)value & 1u) == 0u) {
    if (__builtin_expect(__atomic_load_n(&jyt_regions_ever_opened, __ATOMIC_RELAXED), 0) &&
        (jyt_box_cell_in_region(value) || jyt_value_has_region_storage(*value))) {
      JytRegionSuspend susp = jyt_region_suspend_begin();
      JytValue hval = jyt_region_promote_value_suspended(*value);
      value = jyt_llvm_box_value(hval);
      jyt_region_suspend_end(susp);
      promoted_temp = 1;
    }
    if (jyt_rt_container_ops && jyt_rt_container_ops->prepare_global_share) {
      jyt_rt_container_ops->prepare_global_share(value);
    }
    if (!promoted_temp) {
      unsigned int br = __atomic_load_n(&value->box_refs, __ATOMIC_RELAXED);
      if (br < JYT_IMMORTAL_REFS32) {
        if ((br & JYT_RC_SHARED_ATOMIC_BIT32) != 0u) {
          __atomic_fetch_add(&value->box_refs, 1u, __ATOMIC_RELAXED);
        } else {
          __atomic_store_n(&value->box_refs, (br + 1u) | JYT_RC_SHARED_ATOMIC_BIT32, __ATOMIC_RELEASE);
        }
      }
    } else {
      __atomic_store_n(&value->box_refs, JYT_RC_SHARED_ATOMIC_BIT32, __ATOMIC_RELEASE);
    }
  }
  JytValue **slot = (JytValue **)slot_ptr;
  pthread_mutex_lock(&jyt_global_slot_mutex);
  JytValue *old = *slot;
  *slot = value;
  pthread_mutex_unlock(&jyt_global_slot_mutex);
  if (old && ((uintptr_t)old & 1u) == 0u) {
    jyt_llvm_release_value_ptr(old);
  }
}

/* Every raw String compiled code owns is an SDS String (docs/agents/sds-strings.md): release its header. */
void jyt_llvm_release_string_ptr(char *text) {
#ifdef JYT_RUNTIME_TEST_HOOKS
  if (jyt_violate_string_release_enabled) return;
#else
  (void)jyt_violate_string_release_enabled;
#endif
  if (!text) return;
  jyt_sds_release(text);
}



JytValue *jyt_llvm_allocations_reset_value(void) {
  jyt_allocations_reset();
  return jyt_llvm_box_value(jyt_nil());
}




/* Test introspection (test/runtime/small_pages_test.c and native tests include this file). */
__attribute__((unused)) static size_t jyt_small_debug_pages_mapped(void) {
  return atomic_load_explicit(&jyt_small_pages_mapped, memory_order_relaxed);
}

__attribute__((unused)) static size_t jyt_small_debug_return_calls(void) {
  pthread_mutex_lock(&jyt_small_lock);
  size_t calls = jyt_small_return_calls;
  pthread_mutex_unlock(&jyt_small_lock);
  return calls;
}

/* Live blocks per class in this thread's pages, after collecting what other threads freed. */
__attribute__((unused)) static void jyt_small_debug_live(size_t live[JYT_SMALL_CLASSES]) {
  JytBoxPool *pool = jyt_box_pool_current(1);
  JytSmallHeap *heap = pool ? pool->small_heap : NULL;
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
    live[c] = 0;
    if (!heap) continue;
    JytSmallPage *lists[3] = {heap->current[c] == &jyt_small_empty_page ? NULL : heap->current[c], heap->available[c], heap->full[c]};
    for (int l = 0; l < 3; l++) {
      for (JytSmallPage *page = lists[l]; page; page = l == 0 ? NULL : page->next) {
        jyt_small_collect(page);
        live[c] += page->used;
      }
    }
  }
}

/* Abandoned pages still waiting for an owner or their last free. */
__attribute__((unused)) static size_t jyt_small_debug_abandoned(void) {
  size_t n = 0;
  pthread_mutex_lock(&jyt_small_lock);
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++)
    for (JytSmallPage *page = jyt_small_abandoned[c]; page; page = page->next) n++;
  pthread_mutex_unlock(&jyt_small_lock);
  return n;
}

/* Adopt every abandoned page into this thread's heap (each one leaves at once if it is empty). */
__attribute__((unused)) static void jyt_small_debug_adopt_all(void) {
  JytBoxPool *pool = jyt_box_pool_current(1);
  if (!pool) return;
  if (!pool->small_heap) pool->small_heap = jyt_small_heap_acquire();
  JytSmallHeap *heap = pool->small_heap;
  uintptr_t self = (uintptr_t)pthread_self();
  for (unsigned int c = 0; c < JYT_SMALL_CLASSES; c++) {
    for (;;) {
      pthread_mutex_lock(&jyt_small_lock);
      JytSmallPage *page = jyt_small_abandoned[c];
      if (page) {
        jyt_small_list_remove(&jyt_small_abandoned[c], page);
        atomic_store_explicit(&page->abandoned, 0, memory_order_relaxed);
      }
      pthread_mutex_unlock(&jyt_small_lock);
      if (!page) break;
      jyt_small_page_own(heap, page, self);
      jyt_small_collect(page);
      if (jyt_small_page_idle(page)) jyt_small_page_retire(page);
      else jyt_small_list_push(&heap->available[c], page, JYT_SMALL_LIST_AVAILABLE);
    }
  }
}

