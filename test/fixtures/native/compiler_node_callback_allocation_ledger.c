/* Build once as a separate Darwin interposer dylib, once as the native probe.
 * The dylib's own malloc imports call the original allocator. Recording uses
 * fixed storage only; no malloc statistics, stack unwinding, or allocation.
 * Existing runtime/bridge objects are linked unchanged into the probe. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
  size_t allocations, frees, live, live_bytes;
  size_t malloc_calls, calloc_calls, realloc_calls;
  unsigned error;
} LedgerStats;

#ifdef HEY_CALLBACK_LEDGER_DYLIB
#ifndef __APPLE__
#error This test observer requires Darwin dyld interposition
#endif
#define LEDGER_CAPACITY 65536u
typedef struct { uintptr_t address; size_t size; unsigned state; } LedgerEntry;
static LedgerEntry entries[LEDGER_CAPACITY];
static LedgerStats stats;
static _Thread_local int recording;

static size_t locate(uintptr_t address, int inserting) {
  size_t first_deleted = LEDGER_CAPACITY;
  size_t slot = ((address >> 4) * UINT64_C(11400714819323198485)) & (LEDGER_CAPACITY - 1);
  for (size_t i = 0; i < LEDGER_CAPACITY; ++i) {
    LedgerEntry *entry = &entries[slot];
    if (entry->state == 1 && entry->address == address) return slot;
    if (entry->state == 2 && first_deleted == LEDGER_CAPACITY) first_deleted = slot;
    if (!entry->state) return inserting ? (first_deleted < LEDGER_CAPACITY ? first_deleted : slot) : LEDGER_CAPACITY;
    slot = (slot + 1) & (LEDGER_CAPACITY - 1);
  }
  return inserting ? first_deleted : LEDGER_CAPACITY;
}

static void add(uintptr_t address, size_t size) {
  if (!address) { stats.error |= 1u; return; }
  size_t slot = locate(address, 1);
  if (slot == LEDGER_CAPACITY) { stats.error |= 2u; return; }
  if (entries[slot].state == 1) { stats.error |= 4u; return; }
  entries[slot] = (LedgerEntry){address, size, 1};
  ++stats.allocations; ++stats.live; stats.live_bytes += size;
}

static void remove_owner(uintptr_t address) {
  if (!address) return;
  size_t slot = locate(address, 0);
  if (slot == LEDGER_CAPACITY) { stats.error |= 8u; return; }
  ++stats.frees; --stats.live; stats.live_bytes -= entries[slot].size;
  entries[slot].state = 2;
}

void hey_callback_ledger_begin(void) {
  /* Reset is allowed only between independent cells with no outstanding owner.
   * Never erase an observed leak to make a later chunk appear balanced. */
  if (recording || stats.live) { stats.error |= 16u; return; }
  memset(entries, 0, sizeof entries);
  memset(&stats, 0, sizeof stats);
  recording = 1;
}

LedgerStats hey_callback_ledger_end(void) {
  recording = 0;
  return stats;
}

void hey_callback_ledger_survivors(size_t box_size, size_t name_size,
                                  size_t *boxes, size_t *names, size_t *other) {
  *boxes = *names = *other = 0;
  for (size_t i = 0; i < LEDGER_CAPACITY; ++i) {
    if (entries[i].state != 1) continue;
    if (entries[i].size == box_size) ++*boxes;
    else if (entries[i].size == name_size) ++*names;
    else ++*other;
  }
}

static void *observed_malloc(size_t size) {
  void *result = malloc(size);
  if (recording) { ++stats.malloc_calls; add((uintptr_t)result, size); }
  return result;
}
static void *observed_calloc(size_t count, size_t size) {
  void *result = calloc(count, size);
  if (recording) {
    ++stats.calloc_calls;
    if (size && count > SIZE_MAX / size) stats.error |= 32u;
    else add((uintptr_t)result, count * size);
  }
  return result;
}
static void observed_free(void *pointer) {
  if (recording) remove_owner((uintptr_t)pointer);
  free(pointer);
}
static void *observed_realloc(void *pointer, size_t size) {
  uintptr_t previous = (uintptr_t)pointer;
  void *result = realloc(pointer, size);
  if (recording) {
    ++stats.realloc_calls;
    if (result) {
      remove_owner(previous);
      add((uintptr_t)result, size);
    } else if (!size && previous) {
      /* A null realloc(p,0) has implementation-specific ownership: refuse to
       * guess. A failed nonzero realloc preserves the prior tracked owner. */
      stats.error |= 64u;
    }
  }
  return result;
}

