// SPDX-License-Identifier: Apache-2.0
#ifndef HEY_RUNTIME_H
#define HEY_RUNTIME_H

#ifndef HEY_VERSION
#define HEY_VERSION "unknown"
#endif

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include "hey_brand.h"
#include "hey_str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct HeyActor HeyActor;
typedef struct HeyValue HeyValue;
typedef struct HeyJsonObject HeyJsonObject;
typedef struct HeyJsonArray HeyJsonArray;
typedef struct HeyBytesBacking HeyBytesBacking;
typedef struct HeyStringBacking HeyStringBacking;
typedef struct HeyIoHandle HeyIoHandle;
typedef struct HeyCallable HeyCallable;
/* A Hey String at the C boundary; see HEY STRING AT THE C BOUNDARY below. */
typedef struct HeySds { const char *data; } HeySds;
typedef struct HeyBigInt HeyBigInt;
typedef struct HeySecret HeySecret;
typedef struct HeyTensor HeyTensor;
typedef struct HeyNativeHandleBox HeyNativeHandleBox;
/* A record-MIR actor turn: it consumes the message, reads and writes the running actor's slots through
 * hey_llvm_actor_slot_value/hey_llvm_actor_slot_store, and returns nonzero while the actor continues. */
typedef long (*HeyRecordActorStepFn)(HeyValue *message);
typedef HeyValue *(*HeyLlvmWorkerFn)(HeyValue *message);

typedef enum {
  HEY_NIL = 0,
  HEY_STRING = 1,
  HEY_INT = 2,
  HEY_BOOL = 3,
  HEY_ACTOR = 4,
  HEY_STOP = 5,
  HEY_JSON = 6,
  HEY_ARRAY = 7,
  HEY_FLOAT = 8,
  HEY_BYTES = 9,
  HEY_IO_HANDLE = 10,
  HEY_CALLABLE = 11,
  HEY_ACTOR_DEFINITION = 12,
  /* An Int beyond i64 (L-LAN-30): an immutable reference-counted limb block. Never holds an i64-sized value. */
  HEY_BIGINT = 14,
  /* A String or Bytes that prints as [secret], refuses JSON and ordering, and compares in constant time (C6). */
  HEY_SECRET = 15,
  /* An immutable reference-counted contiguous N-D numeric tensor (f32/f64/i64) with AMX/Metal/CUDA dispatch. */
  HEY_TENSOR = 16,
  /* A typed native FFI handle box with immutable 64-bit type_id, type_name, finalizer, and liveness flag (L-TYP-08). */
  HEY_NATIVE_HANDLE = 17
} HeyKind;

#ifdef HEY_VALUE_LAYOUT_COMPACT16
typedef struct HeyCompactBytes {
  atomic_size_t refs;
  unsigned char *data;
  size_t length;
  HeyBytesBacking *backing;
} HeyCompactBytes;
#endif

struct HeyValue {
  HeyKind kind;
  /* Reference count of a heap box CELL, independent of its payload's backing
   * owner. Zero means sole-owned. Stack/aggregate HeyValues do not own cells.
   * Cell counts are non-atomic; thread handoff must isolate values rather than
   * share a box pointer. Canonical construction initializes this header and
   * hey_box_store preserves it when replacing an existing cell's payload. */
  unsigned int box_refs;
  union {
#ifdef HEY_VALUE_LAYOUT_COMPACT16
    /* L-PRF-15 Option B: Compact 16-byte HeyValue layout.
     * HEY_STRING: bit 0 == 1 => 7-byte inline SSO (tag = (len << 1) | 1, bytes[0..len));
     *             bit 0 == 0 => aligned SDS data pointer (or NULL for empty).
     * HEY_BYTES:  refcounted HeyCompactBytes * descriptor. */
    uint64_t str_compact;
    const char *str_sds;
    struct {
      unsigned char tag;
      unsigned char bytes[7];
    } str_inline;
    HeyCompactBytes *bytes_box;
#else
    /* The same canonical value used by typed compiled String operations.
     * Stored values own their bytes (short/static/owned); a BORROWED view must
     * be promoted before a box, collection or message takes ownership. */
    HeyStr str;
    struct {
      unsigned char *data;
      size_t length;
      HeyBytesBacking *backing;
    } bytes_value;
#endif
    long int_value;
    double float_value;
    int bool_value;
    HeyActor *actor_value;
    HeyJsonObject *json_value;
    HeyJsonArray *array_value;
    HeyIoHandle *io_handle_value;
    HeyCallable *callable_value;
    HeyBigInt *bigint_value;
    HeySecret *secret_value;
    HeyTensor *tensor_value;
    HeyNativeHandleBox *native_handle_value;
  } as;
};

#ifdef HEY_VALUE_LAYOUT_COMPACT16
_Static_assert(sizeof(HeyValue) == 16, "Compact16 HeyValue must be exactly 16 bytes");
_Static_assert(offsetof(HeyValue, as) == 8, "HeyValue payload starts at offset 8");
_Static_assert(sizeof(((HeyValue *)0)->as) == 8, "Compact16 HeyValue payload union is 8 bytes");
#else
_Static_assert(sizeof(HeyValue) == 32, "Default HeyValue is 32 bytes");
_Static_assert(offsetof(HeyValue, as) == 8, "HeyValue payload starts at offset 8");
_Static_assert(sizeof(((HeyValue *)0)->as) == 24, "HeyValue payload union is 24 bytes");
_Static_assert(sizeof(((HeyValue *)0)->as.str) == 16, "boxed String stores canonical HeyStr16");
_Static_assert(sizeof(HeyStr) <= sizeof(((HeyValue *)0)->as), "HeyStr fits the HeyValue payload");
_Static_assert(_Alignof(HeyStr) <= _Alignof(HeyValue), "HeyStr alignment fits the HeyValue payload");
#endif

/* Replace an existing heap cell's payload without copying the source's cell
 * header. Cell identity belongs to the destination. Fresh cell construction
 * instead initializes its header; inline aggregate fields and stack outputs
 * are ordinary values. The census derives assignment candidates from compiler
 * diagnostics and checks the reviewed destination-owner provenance. */
/* Consuming `_owned` shims require a uniquely owned cell. HEY_RC_ASSERT checks
 * that precondition without adding checks to ordinary shipping execution. */
void hey_box_assert_sole(const HeyValue *box, const char *site);

/* Consume the incoming value into an owning storage boundary. Borrowed String
 * views stay local; all stored Strings use the canonical owned/static/short form. */
static inline HeyValue hey_value_for_storage(HeyValue value) {
#ifndef HEY_VALUE_LAYOUT_COMPACT16
  if (value.kind == HEY_STRING && hey_str_class(&value.as.str) == HEY_STR_BORROWED)
    value.as.str = hey_str_to_owned(&value.as.str);
#endif
  value.box_refs = 0;
  return value;
}

static inline void hey_box_store(HeyValue *dst, HeyValue v) {
  unsigned int keep = dst->box_refs;
  *dst = hey_value_for_storage(v);
  dst->box_refs = keep;
}

void hey_runtime_init(void);
void hey_runtime_drain_actors(void);
void hey_runtime_shutdown(void);
void hey_runtime_set_argv(int argc, char **argv);
void hey_runtime_clear_error(void);
int hey_runtime_error_count(void);
void hey_runtime_error(const char *message);
/* A runtime error raised by compiled code; the message is a Hey String. */
/* Why a unit of work failed: the closed set of reason kinds (docket C2). Links, monitors, supervisors and Job
 * results carry the kind; the message is for people. hey_runtime_error raises the native kind (a runtime
 * operation refused its input); `fail` raises user. */
typedef enum HeyFailureKind {
  HEY_FAILURE_NATIVE = 0,
  HEY_FAILURE_ARITHMETIC,
  HEY_FAILURE_INDEX,
  HEY_FAILURE_KEY,
  HEY_FAILURE_CONVERSION,
  HEY_FAILURE_STACK_OVERFLOW,
  HEY_FAILURE_BUDGET,
  HEY_FAILURE_USER
} HeyFailureKind;
void hey_runtime_fail(HeyFailureKind kind, const char *message);
/* Borrow counted message data; copy the complete reason before any recovery
 * jump. Internal String diagnostics must not pass through a C-string length. */
void hey_runtime_fail_range(HeyFailureKind kind, const char *message, size_t length);
const char *hey_failure_kind_name(HeyFailureKind kind);
HeyFailureKind hey_runtime_last_failure_kind(void);
void hey_runtime_error_silence_push(void);
void hey_runtime_error_silence_pop(void);
/* A unit of work's recovery point: while one is pushed on a thread, a runtime error on that thread
 * jumps back to it instead of exiting the process or returning a made-up value, so nothing after the
 * error runs and only that unit fails. Per thread; units nest. Mark it right after the push:
 *
 *   HeyRuntimeRecovery recovery;
 *   hey_runtime_recovery_push(&recovery);
 *   if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) { hey_runtime_recovery_pop(&recovery, 1); ...the unit failed... }
 *   ...run the unit...
 *   hey_runtime_recovery_pop(&recovery, 0);
 *
 * The frames between the error and the mark are abandoned. A compiled frame that owns values registers
 * its owner slots (HeyFrameCleanup below), and the jump releases those; a value held only in a register
 * of an abandoned frame still leaks. Locals of the marking function that change after the mark must be
 * volatile (the setjmp rule). */
/* A compiled frame's owner slots. Pushed at frame entry and popped before every return, which releases its
 * own owners; only a recovery jump that abandons the frame releases them here, newest frame first, and nulls
 * each slot. One kind per slot: 'v' heap-box pointer, 'V' owned stack HeyValue,
 * 's' raw SDS boundary pointer. A V slot must be set to nil before its value is
 * transferred to a consuming callee; normal release also resets it before pop.
 * 'S' a stable 16-byte HeyStr owner shadow, 'a' Int array buffer,
 * 'f' a runtime-private malloc buffer released with free (never an SDS pointer).
 * 'b' a native-private unfinished HeyBuffer, disposed from its allocation base;
 * the slot points to the buffer struct, not its interior data pointer.
 * Compiled MIR admits only its canonical v/S shadow kinds. HeyStr shadows
 * are initialized/reset to empty; empty is a valid value, never a failure tag. */
typedef struct HeyFrameCleanup {
  struct HeyFrameCleanup *outer;
  void *const *slots;
  const char *kinds;
  long count;
} HeyFrameCleanup;
void hey_frame_cleanup_push(HeyFrameCleanup *frame, void *const *slots, const char *kinds, long count);
void hey_frame_cleanup_pop(HeyFrameCleanup *frame);
typedef struct HeyRuntimeRecovery {
  jmp_buf jump;
  struct HeyRuntimeRecovery *outer;
  HeyFrameCleanup *frames;
  int silence_depth;
  int probe_depth;
  void *region; /* the active region at the mark; a jump closes every region opened after it */
} HeyRuntimeRecovery;
/* _setjmp: on Darwin and glibc plain setjmp also saves the signal mask, a system call per unit.
 * musl declares no _setjmp under -std=c11, and its plain setjmp never saves the mask. */
#if defined(__APPLE__) || defined(__GLIBC__)
#define HEY_RUNTIME_RECOVERY_MARK(recovery) _setjmp((recovery)->jump)
#define HEY_RUNTIME_RECOVERY_LONGJMP(recovery) _longjmp((recovery)->jump, 1)
#else
#define HEY_RUNTIME_RECOVERY_MARK(recovery) setjmp((recovery)->jump)
#define HEY_RUNTIME_RECOVERY_LONGJMP(recovery) longjmp((recovery)->jump, 1)
#endif
void hey_runtime_recovery_push(HeyRuntimeRecovery *recovery);
/* `unwound` is 1 on the path the jump took: it restores the thread state the abandoned frames left behind. */
void hey_runtime_recovery_pop(HeyRuntimeRecovery *recovery, int unwound);
/* Run a compiled ordinary entry with a recovery mark live across its callback.
 * Success returns the callback's fixed-width status; unhandled failure returns
 * 70 after frame cleanup, preserving its reason. Active error probes and a
 * missing callback are rejected with 70 before invoking any callback. */
int64_t hey_runtime_run_entry(int64_t (*entry)(void));
/* After a catch that only cleaned up its own layer: jump on to the next recovery point out. With none,
 * it behaves as an error outside any unit (exit 70, or return in REPL mode). */
void hey_runtime_recovery_resume_outer(void);
/* The text of the last runtime error raised on this thread. */
/* Bounded legacy C-string preview; full recovery bytes use the counted accessor. */
const char *hey_runtime_last_error_message(void);
/* Safepoints (see hey_rt_errors.c): G lowers each MIR `safepoint` to `if (frame < hey_unit_guard) hey_safepoint_slow(site)`. */
enum { HEY_UNIT_REASON_NONE = 0, HEY_UNIT_REASON_STACK_OVERFLOW = 1, HEY_UNIT_REASON_TIMEOUT = 2, HEY_UNIT_REASON_STOPPED = 3, HEY_UNIT_REASON_CANCELLED = 4, HEY_UNIT_REASON_PREEMPT = 5 };
typedef struct HeyThreadErrors {
  HeyRuntimeRecovery *recovery;
  HeyRuntimeRecovery *count_errors_unit;
  HeyFrameCleanup *frames;
  int probe_depth;
  int count;
} HeyThreadErrors;
typedef struct HeyHotTls {
  HeyThreadErrors errors;
  _Atomic uintptr_t unit_guard;
  void *box_pool;
  void *zero_rc_arena;
} HeyHotTls;
extern _Thread_local HeyHotTls hey_hot_tls;
extern _Atomic uintptr_t hey_fast_unit_guard;
#define hey_unit_guard (hey_hot_tls.unit_guard)
#define hey_thread_errors (hey_hot_tls.errors)
extern _Thread_local _Atomic int hey_unit_reason;
extern _Atomic uint8_t hey_safepoint_armed;
extern uint8_t hey_array_fast_bypass;
extern _Atomic int hey_concurrent_user_threads;
void hey_safepoint_thread_start(void);
void hey_safepoint_slow(uint32_t site);
void hey_unit_fail_reason(int reason, uint32_t site);
/* A deadline on the running unit (a Job attempt, a request): when it passes, the watchdog sets this thread's
 * hey_unit_reason to TIMEOUT and raises its hey_unit_guard, so the unit's next safepoint fails that unit alone.
 * end is called on every exit of the unit, including the failure unwind; it accepts NULL. */