#define INTERPOSE(replacement, original) \
  __attribute__((used, section("__DATA,__interpose"))) \
  static const struct { const void *replacement; const void *original; } \
  interpose_##original = {(const void *)(uintptr_t)&replacement, (const void *)(uintptr_t)&original}
INTERPOSE(observed_malloc, malloc);
INTERPOSE(observed_calloc, calloc);
INTERPOSE(observed_realloc, realloc);
INTERPOSE(observed_free, free);

#else
#include "hey_runtime.h"
#include "hey_compiler_nodes.h"

extern void hey_callback_ledger_begin(void);
extern LedgerStats hey_callback_ledger_end(void);
extern void hey_callback_ledger_survivors(size_t, size_t, size_t *, size_t *, size_t *);
extern int hey_callback_test_storage_contract(void);
extern size_t hey_callback_test_pool_drain(void);
extern size_t hey_callback_test_pool_count(void);
extern void hey_callback_test_counts(unsigned long long *, unsigned long long *);
static HeyValue last_borrow;
static long callbacks;
static const char callback_name[] = "ledger_is_fn";

static HeyValue *is_fn(HeyValue **argv, long argc) {
  if (argc != 1 || !argv || !argv[0]) exit(2);
  last_borrow = *argv[0];
  HeyValue kind = hey_compiler_node_borrow_peek(last_borrow);
  ++callbacks;
  return hey_llvm_bool_value(kind.kind == HEY_STRING && !strcmp(kind.as.string_value, "fn"));
}

static void one_scope(HeyValue *node) {
  HeyValue *caller = hey_llvm_callable_direct_value(callback_name, 1, is_fn);
  HeyValue *consumer = hey_llvm_value_clone_ptr(caller);
  HeyValue *borrow = hey_llvm_compiler_node_read_index_borrowed_value(node, 0);
  if (!borrow || borrow->box_refs != 0 || !hey_value_is_compiler_node_borrow(*borrow)) exit(2);
  HeyValue *result = hey_llvm_compiler_node_with_borrow_callable_value(borrow, consumer, hey_llvm_callable_invoke_1);
  if (!result || result->kind != HEY_BOOL || !result->as.bool_value) exit(2);
  hey_llvm_release_value_ptr(result);
  if (hey_compiler_node_borrow_peek(last_borrow).kind != HEY_NIL ||
      caller->kind != HEY_CALLABLE || strcmp(hey_callable_name(*caller), callback_name)) exit(2);
  hey_llvm_release_value_ptr(caller);
}

static int counted_bridge_contract(HeyValue *node) {
  const char bytes[3] = {'a', 0, 'b'};
  HeyValue *field = hey_llvm_string_value(HEY_SDS_ARG("text"));
  HeyValue *payload = hey_llvm_string_range_value(bytes, sizeof bytes);
  HeyValue *rewritten = hey_llvm_compiler_node_with_field_value(node, field, payload);
  HeyValue *read = hey_llvm_compiler_node_read_index_value(rewritten, hey_compiler_node_logical_field_id_cstr("text"));
  int okay = rewritten && rewritten->box_refs == 0 && read && read->box_refs == 0 && read->kind == HEY_STRING && read->as.str.length == sizeof bytes && !memcmp(read->as.string_value, bytes, sizeof bytes) && payload->as.str.length == sizeof bytes && !memcmp(payload->as.string_value, bytes, sizeof bytes);
  hey_llvm_release_value_ptr(read);
  hey_llvm_release_value_ptr(rewritten);
  hey_llvm_release_value_ptr(field);
  hey_llvm_release_value_ptr(payload);
  HeyValue *original = hey_llvm_compiler_node_read_index_value(node, hey_compiler_node_logical_field_id_cstr("text"));
  okay = okay && original && original->box_refs == 0 && original->kind == HEY_STRING && !strcmp(original->as.string_value, "fn probe()");
  hey_llvm_release_value_ptr(original);
  return okay;
}