void *hey_unit_deadline_begin(unsigned long long timeout_ns);
void hey_unit_deadline_end(void *deadline);
void hey_runtime_error_range(const char *message, size_t length);
/* A probe asks whether a call raised a runtime error without failing the unit: inside a probe an error
 * returns to its caller, as in REPL mode, but only on this thread. end returns 1 when one was raised. */

HeyValue hey_nil(void);
HeyValue hey_string(const char *value);
/* Borrow exactly length bytes; the returned String owns its storage. */
HeyValue hey_string_from_range(const char *value, size_t length);
/* SDS STRINGS (docs/agents/sds-strings.md): the data pointer is the String; its header precedes it. */
HeyStringBacking *hey_sds_header(const char *data);
char *hey_sds_new(const char *bytes, size_t length);
/* A static, immortal SDS String literal for native C code that calls compiled-code entry points (fixtures,
 * hand-written drivers): the same layout as the emitter's literal globals -- a 32-byte header (immortal
 * reference count, base pointing at the bytes, length, capacity) then the bytes and NUL, 16-byte aligned. */
#define HEY_SDS(text) (__extension__ ({ \
  static struct { size_t refs; const char *base; size_t length; size_t cap_origin; char bytes[sizeof(text)]; } \
    __attribute__((aligned(16))) hey_sds_literal_ = {(size_t)1 << 62, hey_sds_literal_.bytes, sizeof(text) - 1, sizeof(text) - 1, text}; \
  (const char *)hey_sds_literal_.bytes; }))
/* A HEY STRING AT THE C BOUNDARY. A runtime entry point that receives a Hey String takes a HeySds, never a plain
 * `const char *`: DATA is an SDS data pointer whose header holds the length, so the length crosses into C and is
 * never measured again. Being a struct, a plain `char *` passed by mistake is a compile error; it is passed
 * exactly like a pointer (one register), so compiled code passes the `ptr` it already holds. A C caller builds
 * one with hey_sds_from_cstr for a C string at run time: that is where the length is first computed (the one
 * strlen), and the caller releases its .data with hey_sds_release. */
HeySds hey_sds_from_cstr(const char *text);
/* ONE LENGTH ACCESSOR. A Hey String's byte length is read through hey_string_length and nowhere else: `len`,
 * every runtime String operation, and compiled code (whose `len` calls the ABI symbol hey_sds_length, whose
 * body is this accessor). It reads only the stored size, never strlen. Today a String is stored two ways: a
 * raw SDS data pointer (the length lives in the header before the bytes) and a boxed HeyValue (str.length,
 * authoritative even for a borrowed view that has no header). The 16-byte German-string switch (WP12,
 * runtime/hey_str.h: HeyStr, whose length is hey_str_length) changes only this block. A `const char *` that
 * is not known to be an SDS String must never reach the char* arm: the header reader aborts on it. */
size_t hey_string_header_length(const char *data);
size_t hey_sds_length(const char *data);
size_t hey_sds_refs(const char *data);
void hey_sds_retain(const char *data);
void hey_sds_release(const char *data);
#ifdef HEY_VALUE_LAYOUT_COMPACT16
static inline int hey_value_str_is_inline(const HeyValue *value) {
  return (value->as.str_inline.tag & 1u) != 0u;
}
static inline size_t hey_string_value_length(const HeyValue *value) {
  if (hey_value_str_is_inline(value)) return (size_t)(value->as.str_inline.tag >> 1);
  return value->as.str_sds ? hey_sds_length(value->as.str_sds) : 0u;
}
static inline const char *hey_string_value_data(const HeyValue *value) {
  if (hey_value_str_is_inline(value)) return (const char *)value->as.str_inline.bytes;
  return value->as.str_sds ? value->as.str_sds : "";
}
static inline int hey_value_str_is_owned_sds(const HeyValue *value) {
  if (hey_value_str_is_inline(value) || !value->as.str_sds) return 0;
  return atomic_load_explicit(&hey_str_sds_header_of(value->as.str_sds)->refs, memory_order_relaxed) < HEY_STR_IMMORTAL_REFS;
}
static inline void hey_value_str_retain(const HeyValue *value) {
  if (!hey_value_str_is_inline(value) && value->as.str_sds) hey_sds_retain(value->as.str_sds);
}
static inline void hey_value_str_release(const HeyValue *value) {
  if (!hey_value_str_is_inline(value) && value->as.str_sds) hey_sds_release(value->as.str_sds);
}
static inline HeyStr hey_value_to_heystr_borrowed(const HeyValue *value) {
  return hey_str_borrow_bytes(hey_string_value_data(value), hey_string_value_length(value));
}
static inline HeyStr hey_value_to_heystr_owned(const HeyValue *value) {
  if (hey_value_str_is_inline(value)) {
    size_t n = (size_t)(value->as.str_inline.tag >> 1);
    HeyStr s = hey_str_empty();
    s.length = (uint32_t)n;
    if (n) memcpy(s.bytes, value->as.str_inline.bytes, n);
    return s;
  }
  return value->as.str_sds ? hey_str_from_sds(value->as.str_sds) : hey_str_empty();
}
static inline void hey_value_set_str_consume(HeyValue *dst, HeyStr s) {
  dst->kind = HEY_STRING;
  dst->box_refs = 0;
  dst->as.str_compact = 0;
  if (s.length <= 7u) {
    dst->as.str_inline.tag = (unsigned char)((s.length << 1) | 1u);
    if (s.length) memcpy(dst->as.str_inline.bytes, s.bytes, s.length);
    return;
  }
  HeyStrClass cls = hey_str_class(&s);
  if (cls == HEY_STR_OWNED || cls == HEY_STR_STATIC) {
    dst->as.str_sds = hey_str_data(&s);
    return;
  }
  dst->as.str_sds = hey_sds_new(hey_str_data(&s), s.length);
}
static inline int hey_value_str_eq(const HeyValue *a, const HeyValue *b) {
  if (a->as.str_compact == b->as.str_compact) return 1;
  size_t la = hey_string_value_length(a);
  size_t lb = hey_string_value_length(b);
  if (la != lb) return 0;
  return la == 0 || memcmp(hey_string_value_data(a), hey_string_value_data(b), la) == 0;
}
static inline int hey_value_str_cmp(const HeyValue *a, const HeyValue *b) {
  size_t la = hey_string_value_length(a), lb = hey_string_value_length(b);
  size_t shared = la < lb ? la : lb;
  if (shared) {
    int order = memcmp(hey_string_value_data(a), hey_string_value_data(b), shared);
    if (order) return order < 0 ? -1 : 1;
  }
  return (la > lb) - (la < lb);
}
static inline unsigned char *hey_bytes_value_data(const HeyValue *v) { return v->as.bytes_box ? v->as.bytes_box->data : NULL; }
static inline size_t hey_bytes_value_length(const HeyValue *v) { return v->as.bytes_box ? v->as.bytes_box->length : 0u; }
static inline HeyBytesBacking *hey_bytes_value_backing(const HeyValue *v) { return v->as.bytes_box ? v->as.bytes_box->backing : NULL; }
#else
static inline HEY_STR_ALWAYS_INLINE size_t hey_string_value_length(const HeyValue *value) { return hey_str_length(&value->as.str); }
/* Borrowed counted bytes: VALUE must remain at its stable address while the
 * pointer is used. This is not a NUL-terminated C-string conversion. */
static inline HEY_STR_ALWAYS_INLINE const char *hey_string_value_data(const HeyValue *value) { return hey_str_data(&value->as.str); }
static inline HEY_STR_ALWAYS_INLINE int hey_value_str_is_owned_sds(const HeyValue *value) { return hey_str_class(&value->as.str) == HEY_STR_OWNED; }
static inline HEY_STR_ALWAYS_INLINE void hey_value_str_retain(const HeyValue *value) { hey_str_retain(&value->as.str); }
static inline HEY_STR_ALWAYS_INLINE void hey_value_str_release(const HeyValue *value) { hey_str_release(&value->as.str); }
static inline HeyStr hey_value_to_heystr_borrowed(const HeyValue *value) { return value->as.str; }
static inline HeyStr hey_value_to_heystr_owned(const HeyValue *value) { return hey_str_to_owned(&value->as.str); }
static inline void hey_value_set_str_consume(HeyValue *dst, HeyStr s) {
  dst->kind = HEY_STRING;
  dst->box_refs = 0;
  dst->as.str = hey_str_class(&s) == HEY_STR_BORROWED ? hey_str_to_owned(&s) : s;
}
static inline int hey_value_str_eq(const HeyValue *a, const HeyValue *b) { return hey_str_eq(&a->as.str, &b->as.str); }
static inline int hey_value_str_cmp(const HeyValue *a, const HeyValue *b) { return hey_str_cmp(&a->as.str, &b->as.str); }
static inline unsigned char *hey_bytes_value_data(const HeyValue *v) { return v->as.bytes_value.data; }
static inline size_t hey_bytes_value_length(const HeyValue *v) { return v->as.bytes_value.length; }
static inline HeyBytesBacking *hey_bytes_value_backing(const HeyValue *v) { return v->as.bytes_value.backing; }
#endif
/* Caller-owned C-string lease; NULL refuses embedded NUL. Free *heap_out after use. */
const char *hey_string_value_cstr(const HeyValue *value, char *scratch, size_t scratch_size, char **heap_out);
/* strcmp-style ordering against a declared C string, without truncating the
 * counted Hey String at an embedded NUL. */
int hey_string_value_compare_cstr(const HeyValue *value, const char *literal);
#define hey_string_length(s) _Generic((s), \
  HeyValue *: hey_string_value_length, const HeyValue *: hey_string_value_length, \
  char *: hey_string_header_length, const char *: hey_string_header_length)(s)
char *hey_sds_append_unique(char *data, const char *bytes, size_t length);
char *hey_sds_concat(const char *left, size_t left_length, const char *right, size_t right_length);
char *hey_sds_concat_slack(const char *left, size_t left_length, const char *right, size_t right_length);
char *hey_sds_adopt(char *malloced);
char *hey_sds_from_value(const HeyValue *value);
HeyValue hey_sds_to_value(const char *data);
HeyValue hey_bytes_from_parts(const unsigned char *data, size_t length);
HeyValue hey_bytes_view(HeyValue bytes, size_t offset, size_t length);
HeyValue hey_bytes_from_hex_cstr(const char *hex);
HeyValue hey_int(long value);
HeyValue hey_float(double value);
HeyValue hey_bool(int value);
HeyValue hey_stop_value(void);
HeyValue hey_actor_value(HeyActor *actor);
/* A compiled callable owns a defining-unit adapter, never a name lookup.
 * argv and its boxes are borrowed for the call; the entry returns an owned box.
 * The runtime prepends captured arguments before entering this ABI. */
typedef HeyValue *(*HeyCallableEntry)(HeyValue **argv, long argc);
/* Callable effects are a mask over the definition's ORIGINAL parameter positions: bit i is set when parameter i
 * owns its argument (consume or update). A mask travels in a C long, so it names positions 0 to 30. */
/* How a compiled callable binds a call's arguments: by position, or by its declaration (keyword, rest or defaulted
 * parameters), when its entry is the spread-pair instance that takes one List and one Map. */
#define HEY_CALLABLE_BINDS_BY_POSITION 0
#define HEY_CALLABLE_BINDS_BY_DECLARATION 1
HeyValue hey_callable_named(const char *name, long arity);
HeyValue hey_actor_definition_direct(const char *name, long arity, HeyRecordActorStepFn step, int64_t state_count);
HeyValue hey_callable_bind(HeyValue callable, HeyValue bound_value);
const char *hey_callable_name(HeyValue value);
long hey_callable_arity(HeyValue value);
int hey_callable_is_actor_definition(HeyValue value);
HeyValue hey_callable_environment(HeyValue value);
long hey_callable_bound_count(HeyValue value);
HeyValue hey_reflection_function_builtin(HeyValue callable);
HeyValue hey_reflection_arity_builtin(HeyValue callable);
HeyValue hey_reflection_source_builtin(HeyValue callable);
HeyValue hey_reflection_source_location_builtin(HeyValue callable);
HeyValue hey_reflection_function_name_builtin(HeyValue callable);
HeyValue hey_eval_available_builtin(void);
HeyValue hey_eval_callable_builtin(HeyValue source);
HeyValue hey_eval_expression_builtin(HeyValue source);
HeyValue hey_eval_into_session_builtin(HeyValue source);
HeyValue hey_callable_bound_at(HeyValue value, long index);
HeyValue hey_allocations_value(void);
void hey_allocations_reset(void);
HeyValue hey_shape_value(HeyValue value);
HeyValue hey_shape_id_value(HeyValue value);
HeyValue hey_value_clone(HeyValue value);

void hey_value_release(HeyValue value);
int hey_value_is_stop(HeyValue value);
char *hey_value_to_owned_cstr(HeyValue value);

HeyValue hey_add(HeyValue left, HeyValue right);
HeyValue hey_sub(HeyValue left, HeyValue right);
HeyValue hey_mul(HeyValue left, HeyValue right);
HeyValue hey_div_op(HeyValue left, HeyValue right);
HeyValue hey_mod(HeyValue left, HeyValue right);
HeyValue hey_pow(HeyValue left, HeyValue right);
HeyValue hey_bitwise_and(HeyValue left, HeyValue right);
HeyValue hey_bitwise_or(HeyValue left, HeyValue right);
HeyValue hey_bitwise_xor(HeyValue left, HeyValue right);
HeyValue hey_shift_left(HeyValue left, HeyValue right);
HeyValue hey_shift_right(HeyValue left, HeyValue right);
/* T1: equality as an observation -- unlike hey_eq/hey_ne it neither clones nor releases; it peeks borrows and rejects on a tag mismatch. */
int hey_value_equal_borrowed(HeyValue left, HeyValue right);
HeyValue hey_neg(HeyValue value);
/* Big integers (L-LAN-30): Int has two runtime forms, HEY_INT and HEY_BIGINT; every result is canonical. The
 * *_any operations consume their operands and accept either form. */
int hey_value_is_int(HeyValue value);
int hey_int_is_canonical(HeyValue value);
/* The 4 GiB String cap: 1 when a String of this many bytes may exist. */
/* Secret (docket C6): construction, the one explicit reveal, and constant-time equality of two Secrets. */
HeyValue hey_secret_new_builtin(HeyValue value);
HeyValue hey_secret_reveal_builtin(HeyValue value);
void hey_secret_retain(HeySecret *secret);
void hey_secret_release(HeySecret *secret);
int hey_secret_equal(HeyValue left, HeyValue right);
/* Typed native FFI handles (L-TYP-08): runtime type_id tagging, finalizer, and use-after-close protection. */
#ifndef HEY_NATIVE_EXPORT
#if defined(_WIN32)
#define HEY_NATIVE_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define HEY_NATIVE_EXPORT __attribute__((visibility("default")))
#else
#define HEY_NATIVE_EXPORT
#endif
#endif
#ifndef HEY_NATIVE_HANDLE_FINALIZER_DEFINED
#define HEY_NATIVE_HANDLE_FINALIZER_DEFINED
typedef void (*HeyNativeHandleFinalizer)(void *ptr);
#endif
HEY_NATIVE_EXPORT uint64_t hey_native_v2_handle_type_id(const char *type_name);
HEY_NATIVE_EXPORT HeyValue hey_native_v2_handle_new_typed(const char *type_name, void *ptr, HeyNativeHandleFinalizer fin);
HEY_NATIVE_EXPORT int hey_native_v2_handle_unwrap_typed(HeyValue val, const char *expected_type_name, void **out_ptr);
HEY_NATIVE_EXPORT const char *hey_native_v2_handle_type_name(HeyValue val);
HEY_NATIVE_EXPORT int hey_native_v2_handle_close(HeyValue val);
HeyValue hey_int_add_any(HeyValue left, HeyValue right);
HeyValue hey_int_sub_any(HeyValue left, HeyValue right);
HeyValue hey_int_mul_any(HeyValue left, HeyValue right);
HeyValue hey_int_div_any(HeyValue left, HeyValue right);
HeyValue hey_int_mod_any(HeyValue left, HeyValue right);
HeyValue hey_int_neg_any(HeyValue value);
HeyValue hey_int_pow_any(HeyValue base, HeyValue exponent);
HeyValue hey_int_shl_any(HeyValue value, long count);
HeyValue hey_int_shr_any(HeyValue value, long count);
int hey_int_compare_any(HeyValue left, HeyValue right);
int hey_int_compare_double(HeyValue left, double right);
void hey_bigint_retain(HeyBigInt *b);
void hey_bigint_release(HeyBigInt *b);
char *hey_bigint_to_decimal(const HeyBigInt *b);
/* On 1, writes an owned logical HeyValue to caller's nonnull ordinary fresh/empty out slot
 * (no live payload, not an existing heap box); caller releases it. On 0, out is unchanged. */