static int observer_control(void) {
  hey_callback_ledger_begin();
  unsigned char *first = malloc(17), *second = calloc(3, 17);
  if (!first || !second) return 2;
  first[0] = 73;
  first = realloc(first, 79);
  if (!first || first[0] != 73 || second[0] != 0) return 2;
  free(first); free(second); free(NULL);
  LedgerStats control = hey_callback_ledger_end();
  if (control.error || control.live || control.allocations != 3 || control.frees != 3 ||
      control.malloc_calls != 1 || control.calloc_calls != 1 || control.realloc_calls != 1) {
    fprintf(stderr, "observer_control=FAIL error=%u alloc=%zu free=%zu live=%zu malloc=%zu calloc=%zu realloc=%zu\n",
      control.error, control.allocations, control.frees, control.live,
      control.malloc_calls, control.calloc_calls, control.realloc_calls);
    return 2;
  }
  return 0;
}

int main(int argc, char **argv) {
  if (argc != 2) return 2;
  char *end;
  long iterations = strtol(argv[1], &end, 10);
  if (*end || iterations < 1 || iterations > 4096) return 2;
  int control = observer_control();
  if (control) return control;
  hey_runtime_init();
  if (!hey_callback_test_storage_contract()) return 4;
  HeyValue *legacy = hey_llvm_json_parse_cstr(
    HEY_SDS_ARG("{\"kind\":\"fn\",\"source\":\"ledger.hey\",\"line\":1,\"text\":\"fn probe()\","
    "\"name\":\"probe\",\"params\":[],\"param_types\":[],\"return_type\":\"\",\"private\":false,\"body\":[]}"));
  HeyValue *node = hey_llvm_compiler_node_from_legacy_value(legacy);
  hey_llvm_release_value_ptr(legacy);
  if (!counted_bridge_contract(node)) return 4;
  for (long i = 0; i < 32; ++i) one_scope(node);
  size_t warm_cells = hey_callback_test_pool_drain();
  unsigned long long made_before, retired_before, made_after, retired_after;
  hey_callback_test_counts(&made_before, &retired_before);
  hey_callback_ledger_begin();
  for (long i = 0; i < iterations; ++i) one_scope(node);
  size_t parked_cells = hey_callback_test_pool_count();
  size_t drained_cells = hey_callback_test_pool_drain();
  hey_callback_test_counts(&made_after, &retired_after);
  LedgerStats measured = hey_callback_ledger_end();
  if (!warm_cells || !parked_cells || parked_cells != drained_cells) return 4;
  size_t boxes, names, other;
  hey_callback_ledger_survivors(sizeof(HeyValue), sizeof callback_name, &boxes, &names, &other);
  HeyValue *kind = hey_llvm_compiler_node_read_index_value(node, 0);
  int semantic_ok = kind && kind->kind == HEY_STRING && !strcmp(kind->as.string_value, "fn");
  hey_llvm_release_value_ptr(kind); hey_llvm_release_value_ptr(node);
  hey_runtime_shutdown();
  printf("callback_allocation_ledger iterations=%ld callbacks=%ld allocations=%zu frees=%zu live=%zu live_bytes=%zu live_boxes=%zu live_names=%zu live_other=%zu error=%u caller=node,callable-preserved view=stale observer_control=PASS\n",
    iterations, callbacks, measured.allocations, measured.frees, measured.live, measured.live_bytes,
    boxes, names, other, measured.error);
  printf("callback_owner_counters made=%llu retired=%llu warm_cells=%zu parked_cells=%zu drained_cells=%zu pooling=enabled\n",
    made_after - made_before, retired_after - retired_before, warm_cells, parked_cells, drained_cells);
  if (!semantic_ok || measured.error || !measured.allocations) {
    fputs("callback_allocation_ledger=INVALID missing-events-or-observer-error\n", stderr);
    return 2;
  }
  if (measured.live) {
    fputs("callback_allocation_ledger=RED observed-allocation-owners-survive-scope\n", stderr);
    return 1;
  }
  if (measured.frees != measured.allocations || measured.live_bytes || boxes || names || other) return 2;
  if (made_after - made_before != retired_after - retired_before) {
    fputs("callback_allocation_ledger=RED canonical-box-retirement-bypassed\n", stderr);
    return 3;
  }
  puts("callback_allocation_ledger=PASS actual-pool-drained-all-measured-owners-retired");
  return 0;
}
#endif