int hey_bigint_parse_decimal(const char *text, size_t length, HeyValue *out);
int hey_bigint_to_double(const HeyBigInt *b, double *out);
HeyValue *hey_llvm_int_pow_value(long a, long b);
HeyValue *hey_llvm_i64_to_mi(int64_t value);
int64_t hey_llvm_mi_to_i64(HeyValue *value);
int64_t hey_llvm_arg_mi_to_i64(HeyValue *value);
HeyValue *hey_llvm_mi_to_dynamic(HeyValue *value);
HeyValue *hey_llvm_mi_consume_to_dynamic(HeyValue *value);
HeyValue *hey_llvm_checked_mi_value(HeyValue *value);
HeyValue *hey_llvm_checked_arg_mi_value(HeyValue *value);
double hey_llvm_mi_to_f64(HeyValue *value);
HeyStr hey_llvm_i64_to_str(int64_t value);
HeyStr hey_llvm_f64_to_str(double value);
HeyStr hey_llvm_bool_to_str(int64_t value);
HeyStr hey_llvm_mi_to_str(HeyValue *value);
HeyValue *hey_llvm_i64_add_mi(int64_t a, int64_t b);
HeyValue *hey_llvm_i64_sub_mi(int64_t a, int64_t b);
HeyValue *hey_llvm_i64_mul_mi(int64_t a, int64_t b);
HeyValue *hey_llvm_i64_div_mi(int64_t a, int64_t b);
HeyValue *hey_llvm_i64_neg_mi(int64_t a);
HeyValue *hey_llvm_i64_shl_mi(int64_t a, int64_t n);
HeyValue *hey_llvm_mi_add(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_mi_sub(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_mi_mul(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_mi_div(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_mi_mod(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_mi_neg(HeyValue *value);
int64_t hey_llvm_mi_equal(HeyValue *left, HeyValue *right);
int64_t hey_llvm_mi_not_equal(HeyValue *left, HeyValue *right);
int64_t hey_llvm_mi_less(HeyValue *left, HeyValue *right);
int64_t hey_llvm_mi_less_equal(HeyValue *left, HeyValue *right);
int64_t hey_llvm_mi_greater(HeyValue *left, HeyValue *right);
int64_t hey_llvm_mi_greater_equal(HeyValue *left, HeyValue *right);
int hey_truthy(HeyValue value);
void hey_sleep_ms(HeyValue value);
void hey_says(HeyValue value);
void hey_print(HeyValue value);
void hey_warn(HeyValue value);
void hey_write_mode(HeyValue target, HeyValue value, HeyValue mode);
void hey_log(HeyValue path, HeyValue value);
HeyValue hey_read(HeyValue source);
/* Consuming twin of hey_read: reads the source, then releases it. */
HeyValue hey_read_mode(HeyValue source, HeyValue mode);
HeyValue hey_file_value(HeyValue path, HeyValue mode);
HeyValue hey_pipe_value(HeyValue command, HeyValue mode);
HeyValue hey_file_open_builtin(HeyValue path, HeyValue mode);
HeyValue hey_file_lock_exclusive_builtin(HeyValue handle);
/* Actor-owned-IO (v1), structural transfer. Io.into_actor(handle) is intercepted by the interpreter, which
   BORROWS the source binding (no clone) so sole-ownership is the true refs==1, then arms it: use the *_borrowed
   form for a bound identifier (returns an armed clone to carry across; leaves the slot armed), the *_owned form
   for a temporary (arms and returns it). Both set *ok=0 and raise on a non-handle / poisoned / aliased source. */
/* Committed-crossing gate for a governed io-handle: structurally TAKE an armed handle (poison the source) or
   reject an unarmed/already-moved one. Called by hey_value_isolate_owned and the interpreter spawn path. */
HeyValue hey_io_handle_cross_actor_boundary(HeyValue value);
int hey_io_handle_is_governed_value(HeyValue value);
int hey_io_handle_is_transfer_armed(HeyValue value);
void hey_io_handle_disarm_transfer(HeyValue value);
HeyValue *hey_llvm_io_into_actor_borrowed(HeyValue *handle);
HeyValue hey_stream_read_builtin(HeyValue handle, HeyValue max_bytes);
HeyValue hey_stream_read_exact_builtin(HeyValue handle, HeyValue count);
HeyValue hey_stream_read_until_builtin(HeyValue handle, HeyValue delimiter, HeyValue limit);
HeyValue hey_stream_write_builtin(HeyValue handle, HeyValue value);
HeyValue hey_stream_write_all_builtin(HeyValue handle, HeyValue value);
HeyValue hey_stream_flush_builtin(HeyValue handle);
HeyValue hey_stream_close_builtin(HeyValue handle);
HeyValue hey_stream_eof_builtin(HeyValue handle);
HeyValue hey_stream_closed_builtin(HeyValue handle);
HeyValue hey_io_terminal_builtin(HeyValue stream);
HeyValue hey_stream_set_timeout_builtin(HeyValue handle, HeyValue timeout_ms);
HeyValue hey_file_seek_builtin(HeyValue handle, HeyValue offset, HeyValue origin);
HeyValue hey_file_tell_builtin(HeyValue handle);
HeyValue hey_file_read_at_builtin(HeyValue handle, HeyValue offset, HeyValue count);
HeyValue hey_file_write_at_builtin(HeyValue handle, HeyValue offset, HeyValue value);
HeyValue hey_file_truncate_builtin(HeyValue handle, HeyValue size);
HeyValue hey_file_sync_builtin(HeyValue handle);
HeyValue hey_process_spawn_builtin(HeyValue args, HeyValue options);
HeyValue hey_net_listen_builtin(HeyValue host, HeyValue port, HeyValue options);
HeyValue hey_net_connect_builtin(HeyValue host, HeyValue port, HeyValue options);
HeyValue hey_listener_accept_builtin(HeyValue listener, HeyValue timeout_ms);
HeyValue hey_connection_shutdown_builtin(HeyValue connection, HeyValue direction);
HeyValue hey_connection_address_builtin(HeyValue connection, HeyValue which);
HeyValue hey_connection_set_nodelay_builtin(HeyValue connection, HeyValue enabled);
HeyValue hey_udp_bind_builtin(HeyValue host, HeyValue port);
HeyValue hey_udp_send_to_builtin(HeyValue socket, HeyValue data, HeyValue host, HeyValue port);
HeyValue hey_udp_recv_from_builtin(HeyValue socket, HeyValue max_bytes, HeyValue timeout_ms);
HeyValue hey_cancel_token_builtin(void);
HeyValue hey_cancel_builtin(HeyValue token);
HeyValue hey_io_cancel_on_signals_builtin(HeyValue token, HeyValue signals);
HeyValue hey_io_select_builtin(HeyValue handles, HeyValue timeout_ms);
HeyValue hey_io_select_async_builtin(HeyValue handles, HeyValue timeout_ms, HeyValue watcher, HeyValue tag);
HeyValue hey_io_reactor_backend_builtin(void);
HeyValue hey_tls_available_builtin(void);
HeyValue hey_tls_provider_builtin(void);
HeyValue hey_tls_provider_version_builtin(void);
HeyValue hey_tls_connect_builtin(HeyValue host, HeyValue port, HeyValue options);
HeyValue hey_tls_listen_builtin(HeyValue host, HeyValue port, HeyValue options);
HeyValue hey_tls_accept_builtin(HeyValue listener, HeyValue options);
HeyValue hey_tls_info_builtin(HeyValue connection);
HeyValue hey_child_wait_builtin(HeyValue child, HeyValue timeout_ms);
HeyValue hey_child_poll_builtin(HeyValue child);
HeyValue hey_child_terminate_builtin(HeyValue child);
HeyValue hey_child_kill_builtin(HeyValue child);
HeyValue hey_child_pid_builtin(HeyValue child);
HeyValue hey_process_signal_builtin(HeyValue target, HeyValue sig);
HeyValue hey_pipes_create_builtin(HeyValue capacity);
HeyValue hey_stdin_value(void);
HeyValue hey_stdout_value(void);
HeyValue hey_stderr_value(void);
HeyValue hey_argv_value(void);
void hey_fail(HeyValue value);
HeyValue hey_debug_fail_at_builtin(HeyValue file, HeyValue line, HeyValue column, HeyValue function_name, HeyValue message);
void hey_fail_diagnostic(HeyValue diagnostic);
void hey_llvm_fail_value(HeyValue *value);
void hey_llvm_fail_borrowed_value(HeyValue *value);
/* MIR's raw String failure operand: the owned variant discharges its SDS
 * before publication can abandon the frame; the borrowed variant leaves it. */
void *hey_region_push(void);
void hey_region_pop(void *region);
void hey_region_mark_zero_rc(void *region);
void hey_region_reset_mark(void *region);
void *hey_region_token_arena(void *region);
void *hey_region_fiber_save(void);
void hey_region_fiber_restore(void *parked);
HeyValue *hey_llvm_region_promote_value(HeyValue *value);
HeyStr hey_llvm_region_promote_str(const HeyStr *value);
HeyValue *hey_runtime_box_value(HeyValue value);
HeyValue *hey_llvm_debug_fail_at_borrowed_value(HeyValue *file, long line, long column, HeyValue *function_name, HeyValue *message);

HeyValue hey_range_until(HeyValue start, HeyValue stop);
HeyValue hey_range_closed(HeyValue start, HeyValue stop);
HeyValue hey_json_get_key(HeyValue object, const char *key);
HeyValue hey_json_put(HeyValue object, HeyValue key, HeyValue value);
HeyValue hey_json_put_key(HeyValue object, const char *key, HeyValue value);
HeyValue hey_json_stringify(HeyValue value);
HeyValue hey_json_stringify_canonical(HeyValue value);
HeyValue hey_json_array_new_values(size_t count, HeyValue values[]);
HeyValue hey_json_empty_array(void);
HeyValue hey_json_empty_object(void);
HeyValue hey_json_push(HeyValue collection, HeyValue value);
HeyValue hey_json_len(HeyValue value);
HeyValue hey_json_delete(HeyValue collection, HeyValue key);
HeyValue hey_json_keys(HeyValue value);
HeyValue hey_json_values(HeyValue value);
HeyValue hey_json_entries(HeyValue value);

/* Bare-dot `value.items` only -- own key wins over the entries receiver. */
/* A present key wins at its own access site: the whole bare-dot native accessor protocol, one primitive. */
/* Thin Web PAL: socket/worker loop, longevity monitor, and OS-thread handler deadline watchdog. */
typedef HeyValue (*HeyWebHandlerFn)(const char *name, HeyValue callable, HeyValue request, int *ok);
typedef HeyValue (*HeyWebServeDispatchFn)(HeyValue dispatch_fn, HeyValue *armed, HeyValue *raw, HeyValue *peer);
HeyValue hey_web_call_contained(HeyWebHandlerFn handler, const char *name, HeyValue callable, HeyValue request, int *ok,
                                HeyValue route, int *failed);
HeyValue hey_web_raw_string_borrowed(HeyValue raw);
HeyValue hey_web_call_contained_with_handler(HeyWebHandlerFn handler, HeyValue callable, HeyValue request,
                                             HeyValue route, HeyValue mw_name, HeyValue silence);
HeyValue hey_web_call_contained_borrowed(HeyValue callable, HeyValue request, HeyValue route, HeyValue mw_name, HeyValue silence);
HeyValue hey_web_serve_pal_with_invoker(HeyValue dispatch_fn, HeyValue armed, HeyValue capture_peer,
                                        HeyValue options, HeyWebServeDispatchFn invoker);
HeyValue hey_web_serve_pal_borrowed(HeyValue dispatch_fn, HeyValue armed, HeyValue capture_peer, HeyValue options);
HeyValue *hey_llvm_web_raw_string_value(HeyValue *raw);
HeyValue *hey_llvm_web_parse_raw_checked_value(HeyValue *raw, HeyValue *peer);
HeyValue *hey_llvm_web_call_contained_value(HeyValue *callable, HeyValue *request, HeyValue *route, HeyValue *mw_name, HeyValue *silence);
HeyValue *hey_llvm_web_call_route_value(HeyValue *callable, HeyValue *request, HeyValue *route, HeyValue *recover_on);
HeyValue *hey_llvm_web_serve_pal_value(HeyValue *dispatch_fn, HeyValue *armed, HeyValue *capture_peer, HeyValue *options);
HeyValue hey_lines_builtin(HeyValue source);
HeyValue hey_path_exists_builtin(HeyValue path);
HeyValue hey_crypto_sha256_text_builtin(HeyValue text);
HeyValue hey_crypto_sha256_file_builtin(HeyValue path);
HeyValue hey_crypto_random_bytes_builtin(HeyValue count);
HeyValue hey_crypto_scrypt_builtin(HeyValue passphrase, HeyValue salt);
HeyValue hey_crypto_argon2id_builtin(HeyValue passphrase, HeyValue salt);
HeyValue hey_crypto_pbkdf2_builtin(HeyValue passphrase, HeyValue salt);
int hey_crypto_pbkdf2_sha256_portable(const unsigned char *password, size_t password_len,
                                      const unsigned char *salt, size_t salt_len,
                                      unsigned int iterations, unsigned char *out, size_t out_len);
HeyValue hey_crypto_aes256_gcm_encrypt_builtin(HeyValue key, HeyValue plaintext, HeyValue aad);
HeyValue hey_crypto_aes256_gcm_decrypt_builtin(HeyValue key, HeyValue nonce, HeyValue ciphertext, HeyValue tag, HeyValue aad);
HeyValue hey_crypto_constant_time_equal_builtin(HeyValue left, HeyValue right);
int hey_sha256_file_hex(const char *path, char out[65], char *error, size_t error_len);
HeyValue hey_net_listen_loopback_builtin(void);
HeyValue hey_net_connect_loopback_builtin(HeyValue listener);
HeyValue hey_net_connect_host_builtin(HeyValue host, HeyValue port);
HeyValue hey_net_accept_one_builtin(HeyValue listener);
HeyValue hey_net_accept_one_timeout_builtin(HeyValue listener, HeyValue timeout_ms);
HeyValue hey_net_write_all_builtin(HeyValue connection, HeyValue text);
HeyValue hey_net_write_all_timeout_builtin(HeyValue connection, HeyValue text, HeyValue timeout_ms);
HeyValue hey_net_write_stream_builtin(HeyValue connection, HeyValue stream, HeyValue timeout_ms);
HeyValue hey_net_read_some_builtin(HeyValue connection, HeyValue max_bytes);
HeyValue hey_net_read_some_timeout_builtin(HeyValue connection, HeyValue max_bytes, HeyValue timeout_ms);
HeyValue hey_net_read_exact_timeout_builtin(HeyValue connection, HeyValue byte_count, HeyValue timeout_ms);
HeyValue hey_net_close_fd_builtin(HeyValue connection);
HeyValue hey_path_is_dir_builtin(HeyValue path);
HeyValue hey_path_is_file_builtin(HeyValue path);
HeyValue hey_path_metadata_builtin(HeyValue path);
HeyValue hey_path_ensure_dir_builtin(HeyValue path);
HeyValue hey_path_temp_dir_builtin(HeyValue parent, HeyValue prefix);
HeyValue hey_native_open_builtin(HeyValue path, HeyValue descriptor_symbol);
HeyValue hey_native_status_builtin(HeyValue handle);
HeyValue hey_native_call_builtin(HeyValue handle, HeyValue function, HeyValue arguments, HeyValue allow_blocking);
HeyValue hey_native_close_builtin(HeyValue handle);
typedef const void *(*HeyNativeJitCompileFn)(
  const char *ir_text,
  size_t ir_len,
  const char *descriptor_symbol,
  char *error_buf,
  size_t error_len
);
void hey_native_register_jit_compiler(HeyNativeJitCompileFn fn);
HeyValue hey_path_move_builtin(HeyValue source, HeyValue dest);
HeyValue hey_path_make_executable_builtin(HeyValue path);
HeyValue hey_path_write_atomic_builtin(HeyValue path, HeyValue text);
HeyValue hey_path_entries_builtin(HeyValue path);
HeyValue hey_read_range_builtin(HeyValue path, HeyValue offset, HeyValue count);
HeyValue hey_read_bytes_range_builtin(HeyValue path, HeyValue offset, HeyValue count);
HeyValue hey_map_readonly_builtin(HeyValue path);
HeyValue hey_io_open_mapping_builtin(HeyValue path);
HeyValue hey_io_mapping_bytes_builtin(HeyValue handle);
HeyValue hey_io_mapping_slice_builtin(HeyValue handle, HeyValue start, HeyValue finish);
HeyValue hey_io_capabilities_builtin(HeyValue handle);
HeyValue hey_map_increment_builtin(HeyValue map, HeyValue key, HeyValue delta);
long hey_cpu_count_builtin(void);
long hey_memory_total_bytes_builtin(void);
long hey_memory_available_bytes_builtin(void);
long hey_memory_rss_bytes_builtin(void);
/* Memory-pressure sample: NOT rss and not user-facing; 0 means 'could not measure' and the contract forbids a silent resident fallback. */
long hey_memory_kill_pressure_bytes_builtin(void);

/* The limit the killer compares against: cgroup memory.max else physical RAM; 0 means 'could not determine' (never invented); dedicated_out is 1 only for a per-container budget. */
unsigned long long hey_memory_governing_limit_bytes(int *dedicated_out);

/* Generic scalar/key read helpers for the LLVM backend's boxed lowering; benchmark-specific helpers must not be added here as proof shortcuts. */
long hey_llvm_json_get_key_i64(HeyValue *object, const char *key);
void hey_llvm_release_value_ptr(HeyValue *value);
HeyValue *hey_llvm_box_retain(HeyValue *value);
HeyValue *hey_llvm_global_slot_load(void *slot_ptr);
HeyValue *hey_llvm_global_slot_load_lazy(void *slot_ptr, uint8_t *state_ptr, void (*init_fn)(void));
void hey_llvm_global_slot_store(void *slot_ptr, HeyValue *value);
void hey_llvm_release_string_ptr(char *text);
void hey_llvm_says_bool(long value);
void hey_llvm_says_f64(double value);
void hey_llvm_print_f64(double value);
void hey_llvm_write_value(HeyValue *value);
void hey_llvm_write_target_value(HeyValue *target, HeyValue *value);
void hey_llvm_write_mode_value(HeyValue *target, HeyValue *value, HeyValue *mode);
void hey_llvm_log_value(HeyValue *path, HeyValue *value);
long hey_llvm_value_starts_with_i64(HeyValue *text, HeyValue *prefix);
long hey_llvm_text_byte_at_boxed_i64(HeyValue *text, HeyValue *index);
int64_t hey_llvm_text_byte_at_str_i64(const HeyStr *text, int64_t index);
int64_t hey_llvm_text_byte_at_value_i64(HeyValue *text, int64_t index);
long hey_llvm_text_starts_with_at_boxed_i64(HeyValue *text, HeyValue *prefix, HeyValue *index);
int64_t hey_llvm_text_starts_with_at_str_i64(const HeyStr *text, const HeyStr *prefix, int64_t index);
int64_t hey_llvm_text_find_byte_below_or2_str_i64(const HeyStr *text, int64_t start, int64_t below, int64_t b1, int64_t b2);
int64_t hey_llvm_text_find_byte_in_set_str_i64(const HeyStr *text, int64_t start, const HeyStr *set);
HeyValue *hey_llvm_split_boxed_value(HeyValue *text, HeyValue *separator);
long hey_llvm_parse_fixed_boxed_i64(HeyValue *text, HeyValue *scale);
HeyValue *hey_llvm_slice_boxed_value(HeyValue *value, HeyValue *start, HeyValue *count);
long hey_llvm_value_ends_with_i64(HeyValue *text, HeyValue *suffix);
HeyValue *hey_llvm_io_file_value(HeyValue *path, HeyValue *mode);
HeyValue *hey_llvm_io_pipe_value(HeyValue *command, HeyValue *mode);
HeyValue *hey_llvm_read_value(HeyValue *source);
HeyValue *hey_llvm_read_lines_value(HeyValue *source);
HeyValue *hey_llvm_command_value(const char *command);
HeyValue *hey_llvm_command_argv_value(HeyValue *argv);
HeyValue *hey_llvm_command_argv_timeout_value(HeyValue *argv, long timeout_ms);
char *hey_llvm_env_executable_path_string(void);
char *hey_llvm_env_cwd_string(void);
char *hey_llvm_env_get_string(const char *name);
HeyValue *hey_llvm_allocations_value(void);
HeyValue *hey_llvm_allocations_reset_value(void);
HeyStr hey_llvm_type_value_string(HeyValue *value);
/* Copies the complete byte range into a fresh owning box (NULL gives empty). */
HeyValue *hey_llvm_string_range_value(const char *value, size_t length);
HeyValue *hey_llvm_int_value(int64_t value);
HeyValue *hey_llvm_bool_value(int64_t value);
HeyValue *hey_llvm_callable_described_value(const char *name, long arity, HeyCallableEntry entry, long effects, long kind,
                                            const char *source, const char *source_path, long source_line,
                                            long binding);
HeyValue *hey_llvm_callable_described_decl_value(const char *name, long arity, HeyCallableEntry entry, long effects,
                                                 long kind, const char *source, const char *source_path,
                                                 long source_line, long binding, long min_pos, long max_pos);
HeyValue *hey_llvm_callable_invoke(HeyValue *callable, HeyValue **argv, long argc);
/* Fixed-signature adapters for the existing unary/binary runtime callback APIs. */
/* MIR4210: borrowed callable and argument vector, owned result; errors name the callee as written. */
HeyValue *hey_llvm_callable_call_value(HeyValue *callable, const char *callee, HeyValue **argv, long argc);
HeyValue *hey_llvm_callable_call_packed_value(HeyValue *callable, const char *callee, HeyValue *positional_box,
                                              HeyValue *named_box);
HeyValue *hey_llvm_actor_definition_value(const char *name, int64_t arity, HeyRecordActorStepFn step, int64_t state_count);
HeyValue *hey_llvm_callable_bind_value(HeyValue *callable, HeyValue *bound_value);

HeyValue *hey_llvm_reflection_function_value(HeyValue *callable);
HeyValue *hey_llvm_reflection_arity_value(HeyValue *callable);
HeyValue *hey_llvm_reflection_source_value(HeyValue *callable);
HeyValue *hey_llvm_reflection_source_location_value(HeyValue *callable);
HeyValue *hey_llvm_reflection_function_name_value(HeyValue *callable);
void hey_mir_rt_register_reflection_modules(const char *json, int64_t len);
HeyValue *hey_llvm_reflection_modules_json_value(void);
HeyValue *hey_llvm_eval_available_value(void);
HeyValue *hey_llvm_eval_callable_value(HeyValue *source);
HeyValue *hey_llvm_eval_expression_value(HeyValue *source);
HeyValue *hey_llvm_eval_into_session_value(HeyValue *source);
HeyValue *hey_llvm_range_until_value(long start, long stop);
HeyValue hey_text_code_points(const char *text, size_t length);
HeyValue *hey_llvm_command_env_argv_value(HeyValue *env, HeyValue *argv);
HeyValue *hey_llvm_process_exec_env_argv_value(HeyValue *env, HeyValue *argv);
HeyValue *hey_llvm_crypto_sha256_file_value(const char *path);
HeyValue *hey_llvm_crypto_random_bytes_value(long count);
HeyValue *hey_llvm_crypto_scrypt_boxed_value(HeyValue *passphrase, HeyValue *salt);
HeyValue *hey_llvm_crypto_argon2id_boxed_value(HeyValue *passphrase, HeyValue *salt);
HeyValue *hey_llvm_crypto_pbkdf2_boxed_value(HeyValue *passphrase, HeyValue *salt);
char *hey_llvm_sha256_text_boxed_string(HeyValue *text);
HeyValue *hey_llvm_crypto_aes256_gcm_encrypt_value(HeyValue *key, HeyValue *plaintext, HeyValue *aad);
HeyValue *hey_llvm_crypto_aes256_gcm_decrypt_value(HeyValue *key, HeyValue *nonce, HeyValue *ciphertext, HeyValue *tag, HeyValue *aad);
HeyValue *hey_llvm_crypto_constant_time_equal_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_net_listen_loopback_value(void);
HeyValue *hey_llvm_net_connect_loopback_value(HeyValue *listener);
HeyValue *hey_llvm_net_connect_host_value(const char *host, long port);
HeyValue *hey_llvm_net_accept_one_value(HeyValue *listener);
HeyValue *hey_llvm_net_accept_one_timeout_value(HeyValue *listener, long timeout_ms);
HeyValue *hey_llvm_net_write_all_boxed_value(HeyValue *connection, HeyValue *text);
HeyValue *hey_llvm_net_write_all_timeout_boxed_value(HeyValue *connection, HeyValue *text, long timeout_ms);
HeyValue *hey_llvm_net_write_stream_value(HeyValue *connection, HeyValue *stream, long timeout_ms);
HeyValue *hey_llvm_net_read_some_value(HeyValue *connection, long max_bytes);
HeyValue *hey_llvm_net_read_some_timeout_value(HeyValue *connection, long max_bytes, long timeout_ms);
HeyValue *hey_llvm_net_read_exact_timeout_value(HeyValue *connection, long byte_count, long timeout_ms);
HeyValue *hey_llvm_net_close_fd_value(HeyValue *connection);
char *hey_llvm_value_to_string_cstr(HeyValue *value);
HeyStr hey_llvm_to_s_value_string(HeyValue *value);
/* Borrows the caller box; returns a fresh owned String box with stored length. */
HeyValue *hey_llvm_to_s_borrowed_value(HeyValue *value);
long hey_llvm_value_to_i64(HeyValue *value);
long hey_llvm_dot_property_i64(HeyValue *object, const char *name);
/* Lever-3 unboxed i64 arrays: a self-contained {len,cap,data} buffer that is NOT a HeyValue and never reaches a generic shim. The emitter proves a local is homogeneous-i64 and non-escaping before it holds one of these; every other array stays boxed. */
/* `if <boxed>` takes the BOOLEAN conversion below, not the numeric one above; see hey_rt_bigint.c for why widening the numeric one is not an option. */
int64_t hey_llvm_truthy_i64(HeyValue *value);
int64_t hey_llvm_checked_bool_i64(HeyValue *value);
int64_t hey_llvm_checked_arg_bool_i64(HeyValue *value);
HeyStr hey_llvm_checked_string_value(HeyValue *value);
HeyStr hey_llvm_checked_arg_string_value(HeyValue *value);
HeyValue *hey_llvm_int_literal_range_value(const char *digits, int64_t length);
void hey_llvm_actor_name_register(const char *label, HeyRecordActorStepFn step, int64_t state_count, int64_t parameter_count);
HeyValue *hey_llvm_actor_spawn_named(HeyValue *name);
HeyValue *hey_llvm_actor_supervise_named(HeyValue *name, HeyValue *maximum);
long hey_llvm_checked_int_i64(HeyValue *value);
long hey_llvm_checked_arg_int_i64(HeyValue *value);
long hey_llvm_range_bound_i64(HeyValue *value);
double hey_llvm_checked_float_f64(HeyValue *value);
double hey_llvm_checked_arg_float_f64(HeyValue *value);
double hey_llvm_float_pow_f64(double base, double exponent);
int64_t hey_llvm_numeric_equal(HeyValue *left, HeyValue *right);
int64_t hey_llvm_numeric_not_equal(HeyValue *left, HeyValue *right);
int64_t hey_llvm_numeric_less(HeyValue *left, HeyValue *right);
int64_t hey_llvm_numeric_less_equal(HeyValue *left, HeyValue *right);
int64_t hey_llvm_numeric_greater(HeyValue *left, HeyValue *right);
int64_t hey_llvm_numeric_greater_equal(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_nil_value(void);
HeyValue *hey_llvm_value_clone_ptr(HeyValue *value);
HeyValue *hey_llvm_read_async_value(HeyValue *source, HeyValue *watcher);
long hey_llvm_value_is_file_i64(HeyValue *path);
long hey_llvm_value_is_dir_i64(HeyValue *path);
HeyValue *hey_llvm_path_write_atomic_value(HeyValue *path, HeyValue *text);
HeyValue *hey_llvm_path_move_value(HeyValue *source, HeyValue *destination);
HeyValue *hey_llvm_path_entries_value(HeyValue *path);
HeyValue *hey_llvm_path_metadata_value(const char *path);
HeyValue *hey_llvm_path_ensure_dir_value(const char *path);
HeyValue *hey_llvm_add_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_add_value_take_left(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_mul_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_sub_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_div_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_mod_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_mod_value_take_left(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_pow_value(HeyValue *left, HeyValue *right);
/* These adapters borrow operands and return one owned heap box. */
HeyValue *hey_llvm_float_value(double value);
HeyValue *hey_llvm_neg_value(HeyValue *value);
int64_t hey_llvm_value_equal_i64(HeyValue *left, HeyValue *right);
int64_t hey_llvm_value_not_equal_i64(HeyValue *left, HeyValue *right);
int64_t hey_llvm_value_is_nil_i64(HeyValue *value);
int64_t hey_llvm_value_is_not_nil_i64(HeyValue *value);
int64_t hey_llvm_value_less_i64(HeyValue *left, HeyValue *right);
int64_t hey_llvm_value_less_equal_i64(HeyValue *left, HeyValue *right);
int64_t hey_llvm_value_greater_i64(HeyValue *left, HeyValue *right);
int64_t hey_llvm_value_greater_equal_i64(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_bitwise_and_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_bitwise_or_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_bitwise_xor_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_shift_left_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_shift_right_value(HeyValue *left, HeyValue *right);
long hey_llvm_value_to_i_boxed_base64(HeyValue *value, HeyValue *base);
long hey_llvm_value_to_i_base64(HeyValue *value, long base);
HeyValue *hey_llvm_int_cast_borrowed_value(HeyValue *value);
HeyValue *hey_llvm_int_cast_base_borrowed_value(HeyValue *value, HeyValue *base);
int64_t hey_llvm_str_to_i64(const HeyStr *text);
int64_t hey_llvm_str_to_i_base_i64(const HeyStr *text, int64_t base);
HeyValue *hey_llvm_str_to_mi(const HeyStr *text);
HeyValue *hey_llvm_str_to_i_base_mi(const HeyStr *text, int64_t base);
HeyValue *hey_llvm_int_cast_mi(HeyValue *value);
HeyValue *hey_llvm_int_cast_base_i64_mi(HeyValue *value, int64_t base);
HeyValue *hey_llvm_int_cast_base_mi(HeyValue *value, HeyValue *base);
HeyValue *hey_llvm_bool_borrowed_value(HeyValue *value);
long hey_llvm_bool_cast_i64(HeyValue *value);
double hey_llvm_to_f_f64(HeyValue *value);
double hey_llvm_str_to_f_f64(const HeyStr *text);
/* T1: `<boxed> == '<literal>'` compares type-tagged against a borrowed stack HEY_STRING, so a boxed nil/boolean/integer is rejected on its TAG, not stringified. */
long hey_llvm_value_find_i64(HeyValue *text, HeyValue *needle);
/* D1 twin of hey_llvm_value_eq_int_i64: the boxed side is always argument one, so a raw operand on the left mirrors the predicate rather than negating the result. */
HeyValue *hey_llvm_bytes_value(HeyValue *value);
HeyValue *hey_llvm_bytes_encoding_value(HeyValue *value, HeyValue *encoding);
HeyValue *hey_llvm_bytes_from_hex_static(const char *hex);
HeyValue *hey_llvm_slice_value(HeyValue *value, long start, long count);
HeyValue *hey_llvm_text_boxed_value(HeyValue *value);
HeyValue *hey_llvm_text_encoding_boxed_value(HeyValue *value, HeyValue *encoding);
long hey_llvm_byte_at_value_i64(HeyValue *value, long index);
long hey_llvm_byte_at_mi_i64(HeyValue *value, HeyValue *index);
long hey_llvm_bytes_slice_equals_i64(HeyValue *bytes, long offset, HeyValue *other);
long hey_llvm_bytes_find_byte_i64(HeyValue *bytes, long byte_val, long start);
long hey_llvm_bytes_equals_slice_i64(HeyValue *a, long a_off, HeyValue *b, long b_off, long length);
long hey_llvm_binary_read_u16_le_i64(HeyValue *bytes, long offset);
long hey_llvm_binary_read_u16_be_i64(HeyValue *bytes, long offset);
long hey_llvm_binary_read_u32_le_i64(HeyValue *bytes, long offset);
long hey_llvm_binary_read_u32_be_i64(HeyValue *bytes, long offset);
long hey_llvm_binary_read_i64_le_i64(HeyValue *bytes, long offset);
long hey_llvm_binary_read_i64_be_i64(HeyValue *bytes, long offset);
long hey_llvm_bytes_parse_int_slice_i64(HeyValue *bytes, long offset, long length);
long hey_llvm_bytes_parse_fixed_slice_i64(HeyValue *bytes, long offset, long length, long scale);
HeyValue *hey_llvm_bytes_each_line_value(HeyValue *bytes, HeyValue *fn);
HeyValue *hey_llvm_actors_value(void);
HeyValue *hey_llvm_scheduler_info_value(void);
long hey_llvm_actor_pid_i64(HeyValue *actor);
HeyValue *hey_llvm_actor_spawn_record_values(const char *name, HeyRecordActorStepFn step, int64_t state_count, int64_t count, HeyValue **args);
HeyValue *hey_llvm_actor_spawn_definition_values(HeyValue *definition, int64_t count, HeyValue **args);
HeyValue *hey_llvm_actor_slot_value(int64_t index);
HeyValue *hey_llvm_actor_slot_take(int64_t index);
HeyValue *hey_llvm_checked_actor_value(HeyValue *value);
HeyValue *hey_llvm_checked_callable_value(HeyValue *value);
HeyValue *hey_llvm_checked_nil_value(HeyValue *value);
void hey_llvm_actor_slot_store(int64_t index, HeyValue *value);
HeyValue *hey_llvm_actor_supervise_record(const char *name, HeyRecordActorStepFn step, int64_t state_count, int64_t count, HeyValue **args, HeyValue *maximum);
HeyValue *hey_llvm_actor_supervise_definition_values(HeyValue *definition, int64_t count, HeyValue **args, HeyValue *maximum);
void hey_llvm_actor_await(HeyValue *handles, HeyValue *timeout_ms, HeyValue *tag);
long hey_llvm_now_ns_i64(void);
long hey_llvm_unix_ms_i64(void);
long hey_llvm_actor_value_is_stop(HeyValue *value);
long hey_llvm_actor_value_is_init(HeyValue *value);
void hey_llvm_actor_send_value_ptr(HeyValue *actor, HeyValue *message);
void hey_llvm_actor_send_take_value_ptr(HeyValue *actor, HeyValue *message);
void hey_llvm_actor_await_take(HeyValue *handles, HeyValue *timeout_ms, HeyValue *tag);
void hey_llvm_actor_stop_value_ptr(HeyValue *actor);
void hey_llvm_actor_join_value_ptr(HeyValue *actor);
HeyValue *hey_llvm_actor_link_value(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_actor_monitor_value_ptr(HeyValue *actor);
HeyValue *hey_llvm_actor_monitor_to_value(HeyValue *watcher, HeyValue *target);
HeyValue *hey_llvm_actor_monitor_info_value(HeyValue *monitor_id);
HeyValue *hey_llvm_actor_info_value(HeyValue *actor);
void hey_llvm_sleep_value(HeyValue *value);
long hey_llvm_parse_int_value_i64(HeyValue *value);
long hey_llvm_parse_fixed_value_i64(HeyValue *value, long scale);
HeyValue *hey_llvm_range_closed_value(HeyValue *start, HeyValue *stop);
HeyValue *hey_llvm_range_closed_i64_value(long start, long stop);
HeyValue *hey_llvm_range_half_open_value(HeyValue *start, HeyValue *stop);
HeyValue *hey_llvm_for_begin_value(HeyValue *iterable);
int64_t hey_llvm_for_advance_i64(HeyValue *state);
HeyValue *hey_llvm_for_current_value(HeyValue *state);
HeyValue *hey_llvm_json_array_literal_seed_value(long capacity);
HeyValue *hey_llvm_json_object_literal_seed_value(long capacity);
HeyValue *hey_llvm_json_spread_value_owned_take(HeyValue *collection, HeyValue *source);
HeyValue *hey_llvm_json_get_key_value(HeyValue *object, const char *key);
HeyValue *hey_llvm_json_get_value(HeyValue *collection, HeyValue *key);
HeyValue *hey_llvm_json_get_index_value(HeyValue *collection, long index);
HeyValue *hey_llvm_json_get_index_borrowed_value(HeyValue *collection, long index);
HeyValue *hey_llvm_json_get_index_borrowed_into(HeyValue *collection, long index, HeyValue *tmp);
void hey_llvm_fail_float_not_finite(void);
void hey_llvm_fail_float_zero_divisor(void);
HeyValue *hey_llvm_fail_arithmetic_value(HeyValue *message);
double hey_llvm_sqrt_f64(double x);
void hey_llvm_safepoint_check(uint32_t site);
void hey_mir_rt_loop_safepoint(uint32_t site);
HeyValue *hey_llvm_index_read_value(HeyValue *collection, HeyValue *key);
HeyValue *hey_llvm_index_read_index_value(HeyValue *collection, long index);
HeyValue *hey_llvm_index_read_int_value(HeyValue *collection, long index);
long hey_llvm_container_length_i64(HeyValue *collection);
HeyValue *hey_llvm_index_read_index_borrowed_value(HeyValue *collection, long index);
HeyValue *hey_llvm_index_read_index_borrowed_into(HeyValue *collection, long index, HeyValue *tmp);
long hey_llvm_json_len_i64(HeyValue *collection);
long hey_llvm_json_has_value_i64(HeyValue *collection, HeyValue *key);
HeyValue *hey_llvm_json_keys_value(HeyValue *collection);
HeyValue *hey_llvm_json_values_value(HeyValue *collection);
HeyValue *hey_llvm_json_entries_value(HeyValue *collection);
int64_t hey_llvm_json_next_slot_i64(HeyValue *collection, int64_t from_slot);
HeyStr hey_llvm_json_slot_key_str(HeyValue *collection, int64_t slot);
int64_t hey_llvm_json_slot_tag_i64(HeyValue *collection, int64_t slot);
int64_t hey_llvm_json_slot_int_i64(HeyValue *collection, int64_t slot);
HeyStr hey_llvm_json_slot_str(HeyValue *collection, int64_t slot);
HeyValue *hey_llvm_json_slot_value_value(HeyValue *collection, int64_t slot);
HeyValue *hey_llvm_json_dot_property_value(HeyValue *collection, const char *name);
HeyValue *hey_llvm_json_plain_property_borrowed_value(HeyValue *collection, const char *name);
/* Per-call-site shape_id inline-cache field accessors and static-key stores. */
HeyValue *hey_llvm_field_borrow_ic(const HeyValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic);
HeyValue *hey_llvm_field_borrow_ic_into(const HeyValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, HeyValue *tmp);
HeyValue *hey_llvm_field_borrow_flat_ic_into(const HeyValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic, HeyValue *tmp);
HeyValue *hey_llvm_field_get_ic(const HeyValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic);
long hey_llvm_field_dot_i64_ic(const HeyValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic);
/* L-PRF-15 Option A: Escaping Unboxed Flat Fixed-Slot Record descriptors & runtime ABI. */
typedef enum HeyFlatSlotKind {
  HEY_FLAT_SLOT_I64   = 1,
  HEY_FLAT_SLOT_F64   = 2,
  HEY_FLAT_SLOT_BOOL  = 3,
  HEY_FLAT_SLOT_NIL   = 4,
  HEY_FLAT_SLOT_VALUE = 5
} HeyFlatSlotKind;

typedef struct HeyFlatRecordDesc {
  uint32_t count;
  uint32_t total_bytes;
  uint32_t shape_id;
  uint32_t layout_id;
  uint32_t flags;
  uint32_t reserved;
  const char *const *keys;
  const uint8_t *slot_kinds;
  const uint16_t *offsets;
} HeyFlatRecordDesc;

_Static_assert(offsetof(HeyFlatRecordDesc, layout_id) == 12, "HeyFlatRecordDesc layout_id at offset 12");
_Static_assert(sizeof(HeyFlatRecordDesc) == 48, "HeyFlatRecordDesc must stay 48 bytes");

HeyValue *hey_llvm_flat_record_new_box(HeyFlatRecordDesc *desc, HeyJsonObject **out_obj);
HeyValue *hey_llvm_flat_record_new_box_reg(void *arena_ptr, HeyFlatRecordDesc *desc, HeyJsonObject **out_obj);
unsigned char *hey_llvm_array_push_flat_record_begin(HeyValue *collection, HeyFlatRecordDesc *desc, HeyJsonObject **out_fallback_obj, int64_t take_receiver);
HeyValue *hey_llvm_array_push_flat_record_finish(HeyValue *collection, HeyJsonObject *fallback_obj, int64_t take_receiver);
HeyValue *hey_llvm_array_borrow_record_field_ic_into(HeyValue *collection, int64_t index, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *ric, HeyValue *tmp, int64_t check_bounds);
int64_t hey_llvm_array_get_record_field_i64_ic(HeyValue *collection, int64_t index, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds);
HeyValue *hey_llvm_array_get_record_field_val_ic(HeyValue *collection, int64_t index, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds);
void hey_llvm_flat_slot_store_value(HeyValue *dst_slot, HeyValue *val_box, int64_t take);
void hey_llvm_flat_slot_store_str16(HeyValue *dst_slot, const HeyStr *str_val, int64_t take);
void hey_llvm_value_release_inline(HeyValue *v);
HeyValue *hey_llvm_value_clone_box(const HeyValue *v);
int64_t hey_llvm_field_dot_i64_flat_ic(const HeyValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic);
double hey_llvm_field_dot_f64_flat_ic(const HeyValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic);
int64_t hey_llvm_field_dot_bool_flat_ic(const HeyValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic);
HeyValue *hey_llvm_field_get_flat_ic(const HeyValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic);
HeyValue *hey_llvm_json_put_key_i64_owned_ic(HeyValue *object, const char *key, size_t key_len, long value, _Atomic uint64_t *ic);
HeyValue *hey_llvm_json_put_key_f64_owned_ic(HeyValue *object, const char *key, size_t key_len, double value, _Atomic uint64_t *ic);
HeyValue *hey_llvm_json_put_key_bool_owned_ic(HeyValue *object, const char *key, size_t key_len, int64_t value, _Atomic uint64_t *ic);
HeyValue *hey_llvm_json_put_key_str_owned_ic(HeyValue *object, const char *key, size_t key_len, const HeyStr *value, _Atomic uint64_t *ic);
HeyValue *hey_llvm_json_put_key_value_owned_ic(HeyValue *object, const char *key, size_t key_len, HeyValue *value, _Atomic uint64_t *ic);
HeyValue *hey_llvm_json_put_key_value_owned_take_ic(HeyValue *object, const char *key, size_t key_len, HeyValue *value, _Atomic uint64_t *ic);
/* wtakeput MOVES the collection out of the caller's box (leaving nil) and the value out of its carrier, returning a FRESH box; legal only for a self-store with a FRESH value box. */
/* Borrows all input boxes and returns a fresh owned result box. */
HeyValue *hey_llvm_json_put_value(HeyValue *collection, HeyValue *key, HeyValue *value);
/* S3 in-place indexed store returns THE SAME box: store it back and SKIP the slot release (releasing is a use-after-free); legal only when sole ownership was proven. */
HeyValue *hey_llvm_json_push_i64(HeyValue *collection, long value);
HeyValue *hey_llvm_json_push_value(HeyValue *collection, HeyValue *value);
HeyValue *hey_llvm_json_put_key_i64_owned(HeyValue *object, const char *key, long value);
HeyValue *hey_llvm_json_put_key_f64_owned(HeyValue *object, const char *key, double value);
HeyValue *hey_llvm_json_put_key_bool_owned(HeyValue *object, const char *key, int64_t value);
HeyValue *hey_llvm_json_put_key_str_owned(HeyValue *object, const char *key, const HeyStr *value);
HeyValue *hey_llvm_json_put_key_value_owned(HeyValue *object, const char *key, HeyValue *value);
HeyValue *hey_llvm_json_put_key_value_owned_take(HeyValue *object, const char *key, HeyValue *value);
HeyValue *hey_llvm_json_push_i64_owned(HeyValue *collection, long value);
HeyValue *hey_llvm_json_push_value_owned(HeyValue *collection, HeyValue *value);
/* Persistent transfer: caller shadow protects the incoming box through failure. */
HeyValue *hey_llvm_json_push_value_take_receiver(HeyValue *collection, HeyValue *value);
HeyValue *hey_llvm_json_put_value_take_receiver(HeyValue *collection, HeyValue *key, HeyValue *value);
HeyValue *hey_llvm_json_reuse_open_take(HeyValue *record, long count);
HeyValue *hey_llvm_json_array_reuse_open_take(HeyValue *array_box);
/* Direct unboxed homogeneous HeyJsonArray MIR/LLVM entrypoints ([000.92]). */
int64_t hey_llvm_array_get_i64(HeyValue *collection, int64_t index);
double hey_llvm_array_get_f64(HeyValue *collection, int64_t index);
int64_t hey_llvm_array_get_bool(HeyValue *collection, int64_t index);
HeyValue *hey_llvm_array_set_i64(HeyValue *collection, int64_t index, int64_t value);
HeyValue *hey_llvm_array_set_i64_take_receiver(HeyValue *collection, int64_t index, int64_t value);
HeyValue *hey_llvm_array_set_f64(HeyValue *collection, int64_t index, double value);
HeyValue *hey_llvm_array_set_f64_take_receiver(HeyValue *collection, int64_t index, double value);
HeyValue *hey_llvm_array_set_bool(HeyValue *collection, int64_t index, int64_t value);
HeyValue *hey_llvm_array_set_bool_take_receiver(HeyValue *collection, int64_t index, int64_t value);
HeyValue *hey_llvm_array_push_i64(HeyValue *collection, int64_t value);
HeyValue *hey_llvm_array_push_i64_owned(HeyValue *collection, int64_t value);
HeyValue *hey_llvm_array_push_i64_take_receiver(HeyValue *collection, int64_t value);
HeyValue *hey_llvm_array_push_f64(HeyValue *collection, double value);
HeyValue *hey_llvm_array_push_f64_owned(HeyValue *collection, double value);
HeyValue *hey_llvm_array_push_f64_take_receiver(HeyValue *collection, double value);
HeyValue *hey_llvm_array_push_bool(HeyValue *collection, int64_t value);
HeyValue *hey_llvm_array_push_bool_owned(HeyValue *collection, int64_t value);
HeyValue *hey_llvm_array_push_bool_take_receiver(HeyValue *collection, int64_t value);
int64_t hey_llvm_array_get_mi_idx_i64(HeyValue *collection, HeyValue *index);
HeyValue *hey_llvm_array_get_mi(HeyValue *collection, int64_t index);
HeyValue *hey_llvm_array_get_mi_mi(HeyValue *collection, HeyValue *index);
HeyValue *hey_llvm_array_set_mi(HeyValue *collection, int64_t index, HeyValue *value);
HeyValue *hey_llvm_array_set_mi_take_receiver(HeyValue *collection, int64_t index, HeyValue *value);
HeyValue *hey_llvm_array_set_mi_mi(HeyValue *collection, HeyValue *index, HeyValue *value);
HeyValue *hey_llvm_array_set_mi_mi_take_receiver(HeyValue *collection, HeyValue *index, HeyValue *value);
HeyValue *hey_llvm_array_push_mi(HeyValue *collection, HeyValue *value);
HeyValue *hey_llvm_array_push_mi_owned(HeyValue *collection, HeyValue *value);
HeyValue *hey_llvm_array_push_mi_take_receiver(HeyValue *collection, HeyValue *value);
HeyValue *hey_llvm_map_update_value(HeyValue *map, HeyValue *key, HeyValue *default_value, HeyValue *updater);
HeyValue *hey_llvm_map_update_value_take_receiver(HeyValue *map, HeyValue *key, HeyValue *default_value, HeyValue *updater);
HeyValue *hey_llvm_map_increment_value(HeyValue *map, HeyValue *key, HeyValue *delta);
HeyValue *hey_llvm_map_increment_value_take_receiver(HeyValue *map, HeyValue *key, HeyValue *delta);
HeyValue *hey_llvm_map_increment_i64_value(HeyValue *map, HeyValue *key, long delta);
HeyValue *hey_llvm_map_increment_i64_value_take_receiver(HeyValue *map, HeyValue *key, long delta);
/* M2.3: Direct compile-time size-class small allocators (classes 0..5 = 32..112 bytes). */
void *hey_small_alloc_class_0(void);
void *hey_small_alloc_class_1(void);
void *hey_small_alloc_class_2(void);
void *hey_small_alloc_class_3(void);
void *hey_small_alloc_class_4(void);
void *hey_small_alloc_class_5(void);
void hey_small_free_block(void *block, size_t bytes);
HeyValue *hey_llvm_small_box_init_i64(void *raw, int64_t value);
HeyValue *hey_llvm_small_box_init_f64(void *raw, double value);
HeyValue *hey_llvm_small_box_init_bool(void *raw, int64_t value);
HeyValue *hey_llvm_small_array_seed_init(void *raw, long capacity);
HeyValue *hey_llvm_small_object_seed_init(void *raw, long capacity);
HeyValue *hey_llvm_small_record_seed_init(void *raw, const char *const *keys, long count);
/* M2.2: Single-probe SwissTable map upsert & 1BRC IC/split_once helpers. */
HeyValue *hey_map_upsert_add_str_val_take_receiver(HeyValue *map, const HeyStr *key, HeyValue *init_val, HeyValue *delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_str_val(HeyValue *map, const HeyStr *key, HeyValue *init_val, HeyValue *delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_val_take_receiver(HeyValue *map, HeyValue *key, HeyValue *init_val, HeyValue *delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_val(HeyValue *map, HeyValue *key, HeyValue *init_val, HeyValue *delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_i64_str_take_receiver(HeyValue *map, const HeyStr *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_i64_str(HeyValue *map, const HeyStr *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_i64_val_take_receiver(HeyValue *map, HeyValue *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_i64_val(HeyValue *map, HeyValue *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_f64_str_take_receiver(HeyValue *map, const HeyStr *key, double init_val, double delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_f64_str(HeyValue *map, const HeyStr *key, double init_val, double delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_f64_val_take_receiver(HeyValue *map, HeyValue *key, double init_val, double delta_val, int64_t add_on_insert);
HeyValue *hey_map_upsert_add_f64_val(HeyValue *map, HeyValue *key, double init_val, double delta_val, int64_t add_on_insert);
long hey_llvm_parse_fixed_str_boxed_i64(const HeyStr *text, HeyValue *scale);
/* Track C2: persistent owned-HeyString self-append accumulator (Phase 2). */
HeyValue *hey_llvm_json_delete_value(HeyValue *collection, HeyValue *key);
void hey_llvm_says_value(HeyValue *value);
void hey_llvm_print_value(HeyValue *value);
void hey_llvm_warn_value(HeyValue *value);
HeyValue hey_cost_table_value(void);
void hey_runtime_require_waitable_children(void);
/* Env: an empty variable differs from an absent one (L-LAN-09). */
HeyValue hey_env_has_builtin(HeyValue name_value);
HeyValue hey_process_exit_builtin(HeyValue status_value);
HeyValue hey_env_fetch_builtin(HeyValue name_value);
int hey_crypto_argon2id_raw(const unsigned char *password, size_t password_length, const unsigned char *salt, size_t salt_length,
                            const unsigned char *secret, size_t secret_length, const unsigned char *ad, size_t ad_length,
                            uint32_t t, uint32_t m, uint32_t p, unsigned char *out, size_t out_length);
/* Package 16 surface: evaluator cores and native shims (each shim borrows its boxes, returns an owned box). */
HeyValue hey_read_bytes_builtin(HeyValue path);
HeyValue hey_read_text_builtin(HeyValue path);
HeyValue *hey_llvm_secret_new_value(HeyValue *value);
HeyValue *hey_llvm_secret_reveal_value(HeyValue *value);
long hey_llvm_secret_equal_i64(HeyValue *left, HeyValue *right);
HeyValue *hey_llvm_env_fetch_value(HeyValue *name);
HeyStr hey_llvm_env_fetch_str(const HeyStr *name);
HeyStr hey_llvm_env_fetch_boxed_str(HeyValue *name);
HeyValue *hey_llvm_env_has_value(HeyValue *name);
long hey_llvm_env_has_str_i64(const HeyStr *name);
long hey_llvm_env_has_boxed_i64(HeyValue *name);
HeyValue *hey_llvm_process_exit_value(HeyValue *status);
HeyValue *hey_llvm_text_parse_int_value(HeyValue *text);
HeyValue *hey_llvm_text_parse_float_value(HeyValue *text);
HeyValue *hey_llvm_read_bytes_value(HeyValue *path);
HeyValue *hey_llvm_read_text_value(HeyValue *path);
HeyStr hey_llvm_read_text_str(HeyValue *path);
HeyValue hey_env_pid_builtin(void);
HeyValue hey_path_mkdir_mode_builtin(HeyValue path, HeyValue mode);
HeyValue hey_path_chmod_builtin(HeyValue path, HeyValue mode);
HeyValue hey_path_symlink_builtin(HeyValue target, HeyValue path);
HeyValue hey_path_unlink_builtin(HeyValue path);
HeyValue hey_path_realpath_builtin(HeyValue path);
HeyValue *hey_llvm_env_pid_value(void);
int64_t hey_llvm_env_pid_i64(void);
HeyValue *hey_llvm_path_mkdir_mode_value(HeyValue *path, HeyValue *mode);
HeyValue *hey_llvm_path_chmod_value(HeyValue *path, HeyValue *mode);
HeyValue *hey_llvm_path_symlink_value(HeyValue *target, HeyValue *path);
HeyValue *hey_llvm_path_unlink_value(HeyValue *path);
HeyValue *hey_llvm_path_realpath_value(HeyValue *path);
HeyValue hey_command_builtin(HeyValue command);
HeyValue hey_command_argv_builtin(HeyValue argv_value);
HeyValue hey_command_argv_timeout_builtin(HeyValue argv_value, HeyValue timeout_ms_value);
HeyValue hey_command_env_argv_builtin(HeyValue env_value, HeyValue argv_value);
HeyValue hey_process_exec_env_argv_builtin(HeyValue env_value, HeyValue argv_value);
HeyValue hey_env_executable_path_builtin(void);
HeyValue hey_env_cwd_builtin(void);
HeyValue hey_env_os_builtin(void);
HeyValue hey_env_arch_builtin(void);
HeyValue hey_split_builtin(HeyValue text, HeyValue separator);
HeyValue hey_parse_int_builtin(HeyValue text);
HeyValue hey_to_i_builtin(HeyValue value);
/* The one nil-returning parse (docket C2): an Int or a finite Float for number text, nil for anything else. */
HeyValue hey_int_parse_builtin(HeyValue text);
HeyValue hey_float_parse_builtin(HeyValue text);
/* On 1, writes an owned logical HeyValue to caller's nonnull ordinary fresh/empty out slot
 * (no live payload, not an existing heap box); caller releases it. On 0, out is unchanged. */
int hey_bigint_parse_radix(const char *text, size_t length, int base, HeyValue *out);
int hey_float_parse_text(const char *text, size_t length, double *out);
HeyValue hey_int_from_double_trunc(double value);
HeyValue hey_to_i_base_builtin(HeyValue value, HeyValue base);
HeyValue hey_to_s_builtin(HeyValue value);
HeyValue hey_to_f_builtin(HeyValue value);
HeyValue *hey_llvm_to_f_borrowed_value(HeyValue *value);
HeyValue hey_parse_fixed_builtin(HeyValue text, HeyValue scale);
HeyValue hey_div_builtin(HeyValue left, HeyValue right);
HeyValue hey_format_fixed_builtin(HeyValue value, HeyValue scale);
HeyValue *hey_llvm_format_fixed_value(HeyValue *value, HeyValue *scale);
HeyValue hey_type(HeyValue value);
HeyValue hey_bytes_builtin(HeyValue value);
HeyValue hey_bytes_builtin2(HeyValue value, HeyValue encoding);
HeyValue hey_text_builtin(HeyValue value);
HeyValue hey_text_builtin2(HeyValue value, HeyValue encoding);
HeyValue hey_slice_builtin(HeyValue value, HeyValue start, HeyValue count);

HeyValue hey_actor_registry_json(void);
HeyValue hey_process_tree_value(void);
HeyValue hey_actor_info_value(HeyValue actor);
HeyValue hey_actor_pid_value(HeyValue actor);
HeyValue hey_actor_by_pid_value(HeyValue pid_value);
HeyValue hey_actor_call_value(HeyValue target, HeyValue body, HeyValue timeout);
HeyValue hey_actor_reply_value(HeyValue reply_id, HeyValue value);
HeyValue *hey_llvm_actor_call_value(HeyValue *target, HeyValue *body, HeyValue *timeout);
HeyValue *hey_llvm_actor_reply_value(HeyValue *reply_id, HeyValue *value);
HeyValue *hey_llvm_actor_by_pid_value_i64(long pid);
long hey_llvm_actor_send_pid_i64(long pid, HeyValue *message);
long hey_llvm_actor_send_pid_take_i64(long pid, HeyValue *message);
HeyValue hey_actor_link_values(HeyValue left, HeyValue right);
HeyValue hey_actor_monitor_value(HeyValue actor);
HeyValue hey_actor_monitor_to_values(HeyValue watcher, HeyValue target);
HeyValue hey_actor_monitor_info_value(HeyValue monitor_id);

/* C8: the most messages this actor may have queued; past it the actor ends with reason `budget: mailbox_ceiling`.
 * Borrows `actor`. A ceiling below 1 restores the default. */
void hey_actor_set_mailbox_ceiling(HeyValue actor, long ceiling);
/* `spawn A(args, mailbox_ceiling: n)` on the LLVM route: `n` must be an Int of at least 1. Borrows both. */
void hey_llvm_actor_set_mailbox_ceiling(HeyValue *actor, HeyValue *ceiling);
/* The isolating copy a value takes when it is handed to another actor (spawn arguments, supervised child arguments). */
HeyValue hey_scheduler_info_value(void);
HeyValue hey_workers_enqueue_builtin(HeyValue pool, HeyValue message);
HeyValue hey_workers_status_builtin(HeyValue pool);
HeyValue hey_workers_stop_builtin(HeyValue pool);
typedef HeyValue (*HeyJobsPalStepFn)(HeyValue step_fn, HeyValue *op, HeyValue *state, HeyValue *arg);
int hey_jobs_pal_is_registered(void);
HeyValue hey_jobs_pal_register_with_invoker(HeyValue step_fn, HeyJobsPalStepFn invoker);
HeyValue hey_jobs_pal_lookup_borrowed(HeyValue name_value);
HeyValue hey_jobs_pal_wait_result_borrowed(HeyValue descriptor, HeyValue receipt, HeyValue timeout_ms);
HeyValue hey_jobs_pal_cancel_borrowed(HeyValue descriptor, HeyValue receipt);
HeyValue hey_jobs_pal_dead_letters_borrowed(HeyValue descriptor);
HeyValue hey_jobs_pal_test_clock_borrowed(HeyValue action, HeyValue milliseconds);
HeyValue hey_jobs_named_enqueue_builtin(HeyValue job, HeyValue payload);
HeyValue hey_jobs_named_result_builtin(HeyValue job, HeyValue receipt, HeyValue timeout_ms);
HeyValue hey_jobs_named_status_builtin(HeyValue job);
HeyValue hey_jobs_named_stop_builtin(HeyValue job);
HeyValue hey_jobs_test_clock_set_builtin(HeyValue milliseconds);
HeyValue hey_jobs_test_clock_advance_builtin(HeyValue milliseconds);
HeyValue *hey_llvm_workers_create_fixed64(const char *name, HeyLlvmWorkerFn fn, int64_t count, int64_t capacity);
HeyValue *hey_llvm_workers_create_scaled64(const char *name, HeyLlvmWorkerFn fn, int64_t count, int64_t capacity,
                                           int64_t scale_interval_ms, int64_t scale_down_idle_ms);
HeyValue *hey_llvm_workers_create_v3(const char *name, HeyLlvmWorkerFn fn, int64_t count, int64_t capacity,
                                     int64_t scale_interval_ms, int64_t scale_down_idle_ms,
                                     int64_t min_workers, int64_t max_workers, int64_t latency_target_ns);
HeyValue *hey_llvm_workers_enqueue_value(HeyValue *pool, HeyValue *message);
HeyValue *hey_llvm_workers_status_value(HeyValue *pool);
HeyValue *hey_llvm_workers_stop_value(HeyValue *pool);
HeyValue *hey_llvm_workers_map_parallel_value(HeyValue *items, HeyValue *fn_ref, long concurrency);
HeyValue *hey_llvm_http_batch_raw_value(HeyValue *specs, long concurrency);
HeyValue *hey_llvm_http_pool_take_value(HeyValue *key_val);
int64_t hey_llvm_http_pool_put_value(HeyValue *key_val, HeyValue *conn_val, int64_t is_tls);
HeyValue *hey_llvm_text_ascii_lower_value(HeyValue *val);
HeyValue *hey_llvm_text_ascii_upper_value(HeyValue *val);
HeyValue *hey_llvm_jobs_define_worker_value(const char *name, const char *worker_name, HeyLlvmWorkerFn fn, long count,
                                            long min_workers, long max_workers, long latency_target_ns, long capacity,
                                            long retries, long result_capacity, long dead_letter_capacity,
                                            long backoff_ms, long max_backoff_ms, long idempotency_capacity,
                                            HeyValue *journal_path_value, long journal_compact_after,
                                            const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                            long partition_count, long attempt_timeout_ns);
/* Private structured constructor adapters; source authority stays numeric. */
HeyValue *hey_llvm_jobs_define_boxed_name(HeyValue *name_value, const char *worker_name, HeyLlvmWorkerFn fn, int64_t count,
                                            int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                            int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                            int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                            HeyValue *journal_path_value, int64_t journal_compact_after,
                                            const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                            int64_t partition_count, int64_t attempt_timeout_ns);
HeyValue *hey_llvm_jobs_ensure_boxed_name(HeyValue *name_value, const char *worker_name, HeyLlvmWorkerFn fn, int64_t count,
                                            int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                            int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                            int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                            HeyValue *journal_path_value, int64_t journal_compact_after,
                                            const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                            int64_t partition_count, int64_t attempt_timeout_ns);
HeyValue *hey_llvm_jobs_define_boxed_name_v2(HeyValue *name_value, const char *worker_name, HeyLlvmWorkerFn fn, int64_t count,
                                             int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                             int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                             int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                             HeyValue *journal_path_value, int64_t journal_compact_after,
                                             const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                             int64_t partition_count, int64_t attempt_timeout_ns,
                                             int64_t scale_interval_ms, int64_t scale_down_idle_ms);
HeyValue *hey_llvm_jobs_ensure_boxed_name_v2(HeyValue *name_value, const char *worker_name, HeyLlvmWorkerFn fn, int64_t count,
                                             int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                             int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                             int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                             HeyValue *journal_path_value, int64_t journal_compact_after,
                                             const char *partition_name, HeyLlvmWorkerFn partition_fn,
                                             int64_t partition_count, int64_t attempt_timeout_ns,
                                             int64_t scale_interval_ms, int64_t scale_down_idle_ms);
HeyValue *hey_llvm_worker_name_check(HeyValue *value);
int64_t hey_llvm_worker_integer_option(HeyValue *value, int64_t minimum, const char *constructor, const char *option);
long hey_pool_option_check(const char *constructor, const char *option, long value, long minimum);
HeyValue *hey_llvm_jobs_pal_register_value(HeyValue *step_fn);
HeyValue *hey_llvm_jobs_pal_lookup_value(HeyValue *name);
HeyValue *hey_llvm_jobs_pal_wait_result_value(HeyValue *job, HeyValue *receipt, HeyValue *timeout_ms);
HeyValue *hey_llvm_jobs_pal_cancel_value(HeyValue *job, HeyValue *receipt);
HeyValue *hey_llvm_jobs_pal_dead_letters_value(HeyValue *job);
HeyValue *hey_llvm_jobs_pal_test_clock_value(HeyValue *action, HeyValue *milliseconds);
void hey_actor_send_value(HeyValue actor, HeyValue message);
void hey_actor_send_move_value(HeyValue actor, HeyValue message);
void hey_actor_stop_value(HeyValue actor);
void hey_actor_join_value(HeyValue actor);
void hey_actor_exit_self(HeyActor *self);
const char *hey_actor_name(HeyActor *actor);
int hey_actor_done_value(HeyValue actor);

HeyValue *hey_llvm_argv_value(void);
HeyValue *hey_llvm_stdin_value(void);
HeyValue *hey_llvm_stdout_value(void);
HeyValue *hey_llvm_stderr_value(void);
const char *hey_host_string_view(HeyValue *value, size_t *length);

HeyValue *hey_mir_rt_check_bytes(HeyValue *val);
HeyValue *hey_mir_rt_check_array(HeyValue *val);
HeyValue *hey_mir_rt_check_object(HeyValue *val);
HeyValue *hey_mir_rt_check_range(HeyValue *val);
double hey_mir_rt_check_f64_finite(double val);
double hey_mir_rt_check_f64_div(double d);
int64_t hey_mir_rt_mod_i64(int64_t a, int64_t b);
void hey_mir_rt_extract_range_i64(HeyValue *r, int64_t *out_start, int64_t *out_stop);
void hey_mir_rt_unbox_range_i64(HeyValue *val, int64_t *out_start, int64_t *out_stop);
void hey_mir_rt_bounds_fail(long index, long count);
int64_t hey_mir_rt_range_index_i64(int64_t start, int64_t stop_excl, int64_t index);
void hey_mir_rt_lazy_mi_cf_pop(HeyFrameCleanup *cf, uint8_t *pushed);
void hey_mir_rt_lazy_mi_cslot_clear(HeyValue **cslot, uint8_t *pushed);
void hey_mir_rt_lazy_mi_cslot_store(HeyValue *val, HeyValue **cslot, uint8_t *pushed,
                                    HeyFrameCleanup *cf, void *const *cslots,
                                    const char *kinds, int64_t scount);
void hey_mir_rt_lazy_mi_cslot_clear_idx(int64_t slot_idx, HeyValue **cslot_buf, uint8_t *pushed);
void hey_mir_rt_lazy_mi_cslot_store_idx(HeyValue *val, int64_t slot_idx, HeyValue **cslot_buf,
                                        uint8_t *pushed, HeyFrameCleanup *cf, void **cslots,
                                        const char *kinds, int64_t scount);
void hey_mir_rt_register_globals(void *slots, int64_t count);
void *hey_mir_rt_cagg_init(void *slot_ptr, const void *desc, int64_t len);
void *hey_mir_rt_cagg_load(void *cagg, int64_t len);
int64_t hey_mir_rt_pre_arr(HeyValue *c, int64_t elem_kind, int64_t mut, int64_t *out_cnt, void **out_items);
int64_t hey_mir_rt_pre_arr_ensure_unique(HeyValue *c, int64_t elem_kind, int64_t mut, int64_t *out_cnt, void **out_items);
void hey_debug_bounds_check(int64_t idx, int64_t cnt);
int64_t hey_mir_rt_dense_get_i64(HeyValue *c, const void *items, int64_t cnt, int64_t idx);
double hey_mir_rt_dense_get_f64(HeyValue *c, const void *items, int64_t cnt, int64_t idx);
int64_t hey_mir_rt_dense_get_bool(HeyValue *c, const void *items, int64_t cnt, int64_t idx);
HeyValue *hey_mir_rt_dense_get_mi(HeyValue *c, const void *items, int64_t cnt, int64_t idx);
HeyValue *hey_mir_rt_dense_set_i64(HeyValue *c, void *items, int64_t cnt, int64_t idx, int64_t val);
HeyValue *hey_mir_rt_dense_set_f64(HeyValue *c, void *items, int64_t cnt, int64_t idx, double val);
HeyValue *hey_mir_rt_dense_set_bool(HeyValue *c, void *items, int64_t cnt, int64_t idx, int64_t val);
HeyValue *hey_mir_rt_dense_set_mi(HeyValue *c, void *items, int64_t *cnt_ptr, int64_t idx, HeyValue *val);
void hey_mir_rt_inplace_set_i64(void *items, int64_t cnt, int64_t idx, int64_t val,
                                uint8_t *dirty, int64_t *saved_idx, int64_t *saved_val);
void hey_mir_rt_inplace_set_f64(void *items, int64_t cnt, int64_t idx, double val,
                                uint8_t *dirty, int64_t *saved_idx, double *saved_val);
void hey_mir_rt_inplace_set_bool(void *items, int64_t cnt, int64_t idx, int64_t val,
                                 uint8_t *dirty, int64_t *saved_idx, uint8_t *saved_val);
void hey_mir_rt_inplace_restore_i64(void *items, uint8_t *dirty, int64_t saved_idx, int64_t saved_val);
void hey_mir_rt_inplace_restore_f64(void *items, uint8_t *dirty, int64_t saved_idx, double saved_val);
void hey_mir_rt_inplace_restore_bool(void *items, uint8_t *dirty, int64_t saved_idx, uint8_t saved_val);
void hey_mir_rt_post_dense_puts(int64_t count);
int64_t hey_mir_rt_pre_push_i64(HeyValue *c, int64_t add_count, void **out_dst);
void hey_mir_rt_post_push_i64(HeyValue *c, int64_t add_count);
int64_t hey_mir_rt_pre_push_scalar(HeyValue *c, int64_t elem_kind, int64_t add_count, void **out_dst);
void hey_mir_rt_post_push_scalar(HeyValue *c, int64_t add_count);

HeyValue hey_callable_direct(const char *name, long arity, HeyCallableEntry entry);
HeyValue *hey_llvm_div_builtin_value(HeyValue *a, HeyValue *b);
HeyValue *hey_llvm_shape_value(HeyValue *arg0);
HeyValue *hey_llvm_shape_id_value(HeyValue *arg0);
HeyValue *hey_llvm_path_exists_value(HeyValue *arg0);
HeyValue *hey_llvm_process_tree_value(void);
long hey_llvm_memory_total_bytes_i64(void);
long hey_llvm_memory_available_bytes_i64(void);
long hey_llvm_memory_rss_bytes_i64(void);
char *hey_llvm_env_os_string(void);
char *hey_llvm_env_arch_string(void);
long hey_llvm_path_exists_i64(const char *path);
HeyValue *hey_llvm_json_record_seed_value(const char *const *keys, long count);
HeyValue *hey_llvm_json_record_new_2(const char *const *keys, HeyValue *v0, HeyValue *v1, int64_t take_mask);
HeyValue *hey_llvm_json_record_new_3(const char *const *keys, HeyValue *v0, HeyValue *v1, HeyValue *v2, int64_t take_mask);
HeyValue *hey_llvm_json_record_new_4(const char *const *keys, HeyValue *v0, HeyValue *v1, HeyValue *v2, HeyValue *v3, int64_t take_mask);
HeyValue *hey_llvm_json_record_new_2_ic(const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, int64_t take_mask);
HeyValue *hey_llvm_json_record_new_2_reg(void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, int64_t take_mask);
HeyValue *hey_llvm_json_record_new_3_reg(void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, HeyValue *v2, int64_t take_mask);
HeyValue *hey_llvm_json_record_new_4_reg(void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, HeyValue *v2, HeyValue *v3, int64_t take_mask);
HeyValue *hey_llvm_json_record_new_3_ic(const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, HeyValue *v2, int64_t take_mask);
HeyValue *hey_llvm_json_record_new_4_ic(const char *const *keys, _Atomic uint32_t *shape_ic, HeyValue *v0, HeyValue *v1, HeyValue *v2, HeyValue *v3, int64_t take_mask);
HeyValue *hey_llvm_json_put_value_owned(HeyValue *collection, HeyValue *key, HeyValue *value);
HeyValue *hey_llvm_json_put_value_take_both(HeyValue *collection, HeyValue *key, HeyValue *value);
HeyValue *hey_llvm_json_put_str_value_take_both(HeyValue *collection, const HeyStr *key, HeyValue *value);
HeyValue *hey_llvm_path_temp_dir_value(const char *parent, const char *prefix);
HeyValue *hey_llvm_path_make_executable_value(const char *path);
HeyValue *hey_llvm_debug_crash_value(HeyValue *diagnostic);
HeyValue *hey_llvm_native_open_value(HeyValue *path, HeyValue *descriptor);
HeyValue *hey_llvm_native_status_value(HeyValue *handle);
HeyValue *hey_llvm_native_call_value(HeyValue *handle, HeyValue *function, HeyValue *arguments, HeyValue *allow_blocking);
HeyValue *hey_llvm_native_call_nonblocking_value(HeyValue *handle, HeyValue *function, HeyValue *arguments);
HeyValue *hey_llvm_native_call_blocking_value(HeyValue *handle, HeyValue *function, HeyValue *arguments);
HeyValue *hey_llvm_native_materialize_rows_value(HeyValue *bytes);
HeyValue *hey_llvm_native_call_rows_nonblocking_value(HeyValue *handle, HeyValue *function, HeyValue *arguments);
HeyValue *hey_llvm_native_call_rows_blocking_value(HeyValue *handle, HeyValue *function, HeyValue *arguments);
HeyValue *hey_llvm_native_close_value(HeyValue *handle);
HeyValue *hey_llvm_read_range_value(const char *path, long offset, long count);
HeyValue *hey_llvm_read_bytes_at_value(const char *path, long offset, long count);
HeyValue *hey_llvm_map_readonly_value(const char *path);
HeyValue *hey_llvm_io_open_mapping_value(HeyValue *path);
HeyValue *hey_llvm_io_mapping_bytes_value(HeyValue *handle);
HeyValue *hey_llvm_io_mapping_slice_value(HeyValue *handle, HeyValue *start, HeyValue *finish);
HeyValue *hey_llvm_io_capabilities_value(HeyValue *handle);
HeyValue *hey_llvm_file_open_value(HeyValue *path, HeyValue *mode);
HeyValue *hey_llvm_file_lock_exclusive_value(HeyValue *handle);
HeyValue *hey_llvm_stream_read_value(HeyValue *handle, HeyValue *count);
HeyValue *hey_llvm_stream_read_exact_value(HeyValue *handle, HeyValue *count);
HeyValue *hey_llvm_stream_read_until_value(HeyValue *handle, HeyValue *delimiter, HeyValue *limit);
HeyValue *hey_llvm_stream_read_line_value(HeyValue *handle, HeyValue *limit);
HeyValue *hey_llvm_stream_write_value(HeyValue *handle, HeyValue *value);
HeyValue *hey_llvm_stream_write_all_value(HeyValue *handle, HeyValue *value);
HeyValue *hey_llvm_stream_flush_value(HeyValue *handle);
HeyValue *hey_llvm_stream_close_value(HeyValue *handle);
long hey_llvm_stream_eof_i64(HeyValue *handle);
long hey_llvm_stream_closed_i64(HeyValue *handle);
long hey_llvm_io_terminal_i64(HeyValue *stream);
HeyValue *hey_llvm_stream_set_timeout_value(HeyValue *handle, HeyValue *timeout);
HeyValue *hey_llvm_file_seek_value(HeyValue *handle, HeyValue *offset, HeyValue *origin);
HeyValue *hey_llvm_file_tell_value(HeyValue *handle);
HeyValue *hey_llvm_file_read_at_value(HeyValue *handle, HeyValue *offset, HeyValue *count);
HeyValue *hey_llvm_file_write_at_value(HeyValue *handle, HeyValue *offset, HeyValue *value);
HeyValue *hey_llvm_file_truncate_value(HeyValue *handle, HeyValue *size);
HeyValue *hey_llvm_file_sync_value(HeyValue *handle);
HeyValue *hey_llvm_pipes_create_value(HeyValue *capacity);
HeyValue *hey_llvm_process_spawn_value(HeyValue *args, HeyValue *options);
HeyValue *hey_llvm_net_listen_value(HeyValue *host, HeyValue *port, HeyValue *options);
HeyValue *hey_llvm_net_connect_value(HeyValue *host, HeyValue *port, HeyValue *options);
HeyValue *hey_llvm_listener_accept_value(HeyValue *listener, HeyValue *timeout);
HeyValue *hey_llvm_connection_shutdown_value(HeyValue *connection, HeyValue *direction);
HeyValue *hey_llvm_connection_address_value(HeyValue *connection, HeyValue *which);
HeyValue *hey_llvm_connection_set_nodelay_value(HeyValue *connection, HeyValue *enabled);
HeyValue *hey_llvm_udp_bind_value(HeyValue *host, HeyValue *port);
HeyValue *hey_llvm_udp_send_to_value(HeyValue *socket_value, HeyValue *data, HeyValue *host, HeyValue *port);
HeyValue *hey_llvm_udp_recv_from_value(HeyValue *socket_value, HeyValue *maximum, HeyValue *timeout);
HeyValue *hey_llvm_cancel_token_value(void);
HeyValue *hey_llvm_cancel_value(HeyValue *token);
HeyValue *hey_llvm_io_cancel_on_signals_value(HeyValue *token, HeyValue *signals);
HeyValue *hey_llvm_io_select_value(HeyValue *handles, HeyValue *timeout);
HeyValue *hey_llvm_io_select_async_value(HeyValue *handles, HeyValue *timeout, HeyValue *watcher, HeyValue *tag);
HeyValue *hey_llvm_io_reactor_backend_value(void);
HeyValue *hey_llvm_tls_available_value(void);
HeyValue *hey_llvm_tls_provider_value(void);
HeyValue *hey_llvm_tls_provider_version_value(void);
HeyValue *hey_llvm_tls_connect_value(HeyValue *host, HeyValue *port, HeyValue *options);
HeyValue *hey_llvm_tls_listen_value(HeyValue *host, HeyValue *port, HeyValue *options);
HeyValue *hey_llvm_tls_accept_value(HeyValue *listener, HeyValue *options);
HeyValue *hey_llvm_tls_info_value(HeyValue *connection);
HeyValue *hey_llvm_child_wait_value(HeyValue *child, HeyValue *timeout);
HeyValue *hey_llvm_child_poll_value(HeyValue *child);
HeyValue *hey_llvm_child_terminate_value(HeyValue *child);
HeyValue *hey_llvm_child_kill_value(HeyValue *child);
long hey_llvm_child_pid_i64(HeyValue *child);
HeyValue *hey_llvm_process_signal_value(HeyValue *target, HeyValue *sig);
long hey_llvm_process_install_sigterm_handler_i64(void);
long hey_llvm_process_sigterm_requested_i64(void);
long hey_llvm_process_clear_sigterm_i64(void);
long hey_llvm_process_restore_sigterm_handler_i64(void);
long hey_llvm_cpu_count_i64(void);

/* v614a Fast Binary Codec, IEEE-754 Bitcast, CRC32C & Wire v2 */
long hey_llvm_float_to_bits_i64(double value);
double hey_llvm_float_from_bits_f64(long bits);
long hey_llvm_crc32c_bytes_i64(HeyValue *bytes);
HeyValue *hey_llvm_codec_encode_value(HeyValue *value);
HeyValue *hey_llvm_codec_decode_value(HeyValue *buf, HeyValue *limits);

/* v614a Parallel Work-Stealing Streams & Zero-Sleep Job Stages */
HeyValue *hey_llvm_streams_stage_parallel_value(HeyValue *entries, HeyValue *callable, HeyValue *kind, long workers, long ordered);
HeyValue *hey_llvm_jobs_enqueue_wait_value(HeyValue *job, HeyValue *payload, long timeout_ms);
HeyValue *hey_llvm_jobs_collect_unordered_value(HeyValue *job, HeyValue *receipts, long timeout_ms);

/* v614a Distributed Cluster Links, Listener, Actors & Horizontal Jobs */
long hey_llvm_dist_actor_bind_node_i64(HeyValue *node_info);
long hey_llvm_dist_actor_register_hook_i64(HeyValue *hook_fn);
HeyValue *hey_llvm_dist_actor_make_proxy_value(HeyValue *proxy_spec);
HeyValue *hey_llvm_dist_actor_info_value(HeyValue *actor);
long hey_llvm_dist_actor_notify_down_i64(HeyValue *node_name, HeyValue *incarnation, long remote_pid, HeyValue *reason);
HeyValue *hey_llvm_dist_actor_seed_defs_value(void);
HeyValue *hey_llvm_dist_actor_def_name_value(HeyValue *def_or_name);
HeyValue *hey_llvm_dist_actor_spawn_by_def_value(HeyValue *def_or_name, HeyValue *args_array);
long hey_llvm_dist_register_inbound_i64(HeyValue *handler_fn);
HeyValue *hey_llvm_dist_link_open_value(HeyValue *cfg);
HeyValue *hey_llvm_dist_link_send_value(long link_id, long flags, long ftype, long channel, long corr_id, HeyValue *payload);
HeyValue *hey_llvm_dist_link_rpc_value(long link_id, long channel, HeyValue *payload, long timeout_ms);
long hey_llvm_dist_link_close_i64(long link_id, long send_bye);
HeyValue *hey_llvm_dist_link_status_value(long link_id);
long hey_llvm_dist_link_set_gossip_i64(HeyValue *gossip_bytes);
HeyValue *hey_llvm_dist_listener_start_value(HeyValue *cfg);
long hey_llvm_dist_listener_stop_i64(long listener_id);
long hey_llvm_jobs_cluster_register_i64(HeyValue *hook_fn);
HeyValue *hey_llvm_jobs_local_names_value(void);
HeyValue *hey_llvm_jobs_exec_local_value(HeyValue *job_name, HeyValue *payload);
HeyValue *hey_llvm_dist_state_get_value(long slot);
long hey_llvm_dist_state_set_i64(long slot, HeyValue *val);
HeyValue *hey_llvm_dist_state_step_value(long slot, HeyValue *step_fn, HeyValue *arg);
HeyValue *hey_llvm_dist_state_wait_value(long slot, HeyValue *poll_fn, HeyValue *arg, long timeout_ms);
long hey_llvm_dist_ticker_start_i64(long interval_ms, HeyValue *tick_fn);
long hey_llvm_dist_ticker_stop_i64(void);
long hey_llvm_dist_spawn_work_i64(HeyValue *work_fn, HeyValue *arg);
HeyValue *hey_llvm_dist_plane_stats_value(void);

#ifdef __cplusplus
}
#endif

#endif
