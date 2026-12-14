// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_RUNTIME_H
#define JYT_RUNTIME_H

#ifndef JYT_VERSION
#define JYT_VERSION "unknown"
#endif

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include "jyt_brand.h"
#include "jyt_str.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct JytActor JytActor;
typedef struct JytValue JytValue;
typedef struct JytJsonObject JytJsonObject;
typedef struct JytJsonArray JytJsonArray;
typedef struct JytBytesBacking JytBytesBacking;
typedef struct JytStringBacking JytStringBacking;
typedef struct JytIoHandle JytIoHandle;
typedef struct JytCallable JytCallable;
/* A Hey String at the C boundary; see HEY STRING AT THE C BOUNDARY below. */
typedef struct JytSds { const char *data; } JytSds;
typedef struct JytBigInt JytBigInt;
typedef struct JytSecret JytSecret;
typedef struct JytTensor JytTensor;
typedef struct JytNativeHandleBox JytNativeHandleBox;
/* A record-MIR actor turn: it consumes the message, reads and writes the running actor's slots through
 * jyt_llvm_actor_slot_value/jyt_llvm_actor_slot_store, and returns nonzero while the actor continues. */
typedef long (*JytRecordActorStepFn)(JytValue *message);
typedef JytValue *(*JytLlvmWorkerFn)(JytValue *message);

typedef enum {
  JYT_NIL = 0,
  JYT_STRING = 1,
  JYT_INT = 2,
  JYT_BOOL = 3,
  JYT_ACTOR = 4,
  JYT_STOP = 5,
  JYT_JSON = 6,
  JYT_ARRAY = 7,
  JYT_FLOAT = 8,
  JYT_BYTES = 9,
  JYT_IO_HANDLE = 10,
  JYT_CALLABLE = 11,
  JYT_ACTOR_DEFINITION = 12,
  /* An Int beyond i64 (L-LAN-30): an immutable reference-counted limb block. Never holds an i64-sized value. */
  JYT_BIGINT = 14,
  /* A String or Bytes that prints as [secret], refuses JSON and ordering, and compares in constant time (C6). */
  JYT_SECRET = 15,
  /* An immutable reference-counted contiguous N-D numeric tensor (f32/f64/i64) with AMX/Metal/CUDA dispatch. */
  JYT_TENSOR = 16,
  /* A typed native FFI handle box with immutable 64-bit type_id, type_name, finalizer, and liveness flag (L-TYP-08). */
  JYT_NATIVE_HANDLE = 17
} JytKind;

#ifdef JYT_VALUE_LAYOUT_COMPACT16
typedef struct JytCompactBytes {
  atomic_size_t refs;
  unsigned char *data;
  size_t length;
  JytBytesBacking *backing;
} JytCompactBytes;
#endif

struct JytValue {
  JytKind kind;
  /* Reference count of a heap box CELL, independent of its payload's backing
   * owner. Zero means sole-owned. Stack/aggregate JytValues do not own cells.
   * Cell counts are non-atomic; thread handoff must isolate values rather than
   * share a box pointer. Canonical construction initializes this header and
   * jyt_box_store preserves it when replacing an existing cell's payload. */
  unsigned int box_refs;
  union {
#ifdef JYT_VALUE_LAYOUT_COMPACT16
    /* L-PRF-15 Option B: Compact 16-byte JytValue layout.
     * JYT_STRING: bit 0 == 1 => 7-byte inline SSO (tag = (len << 1) | 1, bytes[0..len));
     *             bit 0 == 0 => aligned SDS data pointer (or NULL for empty).
     * JYT_BYTES:  refcounted JytCompactBytes * descriptor. */
    uint64_t str_compact;
    const char *str_sds;
    struct {
      unsigned char tag;
      unsigned char bytes[7];
    } str_inline;
    JytCompactBytes *bytes_box;
#else
    /* The same canonical value used by typed compiled String operations.
     * Stored values own their bytes (short/static/owned); a BORROWED view must
     * be promoted before a box, collection or message takes ownership. */
    JytStr str;
    struct {
      unsigned char *data;
      size_t length;
      JytBytesBacking *backing;
    } bytes_value;
#endif
    long int_value;
    double float_value;
    int bool_value;
    JytActor *actor_value;
    JytJsonObject *json_value;
    JytJsonArray *array_value;
    JytIoHandle *io_handle_value;
    JytCallable *callable_value;
    JytBigInt *bigint_value;
    JytSecret *secret_value;
    JytTensor *tensor_value;
    JytNativeHandleBox *native_handle_value;
  } as;
};

#ifdef JYT_VALUE_LAYOUT_COMPACT16
_Static_assert(sizeof(JytValue) == 16, "Compact16 JytValue must be exactly 16 bytes");
_Static_assert(offsetof(JytValue, as) == 8, "JytValue payload starts at offset 8");
_Static_assert(sizeof(((JytValue *)0)->as) == 8, "Compact16 JytValue payload union is 8 bytes");
#else
_Static_assert(sizeof(JytValue) == 32, "Default JytValue is 32 bytes");
_Static_assert(offsetof(JytValue, as) == 8, "JytValue payload starts at offset 8");
_Static_assert(sizeof(((JytValue *)0)->as) == 24, "JytValue payload union is 24 bytes");
_Static_assert(sizeof(((JytValue *)0)->as.str) == 16, "boxed String stores canonical JytStr16");
_Static_assert(sizeof(JytStr) <= sizeof(((JytValue *)0)->as), "JytStr fits the JytValue payload");
_Static_assert(_Alignof(JytStr) <= _Alignof(JytValue), "JytStr alignment fits the JytValue payload");
#endif

/* Replace an existing heap cell's payload without copying the source's cell
 * header. Cell identity belongs to the destination. Fresh cell construction
 * instead initializes its header; inline aggregate fields and stack outputs
 * are ordinary values. The census derives assignment candidates from compiler
 * diagnostics and checks the reviewed destination-owner provenance. */
/* Consuming `_owned` shims require a uniquely owned cell. JYT_RC_ASSERT checks
 * that precondition without adding checks to ordinary shipping execution. */
void jyt_box_assert_sole(const JytValue *box, const char *site);

/* Consume the incoming value into an owning storage boundary. Borrowed String
 * views stay local; all stored Strings use the canonical owned/static/short form. */
static inline JytValue jyt_value_for_storage(JytValue value) {
#ifndef JYT_VALUE_LAYOUT_COMPACT16
  if (value.kind == JYT_STRING && jyt_str_class(&value.as.str) == JYT_STR_BORROWED)
    value.as.str = jyt_str_to_owned(&value.as.str);
#endif
  value.box_refs = 0;
  return value;
}

static inline void jyt_box_store(JytValue *dst, JytValue v) {
  unsigned int keep = dst->box_refs;
  *dst = jyt_value_for_storage(v);
  dst->box_refs = keep;
}

void jyt_runtime_init(void);
void jyt_runtime_drain_actors(void);
void jyt_runtime_shutdown(void);
void jyt_runtime_set_argv(int argc, char **argv);
void jyt_runtime_clear_error(void);
int jyt_runtime_error_count(void);
void jyt_runtime_error(const char *message);
/* A runtime error raised by compiled code; the message is a Hey String. */
/* Why a unit of work failed: the closed set of reason kinds (docket C2). Links, monitors, supervisors and Job
 * results carry the kind; the message is for people. jyt_runtime_error raises the native kind (a runtime
 * operation refused its input); `fail` raises user. */
typedef enum JytFailureKind {
  JYT_FAILURE_NATIVE = 0,
  JYT_FAILURE_ARITHMETIC,
  JYT_FAILURE_INDEX,
  JYT_FAILURE_KEY,
  JYT_FAILURE_CONVERSION,
  JYT_FAILURE_STACK_OVERFLOW,
  JYT_FAILURE_BUDGET,
  JYT_FAILURE_USER
} JytFailureKind;
void jyt_runtime_fail(JytFailureKind kind, const char *message);
/* Borrow counted message data; copy the complete reason before any recovery
 * jump. Internal String diagnostics must not pass through a C-string length. */
void jyt_runtime_fail_range(JytFailureKind kind, const char *message, size_t length);
const char *jyt_failure_kind_name(JytFailureKind kind);
JytFailureKind jyt_runtime_last_failure_kind(void);
void jyt_runtime_error_silence_push(void);
void jyt_runtime_error_silence_pop(void);
/* A unit of work's recovery point: while one is pushed on a thread, a runtime error on that thread
 * jumps back to it instead of exiting the process or returning a made-up value, so nothing after the
 * error runs and only that unit fails. Per thread; units nest. Mark it right after the push:
 *
 *   JytRuntimeRecovery recovery;
 *   jyt_runtime_recovery_push(&recovery);
 *   if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) { jyt_runtime_recovery_pop(&recovery, 1); ...the unit failed... }
 *   ...run the unit...
 *   jyt_runtime_recovery_pop(&recovery, 0);
 *
 * The frames between the error and the mark are abandoned. A compiled frame that owns values registers
 * its owner slots (JytFrameCleanup below), and the jump releases those; a value held only in a register
 * of an abandoned frame still leaks. Locals of the marking function that change after the mark must be
 * volatile (the setjmp rule). */
/* A compiled frame's owner slots. Pushed at frame entry and popped before every return, which releases its
 * own owners; only a recovery jump that abandons the frame releases them here, newest frame first, and nulls
 * each slot. One kind per slot: 'v' heap-box pointer, 'V' owned stack JytValue,
 * 's' raw SDS boundary pointer. A V slot must be set to nil before its value is
 * transferred to a consuming callee; normal release also resets it before pop.
 * 'S' a stable 16-byte JytStr owner shadow, 'a' Int array buffer,
 * 'f' a runtime-private malloc buffer released with free (never an SDS pointer).
 * 'b' a native-private unfinished JytBuffer, disposed from its allocation base;
 * the slot points to the buffer struct, not its interior data pointer.
 * Compiled MIR admits only its canonical v/S shadow kinds. JytStr shadows
 * are initialized/reset to empty; empty is a valid value, never a failure tag. */
typedef struct JytFrameCleanup {
  struct JytFrameCleanup *outer;
  void *const *slots;
  const char *kinds;
  long count;
} JytFrameCleanup;
void jyt_frame_cleanup_push(JytFrameCleanup *frame, void *const *slots, const char *kinds, long count);
void jyt_frame_cleanup_pop(JytFrameCleanup *frame);
typedef struct JytRuntimeRecovery {
  jmp_buf jump;
  struct JytRuntimeRecovery *outer;
  JytFrameCleanup *frames;
  int silence_depth;
  int probe_depth;
  void *region; /* the active region at the mark; a jump closes every region opened after it */
} JytRuntimeRecovery;
/* _setjmp: on Darwin and glibc plain setjmp also saves the signal mask, a system call per unit.
 * musl declares no _setjmp under -std=c11, and its plain setjmp never saves the mask. */
#if defined(__APPLE__) || defined(__GLIBC__)
#define JYT_RUNTIME_RECOVERY_MARK(recovery) _setjmp((recovery)->jump)
#define JYT_RUNTIME_RECOVERY_LONGJMP(recovery) _longjmp((recovery)->jump, 1)
#else
#define JYT_RUNTIME_RECOVERY_MARK(recovery) setjmp((recovery)->jump)
#define JYT_RUNTIME_RECOVERY_LONGJMP(recovery) longjmp((recovery)->jump, 1)
#endif
void jyt_runtime_recovery_push(JytRuntimeRecovery *recovery);
/* `unwound` is 1 on the path the jump took: it restores the thread state the abandoned frames left behind. */
void jyt_runtime_recovery_pop(JytRuntimeRecovery *recovery, int unwound);
/* Run a compiled ordinary entry with a recovery mark live across its callback.
 * Success returns the callback's fixed-width status; unhandled failure returns
 * 70 after frame cleanup, preserving its reason. Active error probes and a
 * missing callback are rejected with 70 before invoking any callback. */
int64_t jyt_runtime_run_entry(int64_t (*entry)(void));
/* After a catch that only cleaned up its own layer: jump on to the next recovery point out. With none,
 * it behaves as an error outside any unit (exit 70, or return in REPL mode). */
void jyt_runtime_recovery_resume_outer(void);
/* The text of the last runtime error raised on this thread. */
/* Bounded legacy C-string preview; full recovery bytes use the counted accessor. */
const char *jyt_runtime_last_error_message(void);
/* Safepoints (see jyt_rt_errors.c): G lowers each MIR `safepoint` to `if (frame < jyt_unit_guard) jyt_safepoint_slow(site)`. */
enum { JYT_UNIT_REASON_NONE = 0, JYT_UNIT_REASON_STACK_OVERFLOW = 1, JYT_UNIT_REASON_TIMEOUT = 2, JYT_UNIT_REASON_STOPPED = 3, JYT_UNIT_REASON_CANCELLED = 4, JYT_UNIT_REASON_PREEMPT = 5 };
typedef struct JytThreadErrors {
  JytRuntimeRecovery *recovery;
  JytRuntimeRecovery *count_errors_unit;
  JytFrameCleanup *frames;
  int probe_depth;
  int count;
} JytThreadErrors;
typedef struct JytHotTls {
  JytThreadErrors errors;
  _Atomic uintptr_t unit_guard;
  void *box_pool;
  void *zero_rc_arena;
} JytHotTls;
extern _Thread_local JytHotTls jyt_hot_tls;
extern _Atomic uintptr_t jyt_fast_unit_guard;
#define jyt_unit_guard (jyt_hot_tls.unit_guard)
#define jyt_thread_errors (jyt_hot_tls.errors)
extern _Thread_local _Atomic int jyt_unit_reason;
extern _Atomic uint8_t jyt_safepoint_armed;
extern uint8_t jyt_array_fast_bypass;
extern _Atomic int jyt_concurrent_user_threads;
void jyt_safepoint_thread_start(void);
void jyt_safepoint_slow(uint32_t site);
void jyt_unit_fail_reason(int reason, uint32_t site);
/* A deadline on the running unit (a Job attempt, a request): when it passes, the watchdog sets this thread's
 * jyt_unit_reason to TIMEOUT and raises its jyt_unit_guard, so the unit's next safepoint fails that unit alone.
 * end is called on every exit of the unit, including the failure unwind; it accepts NULL. */
void *jyt_unit_deadline_begin(unsigned long long timeout_ns);
void jyt_unit_deadline_end(void *deadline);
void jyt_runtime_error_range(const char *message, size_t length);
/* A probe asks whether a call raised a runtime error without failing the unit: inside a probe an error
 * returns to its caller, as in REPL mode, but only on this thread. end returns 1 when one was raised. */

JytValue jyt_nil(void);
JytValue jyt_string(const char *value);
/* Borrow exactly length bytes; the returned String owns its storage. */
JytValue jyt_string_from_range(const char *value, size_t length);
/* SDS STRINGS (docs/agents/sds-strings.md): the data pointer is the String; its header precedes it. */
JytStringBacking *jyt_sds_header(const char *data);
char *jyt_sds_new(const char *bytes, size_t length);
/* A static, immortal SDS String literal for native C code that calls compiled-code entry points (fixtures,
 * hand-written drivers): the same layout as the emitter's literal globals -- a 32-byte header (immortal
 * reference count, base pointing at the bytes, length, capacity) then the bytes and NUL, 16-byte aligned. */
#define JYT_SDS(text) (__extension__ ({ \
  static struct { size_t refs; const char *base; size_t length; size_t cap_origin; char bytes[sizeof(text)]; } \
    __attribute__((aligned(16))) jyt_sds_literal_ = {(size_t)1 << 62, jyt_sds_literal_.bytes, sizeof(text) - 1, sizeof(text) - 1, text}; \
  (const char *)jyt_sds_literal_.bytes; }))
/* A HEY STRING AT THE C BOUNDARY. A runtime entry point that receives a Hey String takes a JytSds, never a plain
 * `const char *`: DATA is an SDS data pointer whose header holds the length, so the length crosses into C and is
 * never measured again. Being a struct, a plain `char *` passed by mistake is a compile error; it is passed
 * exactly like a pointer (one register), so compiled code passes the `ptr` it already holds. A C caller builds
 * one with jyt_sds_from_cstr for a C string at run time: that is where the length is first computed (the one
 * strlen), and the caller releases its .data with jyt_sds_release. */
JytSds jyt_sds_from_cstr(const char *text);
/* ONE LENGTH ACCESSOR. A Hey String's byte length is read through jyt_string_length and nowhere else: `len`,
 * every runtime String operation, and compiled code (whose `len` calls the ABI symbol jyt_sds_length, whose
 * body is this accessor). It reads only the stored size, never strlen. Today a String is stored two ways: a
 * raw SDS data pointer (the length lives in the header before the bytes) and a boxed JytValue (str.length,
 * authoritative even for a borrowed view that has no header). The 16-byte German-string switch (WP12,
 * runtime/jyt_str.h: JytStr, whose length is jyt_str_length) changes only this block. A `const char *` that
 * is not known to be an SDS String must never reach the char* arm: the header reader aborts on it. */
size_t jyt_string_header_length(const char *data);
size_t jyt_sds_length(const char *data);
size_t jyt_sds_refs(const char *data);
void jyt_sds_retain(const char *data);
void jyt_sds_release(const char *data);
#ifdef JYT_VALUE_LAYOUT_COMPACT16
static inline int jyt_value_str_is_inline(const JytValue *value) {
  return (value->as.str_inline.tag & 1u) != 0u;
}
static inline size_t jyt_string_value_length(const JytValue *value) {
  if (jyt_value_str_is_inline(value)) return (size_t)(value->as.str_inline.tag >> 1);
  return value->as.str_sds ? jyt_sds_length(value->as.str_sds) : 0u;
}
static inline const char *jyt_string_value_data(const JytValue *value) {
  if (jyt_value_str_is_inline(value)) return (const char *)value->as.str_inline.bytes;
  return value->as.str_sds ? value->as.str_sds : "";
}
static inline int jyt_value_str_is_owned_sds(const JytValue *value) {
  if (jyt_value_str_is_inline(value) || !value->as.str_sds) return 0;
  return atomic_load_explicit(&jyt_str_sds_header_of(value->as.str_sds)->refs, memory_order_relaxed) < JYT_STR_IMMORTAL_REFS;
}
static inline void jyt_value_str_retain(const JytValue *value) {
  if (!jyt_value_str_is_inline(value) && value->as.str_sds) jyt_sds_retain(value->as.str_sds);
}
static inline void jyt_value_str_release(const JytValue *value) {
  if (!jyt_value_str_is_inline(value) && value->as.str_sds) jyt_sds_release(value->as.str_sds);
}
static inline JytStr jyt_value_to_heystr_borrowed(const JytValue *value) {
  return jyt_str_borrow_bytes(jyt_string_value_data(value), jyt_string_value_length(value));
}
static inline JytStr jyt_value_to_heystr_owned(const JytValue *value) {
  if (jyt_value_str_is_inline(value)) {
    size_t n = (size_t)(value->as.str_inline.tag >> 1);
    JytStr s = jyt_str_empty();
    s.length = (uint32_t)n;
    if (n) memcpy(s.bytes, value->as.str_inline.bytes, n);
    return s;
  }
  return value->as.str_sds ? jyt_str_from_sds(value->as.str_sds) : jyt_str_empty();
}
static inline void jyt_value_set_str_consume(JytValue *dst, JytStr s) {
  dst->kind = JYT_STRING;
  dst->box_refs = 0;
  dst->as.str_compact = 0;
  if (s.length <= 7u) {
    dst->as.str_inline.tag = (unsigned char)((s.length << 1) | 1u);
    if (s.length) memcpy(dst->as.str_inline.bytes, s.bytes, s.length);
    return;
  }
  JytStrClass cls = jyt_str_class(&s);
  if (cls == JYT_STR_OWNED || cls == JYT_STR_STATIC) {
    dst->as.str_sds = jyt_str_data(&s);
    return;
  }
  dst->as.str_sds = jyt_sds_new(jyt_str_data(&s), s.length);
}
static inline int jyt_value_str_eq(const JytValue *a, const JytValue *b) {
  if (a->as.str_compact == b->as.str_compact) return 1;
  size_t la = jyt_string_value_length(a);
  size_t lb = jyt_string_value_length(b);
  if (la != lb) return 0;
  return la == 0 || memcmp(jyt_string_value_data(a), jyt_string_value_data(b), la) == 0;
}
static inline int jyt_value_str_cmp(const JytValue *a, const JytValue *b) {
  size_t la = jyt_string_value_length(a), lb = jyt_string_value_length(b);
  size_t shared = la < lb ? la : lb;
  if (shared) {
    int order = memcmp(jyt_string_value_data(a), jyt_string_value_data(b), shared);
    if (order) return order < 0 ? -1 : 1;
  }
  return (la > lb) - (la < lb);
}
static inline unsigned char *jyt_bytes_value_data(const JytValue *v) { return v->as.bytes_box ? v->as.bytes_box->data : NULL; }
static inline size_t jyt_bytes_value_length(const JytValue *v) { return v->as.bytes_box ? v->as.bytes_box->length : 0u; }
static inline JytBytesBacking *jyt_bytes_value_backing(const JytValue *v) { return v->as.bytes_box ? v->as.bytes_box->backing : NULL; }
#else
static inline JYT_STR_ALWAYS_INLINE size_t jyt_string_value_length(const JytValue *value) { return jyt_str_length(&value->as.str); }
/* Borrowed counted bytes: VALUE must remain at its stable address while the
 * pointer is used. This is not a NUL-terminated C-string conversion. */
static inline JYT_STR_ALWAYS_INLINE const char *jyt_string_value_data(const JytValue *value) { return jyt_str_data(&value->as.str); }
static inline JYT_STR_ALWAYS_INLINE int jyt_value_str_is_owned_sds(const JytValue *value) { return jyt_str_class(&value->as.str) == JYT_STR_OWNED; }
static inline JYT_STR_ALWAYS_INLINE void jyt_value_str_retain(const JytValue *value) { jyt_str_retain(&value->as.str); }
static inline JYT_STR_ALWAYS_INLINE void jyt_value_str_release(const JytValue *value) { jyt_str_release(&value->as.str); }
static inline JytStr jyt_value_to_heystr_borrowed(const JytValue *value) { return value->as.str; }
static inline JytStr jyt_value_to_heystr_owned(const JytValue *value) { return jyt_str_to_owned(&value->as.str); }
static inline void jyt_value_set_str_consume(JytValue *dst, JytStr s) {
  dst->kind = JYT_STRING;
  dst->box_refs = 0;
  dst->as.str = jyt_str_class(&s) == JYT_STR_BORROWED ? jyt_str_to_owned(&s) : s;
}
static inline int jyt_value_str_eq(const JytValue *a, const JytValue *b) { return jyt_str_eq(&a->as.str, &b->as.str); }
static inline int jyt_value_str_cmp(const JytValue *a, const JytValue *b) { return jyt_str_cmp(&a->as.str, &b->as.str); }
static inline unsigned char *jyt_bytes_value_data(const JytValue *v) { return v->as.bytes_value.data; }
static inline size_t jyt_bytes_value_length(const JytValue *v) { return v->as.bytes_value.length; }
static inline JytBytesBacking *jyt_bytes_value_backing(const JytValue *v) { return v->as.bytes_value.backing; }
#endif
/* Caller-owned C-string lease; NULL refuses embedded NUL. Free *heap_out after use. */
const char *jyt_string_value_cstr(const JytValue *value, char *scratch, size_t scratch_size, char **heap_out);
/* strcmp-style ordering against a declared C string, without truncating the
 * counted Hey String at an embedded NUL. */
int jyt_string_value_compare_cstr(const JytValue *value, const char *literal);
#define jyt_string_length(s) _Generic((s), \
  JytValue *: jyt_string_value_length, const JytValue *: jyt_string_value_length, \
  char *: jyt_string_header_length, const char *: jyt_string_header_length)(s)
char *jyt_sds_append_unique(char *data, const char *bytes, size_t length);
char *jyt_sds_concat(const char *left, size_t left_length, const char *right, size_t right_length);
char *jyt_sds_concat_slack(const char *left, size_t left_length, const char *right, size_t right_length);
char *jyt_sds_adopt(char *malloced);
char *jyt_sds_from_value(const JytValue *value);
JytValue jyt_sds_to_value(const char *data);
JytValue jyt_bytes_from_parts(const unsigned char *data, size_t length);
JytValue jyt_bytes_view(JytValue bytes, size_t offset, size_t length);
JytValue jyt_bytes_from_hex_cstr(const char *hex);
JytValue jyt_int(long value);
JytValue jyt_float(double value);
JytValue jyt_bool(int value);
JytValue jyt_stop_value(void);
JytValue jyt_actor_value(JytActor *actor);
/* A compiled callable owns a defining-unit adapter, never a name lookup.
 * argv and its boxes are borrowed for the call; the entry returns an owned box.
 * The runtime prepends captured arguments before entering this ABI. */
typedef JytValue *(*JytCallableEntry)(JytValue **argv, long argc);
/* Callable effects are a mask over the definition's ORIGINAL parameter positions: bit i is set when parameter i
 * owns its argument (consume or update). A mask travels in a C long, so it names positions 0 to 30. */
/* How a compiled callable binds a call's arguments: by position, or by its declaration (keyword, rest or defaulted
 * parameters), when its entry is the spread-pair instance that takes one List and one Map. */
#define JYT_CALLABLE_BINDS_BY_POSITION 0
#define JYT_CALLABLE_BINDS_BY_DECLARATION 1
JytValue jyt_callable_named(const char *name, long arity);
JytValue jyt_actor_definition_direct(const char *name, long arity, JytRecordActorStepFn step, int64_t state_count);
JytValue jyt_callable_bind(JytValue callable, JytValue bound_value);
const char *jyt_callable_name(JytValue value);
long jyt_callable_arity(JytValue value);
int jyt_callable_is_actor_definition(JytValue value);
JytValue jyt_callable_environment(JytValue value);
long jyt_callable_bound_count(JytValue value);
JytValue jyt_reflection_function_builtin(JytValue callable);
JytValue jyt_reflection_arity_builtin(JytValue callable);
JytValue jyt_reflection_source_builtin(JytValue callable);
JytValue jyt_reflection_source_location_builtin(JytValue callable);
JytValue jyt_reflection_function_name_builtin(JytValue callable);
JytValue jyt_eval_available_builtin(void);
JytValue jyt_eval_callable_builtin(JytValue source);
JytValue jyt_eval_expression_builtin(JytValue source);
JytValue jyt_eval_into_session_builtin(JytValue source);
JytValue jyt_callable_bound_at(JytValue value, long index);
JytValue jyt_allocations_value(void);
void jyt_allocations_reset(void);
JytValue jyt_shape_value(JytValue value);
JytValue jyt_shape_id_value(JytValue value);
JytValue jyt_value_clone(JytValue value);

void jyt_value_release(JytValue value);
int jyt_value_is_stop(JytValue value);
char *jyt_value_to_owned_cstr(JytValue value);

JytValue jyt_add(JytValue left, JytValue right);
JytValue jyt_sub(JytValue left, JytValue right);
JytValue jyt_mul(JytValue left, JytValue right);
JytValue jyt_div_op(JytValue left, JytValue right);
JytValue jyt_mod(JytValue left, JytValue right);
JytValue jyt_pow(JytValue left, JytValue right);
JytValue jyt_bitwise_and(JytValue left, JytValue right);
JytValue jyt_bitwise_or(JytValue left, JytValue right);
JytValue jyt_bitwise_xor(JytValue left, JytValue right);
JytValue jyt_shift_left(JytValue left, JytValue right);
JytValue jyt_shift_right(JytValue left, JytValue right);
/* T1: equality as an observation -- unlike jyt_eq/jyt_ne it neither clones nor releases; it peeks borrows and rejects on a tag mismatch. */
int jyt_value_equal_borrowed(JytValue left, JytValue right);
JytValue jyt_neg(JytValue value);
/* Big integers (L-LAN-30): Int has two runtime forms, JYT_INT and JYT_BIGINT; every result is canonical. The
 * *_any operations consume their operands and accept either form. */
int jyt_value_is_int(JytValue value);
int jyt_int_is_canonical(JytValue value);
/* The 4 GiB String cap: 1 when a String of this many bytes may exist. */
/* Secret (docket C6): construction, the one explicit reveal, and constant-time equality of two Secrets. */
JytValue jyt_secret_new_builtin(JytValue value);
JytValue jyt_secret_reveal_builtin(JytValue value);
void jyt_secret_retain(JytSecret *secret);
void jyt_secret_release(JytSecret *secret);
int jyt_secret_equal(JytValue left, JytValue right);
/* Typed native FFI handles (L-TYP-08): runtime type_id tagging, finalizer, and use-after-close protection. */
#ifndef JYT_NATIVE_EXPORT
#if defined(_WIN32)
#define JYT_NATIVE_EXPORT __declspec(dllexport)
#elif defined(__GNUC__) || defined(__clang__)
#define JYT_NATIVE_EXPORT __attribute__((visibility("default")))
#else
#define JYT_NATIVE_EXPORT
#endif
#endif
#ifndef JYT_NATIVE_HANDLE_FINALIZER_DEFINED
#define JYT_NATIVE_HANDLE_FINALIZER_DEFINED
typedef void (*JytNativeHandleFinalizer)(void *ptr);
#endif
JYT_NATIVE_EXPORT uint64_t jyt_native_v2_handle_type_id(const char *type_name);
JYT_NATIVE_EXPORT JytValue jyt_native_v2_handle_new_typed(const char *type_name, void *ptr, JytNativeHandleFinalizer fin);
JYT_NATIVE_EXPORT int jyt_native_v2_handle_unwrap_typed(JytValue val, const char *expected_type_name, void **out_ptr);
JYT_NATIVE_EXPORT const char *jyt_native_v2_handle_type_name(JytValue val);
JYT_NATIVE_EXPORT int jyt_native_v2_handle_close(JytValue val);
JytValue jyt_int_add_any(JytValue left, JytValue right);
JytValue jyt_int_sub_any(JytValue left, JytValue right);
JytValue jyt_int_mul_any(JytValue left, JytValue right);
JytValue jyt_int_div_any(JytValue left, JytValue right);
JytValue jyt_int_mod_any(JytValue left, JytValue right);
JytValue jyt_int_neg_any(JytValue value);
JytValue jyt_int_pow_any(JytValue base, JytValue exponent);
JytValue jyt_int_shl_any(JytValue value, long count);
JytValue jyt_int_shr_any(JytValue value, long count);
int jyt_int_compare_any(JytValue left, JytValue right);
int jyt_int_compare_double(JytValue left, double right);
void jyt_bigint_retain(JytBigInt *b);
void jyt_bigint_release(JytBigInt *b);
char *jyt_bigint_to_decimal(const JytBigInt *b);
/* On 1, writes an owned logical JytValue to caller's nonnull ordinary fresh/empty out slot
 * (no live payload, not an existing heap box); caller releases it. On 0, out is unchanged. */
int jyt_bigint_parse_decimal(const char *text, size_t length, JytValue *out);
int jyt_bigint_to_double(const JytBigInt *b, double *out);
JytValue *jyt_llvm_int_pow_value(long a, long b);
JytValue *jyt_llvm_i64_to_mi(int64_t value);
int64_t jyt_llvm_mi_to_i64(JytValue *value);
int64_t jyt_llvm_arg_mi_to_i64(JytValue *value);
JytValue *jyt_llvm_mi_to_dynamic(JytValue *value);
JytValue *jyt_llvm_mi_consume_to_dynamic(JytValue *value);
JytValue *jyt_llvm_checked_mi_value(JytValue *value);
JytValue *jyt_llvm_checked_arg_mi_value(JytValue *value);
double jyt_llvm_mi_to_f64(JytValue *value);
JytStr jyt_llvm_i64_to_str(int64_t value);
JytStr jyt_llvm_f64_to_str(double value);
JytStr jyt_llvm_bool_to_str(int64_t value);
JytStr jyt_llvm_mi_to_str(JytValue *value);
JytValue *jyt_llvm_i64_add_mi(int64_t a, int64_t b);
JytValue *jyt_llvm_i64_sub_mi(int64_t a, int64_t b);
JytValue *jyt_llvm_i64_mul_mi(int64_t a, int64_t b);
JytValue *jyt_llvm_i64_div_mi(int64_t a, int64_t b);
JytValue *jyt_llvm_i64_neg_mi(int64_t a);
JytValue *jyt_llvm_i64_shl_mi(int64_t a, int64_t n);
JytValue *jyt_llvm_mi_add(JytValue *left, JytValue *right);
JytValue *jyt_llvm_mi_sub(JytValue *left, JytValue *right);
JytValue *jyt_llvm_mi_mul(JytValue *left, JytValue *right);
JytValue *jyt_llvm_mi_div(JytValue *left, JytValue *right);
JytValue *jyt_llvm_mi_mod(JytValue *left, JytValue *right);
JytValue *jyt_llvm_mi_neg(JytValue *value);
int64_t jyt_llvm_mi_equal(JytValue *left, JytValue *right);
int64_t jyt_llvm_mi_not_equal(JytValue *left, JytValue *right);
int64_t jyt_llvm_mi_less(JytValue *left, JytValue *right);
int64_t jyt_llvm_mi_less_equal(JytValue *left, JytValue *right);
int64_t jyt_llvm_mi_greater(JytValue *left, JytValue *right);
int64_t jyt_llvm_mi_greater_equal(JytValue *left, JytValue *right);
int jyt_truthy(JytValue value);
void jyt_sleep_ms(JytValue value);
void jyt_says(JytValue value);
void jyt_print(JytValue value);
void jyt_warn(JytValue value);
void jyt_write_mode(JytValue target, JytValue value, JytValue mode);
void jyt_log(JytValue path, JytValue value);
JytValue jyt_read(JytValue source);
/* Consuming twin of jyt_read: reads the source, then releases it. */
JytValue jyt_read_mode(JytValue source, JytValue mode);
JytValue jyt_file_value(JytValue path, JytValue mode);
JytValue jyt_pipe_value(JytValue command, JytValue mode);
JytValue jyt_file_open_builtin(JytValue path, JytValue mode);
JytValue jyt_file_lock_exclusive_builtin(JytValue handle);
/* Actor-owned-IO (v1), structural transfer. Io.into_actor(handle) is intercepted by the interpreter, which
   BORROWS the source binding (no clone) so sole-ownership is the true refs==1, then arms it: use the *_borrowed
   form for a bound identifier (returns an armed clone to carry across; leaves the slot armed), the *_owned form
   for a temporary (arms and returns it). Both set *ok=0 and raise on a non-handle / poisoned / aliased source. */
/* Committed-crossing gate for a governed io-handle: structurally TAKE an armed handle (poison the source) or
   reject an unarmed/already-moved one. Called by jyt_value_isolate_owned and the interpreter spawn path. */
JytValue jyt_io_handle_cross_actor_boundary(JytValue value);
int jyt_io_handle_is_governed_value(JytValue value);
int jyt_io_handle_is_transfer_armed(JytValue value);
void jyt_io_handle_disarm_transfer(JytValue value);
JytValue *jyt_llvm_io_into_actor_borrowed(JytValue *handle);
JytValue jyt_stream_read_builtin(JytValue handle, JytValue max_bytes);
JytValue jyt_stream_read_exact_builtin(JytValue handle, JytValue count);
JytValue jyt_stream_read_until_builtin(JytValue handle, JytValue delimiter, JytValue limit);
JytValue jyt_stream_write_builtin(JytValue handle, JytValue value);
JytValue jyt_stream_write_all_builtin(JytValue handle, JytValue value);
JytValue jyt_stream_flush_builtin(JytValue handle);
JytValue jyt_stream_close_builtin(JytValue handle);
JytValue jyt_stream_eof_builtin(JytValue handle);
JytValue jyt_stream_closed_builtin(JytValue handle);
JytValue jyt_io_terminal_builtin(JytValue stream);
JytValue jyt_stream_set_timeout_builtin(JytValue handle, JytValue timeout_ms);
JytValue jyt_file_seek_builtin(JytValue handle, JytValue offset, JytValue origin);
JytValue jyt_file_tell_builtin(JytValue handle);
JytValue jyt_file_read_at_builtin(JytValue handle, JytValue offset, JytValue count);
JytValue jyt_file_write_at_builtin(JytValue handle, JytValue offset, JytValue value);
JytValue jyt_file_truncate_builtin(JytValue handle, JytValue size);
JytValue jyt_file_sync_builtin(JytValue handle);
JytValue jyt_process_spawn_builtin(JytValue args, JytValue options);
JytValue jyt_net_listen_builtin(JytValue host, JytValue port, JytValue options);
JytValue jyt_net_connect_builtin(JytValue host, JytValue port, JytValue options);
JytValue jyt_listener_accept_builtin(JytValue listener, JytValue timeout_ms);
JytValue jyt_connection_shutdown_builtin(JytValue connection, JytValue direction);
JytValue jyt_connection_address_builtin(JytValue connection, JytValue which);
JytValue jyt_connection_set_nodelay_builtin(JytValue connection, JytValue enabled);
JytValue jyt_udp_bind_builtin(JytValue host, JytValue port);
JytValue jyt_udp_send_to_builtin(JytValue socket, JytValue data, JytValue host, JytValue port);
JytValue jyt_udp_recv_from_builtin(JytValue socket, JytValue max_bytes, JytValue timeout_ms);
JytValue jyt_cancel_token_builtin(void);
JytValue jyt_cancel_builtin(JytValue token);
JytValue jyt_io_cancel_on_signals_builtin(JytValue token, JytValue signals);
JytValue jyt_io_select_builtin(JytValue handles, JytValue timeout_ms);
JytValue jyt_io_select_async_builtin(JytValue handles, JytValue timeout_ms, JytValue watcher, JytValue tag);
JytValue jyt_io_reactor_backend_builtin(void);
JytValue jyt_tls_available_builtin(void);
JytValue jyt_tls_provider_builtin(void);
JytValue jyt_tls_provider_version_builtin(void);
JytValue jyt_tls_connect_builtin(JytValue host, JytValue port, JytValue options);
JytValue jyt_tls_listen_builtin(JytValue host, JytValue port, JytValue options);
JytValue jyt_tls_accept_builtin(JytValue listener, JytValue options);
JytValue jyt_child_wait_builtin(JytValue child, JytValue timeout_ms);
JytValue jyt_child_poll_builtin(JytValue child);
JytValue jyt_child_terminate_builtin(JytValue child);
JytValue jyt_child_kill_builtin(JytValue child);
JytValue jyt_child_pid_builtin(JytValue child);
JytValue jyt_process_signal_builtin(JytValue target, JytValue sig);
JytValue jyt_pipes_create_builtin(JytValue capacity);
JytValue jyt_stdin_value(void);
JytValue jyt_stdout_value(void);
JytValue jyt_stderr_value(void);
JytValue jyt_argv_value(void);
void jyt_fail(JytValue value);
JytValue jyt_debug_fail_at_builtin(JytValue file, JytValue line, JytValue column, JytValue function_name, JytValue message);
void jyt_fail_diagnostic(JytValue diagnostic);
void jyt_llvm_fail_value(JytValue *value);
void jyt_llvm_fail_borrowed_value(JytValue *value);
/* MIR's raw String failure operand: the owned variant discharges its SDS
 * before publication can abandon the frame; the borrowed variant leaves it. */
void *jyt_region_push(void);
void jyt_region_pop(void *region);
void jyt_region_mark_zero_rc(void *region);
void jyt_region_reset_mark(void *region);
void *jyt_region_token_arena(void *region);
void *jyt_region_fiber_save(void);
void jyt_region_fiber_restore(void *parked);
JytValue *jyt_llvm_region_promote_value(JytValue *value);
JytStr jyt_llvm_region_promote_str(const JytStr *value);
JytValue *jyt_runtime_box_value(JytValue value);
JytValue *jyt_llvm_debug_fail_at_borrowed_value(JytValue *file, long line, long column, JytValue *function_name, JytValue *message);

JytValue jyt_range_until(JytValue start, JytValue stop);
JytValue jyt_range_closed(JytValue start, JytValue stop);
JytValue jyt_json_get_key(JytValue object, const char *key);
JytValue jyt_json_put(JytValue object, JytValue key, JytValue value);
JytValue jyt_json_put_key(JytValue object, const char *key, JytValue value);
JytValue jyt_json_stringify(JytValue value);
JytValue jyt_json_stringify_canonical(JytValue value);
JytValue jyt_json_array_new_values(size_t count, JytValue values[]);
JytValue jyt_json_empty_array(void);
JytValue jyt_json_empty_object(void);
JytValue jyt_json_push(JytValue collection, JytValue value);
JytValue jyt_json_len(JytValue value);
JytValue jyt_json_delete(JytValue collection, JytValue key);
JytValue jyt_json_keys(JytValue value);
JytValue jyt_json_values(JytValue value);
JytValue jyt_json_entries(JytValue value);

/* Bare-dot `value.items` only -- own key wins over the entries receiver. */
/* A present key wins at its own access site: the whole bare-dot native accessor protocol, one primitive. */
/* Thin Web PAL: socket/worker loop, longevity monitor, and OS-thread handler deadline watchdog. */
typedef JytValue (*JytWebHandlerFn)(const char *name, JytValue callable, JytValue request, int *ok);
typedef JytValue (*JytWebServeDispatchFn)(JytValue dispatch_fn, JytValue *armed, JytValue *raw, JytValue *peer);
JytValue jyt_web_call_contained(JytWebHandlerFn handler, const char *name, JytValue callable, JytValue request, int *ok,
                                JytValue route, int *failed);
JytValue jyt_web_raw_string_borrowed(JytValue raw);
JytValue jyt_web_call_contained_with_handler(JytWebHandlerFn handler, JytValue callable, JytValue request,
                                             JytValue route, JytValue mw_name, JytValue silence);
JytValue jyt_web_call_contained_borrowed(JytValue callable, JytValue request, JytValue route, JytValue mw_name, JytValue silence);
JytValue jyt_web_serve_pal_with_invoker(JytValue dispatch_fn, JytValue armed, JytValue capture_peer,
                                        JytValue options, JytWebServeDispatchFn invoker);
JytValue jyt_web_serve_pal_borrowed(JytValue dispatch_fn, JytValue armed, JytValue capture_peer, JytValue options);
JytValue *jyt_llvm_web_raw_string_value(JytValue *raw);
JytValue *jyt_llvm_web_parse_raw_checked_value(JytValue *raw, JytValue *peer);
JytValue *jyt_llvm_web_call_contained_value(JytValue *callable, JytValue *request, JytValue *route, JytValue *mw_name, JytValue *silence);
JytValue *jyt_llvm_web_call_route_value(JytValue *callable, JytValue *request, JytValue *route, JytValue *recover_on);
JytValue *jyt_llvm_web_serve_pal_value(JytValue *dispatch_fn, JytValue *armed, JytValue *capture_peer, JytValue *options);
JytValue jyt_lines_builtin(JytValue source);
JytValue jyt_path_exists_builtin(JytValue path);
JytValue jyt_crypto_sha256_text_builtin(JytValue text);
JytValue jyt_crypto_sha256_file_builtin(JytValue path);
JytValue jyt_crypto_random_bytes_builtin(JytValue count);
JytValue jyt_crypto_scrypt_builtin(JytValue passphrase, JytValue salt);
JytValue jyt_crypto_argon2id_builtin(JytValue passphrase, JytValue salt);
JytValue jyt_crypto_pbkdf2_builtin(JytValue passphrase, JytValue salt);
int jyt_crypto_pbkdf2_sha256_portable(const unsigned char *password, size_t password_len,
                                      const unsigned char *salt, size_t salt_len,
                                      unsigned int iterations, unsigned char *out, size_t out_len);
JytValue jyt_crypto_aes256_gcm_encrypt_builtin(JytValue key, JytValue plaintext, JytValue aad);
JytValue jyt_crypto_aes256_gcm_decrypt_builtin(JytValue key, JytValue nonce, JytValue ciphertext, JytValue tag, JytValue aad);
JytValue jyt_crypto_constant_time_equal_builtin(JytValue left, JytValue right);
int jyt_sha256_file_hex(const char *path, char out[65], char *error, size_t error_len);
JytValue jyt_net_listen_loopback_builtin(void);
JytValue jyt_net_connect_loopback_builtin(JytValue listener);
JytValue jyt_net_connect_host_builtin(JytValue host, JytValue port);
JytValue jyt_net_accept_one_builtin(JytValue listener);
JytValue jyt_net_accept_one_timeout_builtin(JytValue listener, JytValue timeout_ms);
JytValue jyt_net_write_all_builtin(JytValue connection, JytValue text);
JytValue jyt_net_write_all_timeout_builtin(JytValue connection, JytValue text, JytValue timeout_ms);
JytValue jyt_net_write_stream_builtin(JytValue connection, JytValue stream, JytValue timeout_ms);
JytValue jyt_net_read_some_builtin(JytValue connection, JytValue max_bytes);
JytValue jyt_net_read_some_timeout_builtin(JytValue connection, JytValue max_bytes, JytValue timeout_ms);
JytValue jyt_net_read_exact_timeout_builtin(JytValue connection, JytValue byte_count, JytValue timeout_ms);
JytValue jyt_net_close_fd_builtin(JytValue connection);
JytValue jyt_path_is_dir_builtin(JytValue path);
JytValue jyt_path_is_file_builtin(JytValue path);
JytValue jyt_path_metadata_builtin(JytValue path);
JytValue jyt_path_ensure_dir_builtin(JytValue path);
JytValue jyt_path_temp_dir_builtin(JytValue parent, JytValue prefix);
JytValue jyt_native_open_builtin(JytValue path, JytValue descriptor_symbol);
JytValue jyt_native_status_builtin(JytValue handle);
JytValue jyt_native_call_builtin(JytValue handle, JytValue function, JytValue arguments, JytValue allow_blocking);
JytValue jyt_native_close_builtin(JytValue handle);
typedef const void *(*JytNativeJitCompileFn)(
  const char *ir_text,
  size_t ir_len,
  const char *descriptor_symbol,
  char *error_buf,
  size_t error_len
);
void jyt_native_register_jit_compiler(JytNativeJitCompileFn fn);
JytValue jyt_path_move_builtin(JytValue source, JytValue dest);
JytValue jyt_path_make_executable_builtin(JytValue path);
JytValue jyt_path_write_atomic_builtin(JytValue path, JytValue text);
JytValue jyt_path_entries_builtin(JytValue path);
JytValue jyt_read_range_builtin(JytValue path, JytValue offset, JytValue count);
JytValue jyt_read_bytes_range_builtin(JytValue path, JytValue offset, JytValue count);
JytValue jyt_map_readonly_builtin(JytValue path);
JytValue jyt_io_open_mapping_builtin(JytValue path);
JytValue jyt_io_mapping_bytes_builtin(JytValue handle);
JytValue jyt_io_mapping_slice_builtin(JytValue handle, JytValue start, JytValue finish);
JytValue jyt_io_capabilities_builtin(JytValue handle);
JytValue jyt_map_increment_builtin(JytValue map, JytValue key, JytValue delta);
long jyt_cpu_count_builtin(void);
long jyt_memory_total_bytes_builtin(void);
long jyt_memory_available_bytes_builtin(void);
long jyt_memory_rss_bytes_builtin(void);
/* Memory-pressure sample: NOT rss and not user-facing; 0 means 'could not measure' and the contract forbids a silent resident fallback. */
long jyt_memory_kill_pressure_bytes_builtin(void);

/* The limit the killer compares against: cgroup memory.max else physical RAM; 0 means 'could not determine' (never invented); dedicated_out is 1 only for a per-container budget. */
unsigned long long jyt_memory_governing_limit_bytes(int *dedicated_out);

/* Generic scalar/key read helpers for the LLVM backend's boxed lowering; benchmark-specific helpers must not be added here as proof shortcuts. */
long jyt_llvm_json_get_key_i64(JytValue *object, const char *key);
void jyt_llvm_release_value_ptr(JytValue *value);
JytValue *jyt_llvm_box_retain(JytValue *value);
JytValue *jyt_llvm_global_slot_load(void *slot_ptr);
JytValue *jyt_llvm_global_slot_load_lazy(void *slot_ptr, uint8_t *state_ptr, void (*init_fn)(void));
void jyt_llvm_global_slot_store(void *slot_ptr, JytValue *value);
void jyt_llvm_release_string_ptr(char *text);
void jyt_llvm_says_bool(long value);
void jyt_llvm_says_f64(double value);
void jyt_llvm_print_f64(double value);
void jyt_llvm_write_value(JytValue *value);
void jyt_llvm_write_target_value(JytValue *target, JytValue *value);
void jyt_llvm_write_mode_value(JytValue *target, JytValue *value, JytValue *mode);
void jyt_llvm_log_value(JytValue *path, JytValue *value);
long jyt_llvm_value_starts_with_i64(JytValue *text, JytValue *prefix);
long jyt_llvm_text_byte_at_boxed_i64(JytValue *text, JytValue *index);
long jyt_llvm_text_starts_with_at_boxed_i64(JytValue *text, JytValue *prefix, JytValue *index);
JytValue *jyt_llvm_split_boxed_value(JytValue *text, JytValue *separator);
long jyt_llvm_parse_fixed_boxed_i64(JytValue *text, JytValue *scale);
JytValue *jyt_llvm_slice_boxed_value(JytValue *value, JytValue *start, JytValue *count);
long jyt_llvm_value_ends_with_i64(JytValue *text, JytValue *suffix);
JytValue *jyt_llvm_io_file_value(JytValue *path, JytValue *mode);
JytValue *jyt_llvm_io_pipe_value(JytValue *command, JytValue *mode);
JytValue *jyt_llvm_read_value(JytValue *source);
JytValue *jyt_llvm_read_lines_value(JytValue *source);
JytValue *jyt_llvm_command_value(const char *command);
JytValue *jyt_llvm_command_argv_value(JytValue *argv);
JytValue *jyt_llvm_command_argv_timeout_value(JytValue *argv, long timeout_ms);
char *jyt_llvm_env_executable_path_string(void);
char *jyt_llvm_env_cwd_string(void);
char *jyt_llvm_env_get_string(const char *name);
JytValue *jyt_llvm_allocations_value(void);
JytValue *jyt_llvm_allocations_reset_value(void);
JytStr jyt_llvm_type_value_string(JytValue *value);
/* Copies the complete byte range into a fresh owning box (NULL gives empty). */
JytValue *jyt_llvm_string_range_value(const char *value, size_t length);
JytValue *jyt_llvm_int_value(int64_t value);
JytValue *jyt_llvm_bool_value(int64_t value);
JytValue *jyt_llvm_callable_described_value(const char *name, long arity, JytCallableEntry entry, long effects, long kind,
                                            const char *source, const char *source_path, long source_line,
                                            long binding);
JytValue *jyt_llvm_callable_described_decl_value(const char *name, long arity, JytCallableEntry entry, long effects,
                                                 long kind, const char *source, const char *source_path,
                                                 long source_line, long binding, long min_pos, long max_pos);
JytValue *jyt_llvm_callable_invoke(JytValue *callable, JytValue **argv, long argc);
/* Fixed-signature adapters for the existing unary/binary runtime callback APIs. */
/* MIR4210: borrowed callable and argument vector, owned result; errors name the callee as written. */
JytValue *jyt_llvm_callable_call_value(JytValue *callable, const char *callee, JytValue **argv, long argc);
JytValue *jyt_llvm_callable_call_packed_value(JytValue *callable, const char *callee, JytValue *positional_box,
                                              JytValue *named_box);
JytValue *jyt_llvm_actor_definition_value(const char *name, int64_t arity, JytRecordActorStepFn step, int64_t state_count);
JytValue *jyt_llvm_callable_bind_value(JytValue *callable, JytValue *bound_value);

JytValue *jyt_llvm_reflection_function_value(JytValue *callable);
JytValue *jyt_llvm_reflection_arity_value(JytValue *callable);
JytValue *jyt_llvm_reflection_source_value(JytValue *callable);
JytValue *jyt_llvm_reflection_source_location_value(JytValue *callable);
JytValue *jyt_llvm_reflection_function_name_value(JytValue *callable);
void jyt_mir_rt_register_reflection_modules(const char *json, int64_t len);
JytValue *jyt_llvm_reflection_modules_json_value(void);
JytValue *jyt_llvm_eval_available_value(void);
JytValue *jyt_llvm_eval_callable_value(JytValue *source);
JytValue *jyt_llvm_eval_expression_value(JytValue *source);
JytValue *jyt_llvm_eval_into_session_value(JytValue *source);
JytValue *jyt_llvm_range_until_value(long start, long stop);
JytValue jyt_text_code_points(const char *text, size_t length);
JytValue *jyt_llvm_command_env_argv_value(JytValue *env, JytValue *argv);
JytValue *jyt_llvm_process_exec_env_argv_value(JytValue *env, JytValue *argv);
JytValue *jyt_llvm_crypto_sha256_file_value(const char *path);
JytValue *jyt_llvm_crypto_random_bytes_value(long count);
JytValue *jyt_llvm_crypto_scrypt_boxed_value(JytValue *passphrase, JytValue *salt);
JytValue *jyt_llvm_crypto_argon2id_boxed_value(JytValue *passphrase, JytValue *salt);
JytValue *jyt_llvm_crypto_pbkdf2_boxed_value(JytValue *passphrase, JytValue *salt);
char *jyt_llvm_sha256_text_boxed_string(JytValue *text);
JytValue *jyt_llvm_crypto_aes256_gcm_encrypt_value(JytValue *key, JytValue *plaintext, JytValue *aad);
JytValue *jyt_llvm_crypto_aes256_gcm_decrypt_value(JytValue *key, JytValue *nonce, JytValue *ciphertext, JytValue *tag, JytValue *aad);
JytValue *jyt_llvm_crypto_constant_time_equal_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_net_listen_loopback_value(void);
JytValue *jyt_llvm_net_connect_loopback_value(JytValue *listener);
JytValue *jyt_llvm_net_connect_host_value(const char *host, long port);
JytValue *jyt_llvm_net_accept_one_value(JytValue *listener);
JytValue *jyt_llvm_net_accept_one_timeout_value(JytValue *listener, long timeout_ms);
JytValue *jyt_llvm_net_write_all_boxed_value(JytValue *connection, JytValue *text);
JytValue *jyt_llvm_net_write_all_timeout_boxed_value(JytValue *connection, JytValue *text, long timeout_ms);
JytValue *jyt_llvm_net_write_stream_value(JytValue *connection, JytValue *stream, long timeout_ms);
JytValue *jyt_llvm_net_read_some_value(JytValue *connection, long max_bytes);
JytValue *jyt_llvm_net_read_some_timeout_value(JytValue *connection, long max_bytes, long timeout_ms);
JytValue *jyt_llvm_net_read_exact_timeout_value(JytValue *connection, long byte_count, long timeout_ms);
JytValue *jyt_llvm_net_close_fd_value(JytValue *connection);
char *jyt_llvm_value_to_string_cstr(JytValue *value);
JytStr jyt_llvm_to_s_value_string(JytValue *value);
/* Borrows the caller box; returns a fresh owned String box with stored length. */
JytValue *jyt_llvm_to_s_borrowed_value(JytValue *value);
long jyt_llvm_value_to_i64(JytValue *value);
long jyt_llvm_dot_property_i64(JytValue *object, const char *name);
/* Lever-3 unboxed i64 arrays: a self-contained {len,cap,data} buffer that is NOT a JytValue and never reaches a generic shim. The emitter proves a local is homogeneous-i64 and non-escaping before it holds one of these; every other array stays boxed. */
/* `if <boxed>` takes the BOOLEAN conversion below, not the numeric one above; see jyt_rt_bigint.c for why widening the numeric one is not an option. */
int64_t jyt_llvm_truthy_i64(JytValue *value);
int64_t jyt_llvm_checked_bool_i64(JytValue *value);
int64_t jyt_llvm_checked_arg_bool_i64(JytValue *value);
JytStr jyt_llvm_checked_string_value(JytValue *value);
JytStr jyt_llvm_checked_arg_string_value(JytValue *value);
JytValue *jyt_llvm_int_literal_range_value(const char *digits, int64_t length);
void jyt_llvm_actor_name_register(const char *label, JytRecordActorStepFn step, int64_t state_count, int64_t parameter_count);
JytValue *jyt_llvm_actor_spawn_named(JytValue *name);
JytValue *jyt_llvm_actor_supervise_named(JytValue *name, JytValue *maximum);
long jyt_llvm_checked_int_i64(JytValue *value);
long jyt_llvm_checked_arg_int_i64(JytValue *value);
long jyt_llvm_range_bound_i64(JytValue *value);
double jyt_llvm_checked_float_f64(JytValue *value);
double jyt_llvm_checked_arg_float_f64(JytValue *value);
double jyt_llvm_float_pow_f64(double base, double exponent);
int64_t jyt_llvm_numeric_equal(JytValue *left, JytValue *right);
int64_t jyt_llvm_numeric_not_equal(JytValue *left, JytValue *right);
int64_t jyt_llvm_numeric_less(JytValue *left, JytValue *right);
int64_t jyt_llvm_numeric_less_equal(JytValue *left, JytValue *right);
int64_t jyt_llvm_numeric_greater(JytValue *left, JytValue *right);
int64_t jyt_llvm_numeric_greater_equal(JytValue *left, JytValue *right);
JytValue *jyt_llvm_nil_value(void);
JytValue *jyt_llvm_value_clone_ptr(JytValue *value);
JytValue *jyt_llvm_read_async_value(JytValue *source, JytValue *watcher);
long jyt_llvm_value_is_file_i64(JytValue *path);
long jyt_llvm_value_is_dir_i64(JytValue *path);
JytValue *jyt_llvm_path_write_atomic_value(JytValue *path, JytValue *text);
JytValue *jyt_llvm_path_move_value(JytValue *source, JytValue *destination);
JytValue *jyt_llvm_path_entries_value(JytValue *path);
JytValue *jyt_llvm_path_metadata_value(const char *path);
JytValue *jyt_llvm_path_ensure_dir_value(const char *path);
JytValue *jyt_llvm_add_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_add_value_take_left(JytValue *left, JytValue *right);
JytValue *jyt_llvm_mul_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_sub_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_div_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_mod_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_mod_value_take_left(JytValue *left, JytValue *right);
JytValue *jyt_llvm_pow_value(JytValue *left, JytValue *right);
/* These adapters borrow operands and return one owned heap box. */
JytValue *jyt_llvm_float_value(double value);
JytValue *jyt_llvm_neg_value(JytValue *value);
int64_t jyt_llvm_value_equal_i64(JytValue *left, JytValue *right);
int64_t jyt_llvm_value_not_equal_i64(JytValue *left, JytValue *right);
int64_t jyt_llvm_value_is_nil_i64(JytValue *value);
int64_t jyt_llvm_value_is_not_nil_i64(JytValue *value);
int64_t jyt_llvm_value_less_i64(JytValue *left, JytValue *right);
int64_t jyt_llvm_value_less_equal_i64(JytValue *left, JytValue *right);
int64_t jyt_llvm_value_greater_i64(JytValue *left, JytValue *right);
int64_t jyt_llvm_value_greater_equal_i64(JytValue *left, JytValue *right);
JytValue *jyt_llvm_bitwise_and_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_bitwise_or_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_bitwise_xor_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_shift_left_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_shift_right_value(JytValue *left, JytValue *right);
long jyt_llvm_value_to_i_boxed_base64(JytValue *value, JytValue *base);
long jyt_llvm_value_to_i_base64(JytValue *value, long base);
JytValue *jyt_llvm_int_cast_borrowed_value(JytValue *value);
JytValue *jyt_llvm_int_cast_base_borrowed_value(JytValue *value, JytValue *base);
int64_t jyt_llvm_str_to_i64(const JytStr *text);
int64_t jyt_llvm_str_to_i_base_i64(const JytStr *text, int64_t base);
JytValue *jyt_llvm_str_to_mi(const JytStr *text);
JytValue *jyt_llvm_str_to_i_base_mi(const JytStr *text, int64_t base);
JytValue *jyt_llvm_int_cast_mi(JytValue *value);
JytValue *jyt_llvm_int_cast_base_i64_mi(JytValue *value, int64_t base);
JytValue *jyt_llvm_int_cast_base_mi(JytValue *value, JytValue *base);
JytValue *jyt_llvm_bool_borrowed_value(JytValue *value);
long jyt_llvm_bool_cast_i64(JytValue *value);
double jyt_llvm_to_f_f64(JytValue *value);
double jyt_llvm_str_to_f_f64(const JytStr *text);
/* T1: `<boxed> == '<literal>'` compares type-tagged against a borrowed stack JYT_STRING, so a boxed nil/boolean/integer is rejected on its TAG, not stringified. */
long jyt_llvm_value_find_i64(JytValue *text, JytValue *needle);
/* D1 twin of jyt_llvm_value_eq_int_i64: the boxed side is always argument one, so a raw operand on the left mirrors the predicate rather than negating the result. */
JytValue *jyt_llvm_bytes_value(JytValue *value);
JytValue *jyt_llvm_bytes_encoding_value(JytValue *value, JytValue *encoding);
JytValue *jyt_llvm_bytes_from_hex_static(const char *hex);
JytValue *jyt_llvm_slice_value(JytValue *value, long start, long count);
JytValue *jyt_llvm_text_boxed_value(JytValue *value);
JytValue *jyt_llvm_text_encoding_boxed_value(JytValue *value, JytValue *encoding);
long jyt_llvm_byte_at_value_i64(JytValue *value, long index);
long jyt_llvm_byte_at_mi_i64(JytValue *value, JytValue *index);
long jyt_llvm_bytes_slice_equals_i64(JytValue *bytes, long offset, JytValue *other);
long jyt_llvm_bytes_find_byte_i64(JytValue *bytes, long byte_val, long start);
long jyt_llvm_bytes_hash_slice_i64(JytValue *bytes, long start, long length);
long jyt_llvm_bytes_equals_slice_i64(JytValue *a, long a_off, JytValue *b, long b_off, long length);
long jyt_llvm_binary_read_u16_le_i64(JytValue *bytes, long offset);
long jyt_llvm_binary_read_u16_be_i64(JytValue *bytes, long offset);
long jyt_llvm_binary_read_u32_le_i64(JytValue *bytes, long offset);
long jyt_llvm_binary_read_u32_be_i64(JytValue *bytes, long offset);
long jyt_llvm_binary_read_i64_le_i64(JytValue *bytes, long offset);
long jyt_llvm_binary_read_i64_be_i64(JytValue *bytes, long offset);
long jyt_llvm_bits_ctz64_i64(long x);
long jyt_llvm_bits_clz64_i64(long x);
long jyt_llvm_bits_popcount64_i64(long x);
long jyt_llvm_bits_bswap64_i64(long x);
long jyt_llvm_bytes_parse_int_slice_i64(JytValue *bytes, long offset, long length);
long jyt_llvm_bytes_parse_fixed_slice_i64(JytValue *bytes, long offset, long length, long scale);
JytValue *jyt_llvm_bytes_each_line_value(JytValue *bytes, JytValue *fn);
JytValue *jyt_llvm_actors_value(void);
JytValue *jyt_llvm_scheduler_info_value(void);
long jyt_llvm_actor_pid_i64(JytValue *actor);
JytValue *jyt_llvm_actor_spawn_record_values(const char *name, JytRecordActorStepFn step, int64_t state_count, int64_t count, JytValue **args);
JytValue *jyt_llvm_actor_spawn_definition_values(JytValue *definition, int64_t count, JytValue **args);
JytValue *jyt_llvm_actor_slot_value(int64_t index);
JytValue *jyt_llvm_actor_slot_take(int64_t index);
JytValue *jyt_llvm_checked_actor_value(JytValue *value);
JytValue *jyt_llvm_checked_callable_value(JytValue *value);
JytValue *jyt_llvm_checked_nil_value(JytValue *value);
void jyt_llvm_actor_slot_store(int64_t index, JytValue *value);
JytValue *jyt_llvm_actor_supervise_record(const char *name, JytRecordActorStepFn step, int64_t state_count, int64_t count, JytValue **args, JytValue *maximum);
JytValue *jyt_llvm_actor_supervise_definition_values(JytValue *definition, int64_t count, JytValue **args, JytValue *maximum);
void jyt_llvm_actor_await(JytValue *handles, JytValue *timeout_ms, JytValue *tag);
long jyt_llvm_now_ns_i64(void);
long jyt_llvm_unix_ms_i64(void);
long jyt_llvm_actor_value_is_stop(JytValue *value);
long jyt_llvm_actor_value_is_init(JytValue *value);
void jyt_llvm_actor_send_value_ptr(JytValue *actor, JytValue *message);
void jyt_llvm_actor_send_take_value_ptr(JytValue *actor, JytValue *message);
void jyt_llvm_actor_await_take(JytValue *handles, JytValue *timeout_ms, JytValue *tag);
void jyt_llvm_actor_stop_value_ptr(JytValue *actor);
void jyt_llvm_actor_join_value_ptr(JytValue *actor);
JytValue *jyt_llvm_actor_link_value(JytValue *left, JytValue *right);
JytValue *jyt_llvm_actor_monitor_value_ptr(JytValue *actor);
JytValue *jyt_llvm_actor_monitor_to_value(JytValue *watcher, JytValue *target);
JytValue *jyt_llvm_actor_monitor_info_value(JytValue *monitor_id);
JytValue *jyt_llvm_actor_info_value(JytValue *actor);
void jyt_llvm_sleep_value(JytValue *value);
long jyt_llvm_parse_int_value_i64(JytValue *value);
long jyt_llvm_parse_fixed_value_i64(JytValue *value, long scale);
JytValue *jyt_llvm_range_closed_value(JytValue *start, JytValue *stop);
JytValue *jyt_llvm_range_closed_i64_value(long start, long stop);
JytValue *jyt_llvm_range_half_open_value(JytValue *start, JytValue *stop);
JytValue *jyt_llvm_for_begin_value(JytValue *iterable);
int64_t jyt_llvm_for_advance_i64(JytValue *state);
JytValue *jyt_llvm_for_current_value(JytValue *state);
JytValue *jyt_llvm_json_array_literal_seed_value(long capacity);
JytValue *jyt_llvm_json_object_literal_seed_value(long capacity);
JytValue *jyt_llvm_json_spread_value_owned_take(JytValue *collection, JytValue *source);
JytValue *jyt_llvm_json_get_key_value(JytValue *object, const char *key);
JytValue *jyt_llvm_json_get_value(JytValue *collection, JytValue *key);
JytValue *jyt_llvm_json_get_index_value(JytValue *collection, long index);
JytValue *jyt_llvm_json_get_index_borrowed_value(JytValue *collection, long index);
void jyt_llvm_fail_float_not_finite(void);
void jyt_llvm_fail_float_zero_divisor(void);
JytValue *jyt_llvm_fail_arithmetic_value(JytValue *message);
void jyt_llvm_safepoint_check(uint32_t site);
void jyt_mir_rt_loop_safepoint(uint32_t site);
JytValue *jyt_llvm_index_read_value(JytValue *collection, JytValue *key);
JytValue *jyt_llvm_index_read_index_value(JytValue *collection, long index);
JytValue *jyt_llvm_index_read_int_value(JytValue *collection, long index);
long jyt_llvm_container_length_i64(JytValue *collection);
JytValue *jyt_llvm_index_read_index_borrowed_value(JytValue *collection, long index);
long jyt_llvm_json_len_i64(JytValue *collection);
long jyt_llvm_json_has_value_i64(JytValue *collection, JytValue *key);
JytValue *jyt_llvm_json_keys_value(JytValue *collection);
JytValue *jyt_llvm_json_values_value(JytValue *collection);
JytValue *jyt_llvm_json_entries_value(JytValue *collection);
JytValue *jyt_llvm_json_dot_property_value(JytValue *collection, const char *name);
JytValue *jyt_llvm_json_plain_property_borrowed_value(JytValue *collection, const char *name);
/* Per-call-site shape_id inline-cache field accessors and static-key stores. */
JytValue *jyt_llvm_field_borrow_ic(const JytValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic);
JytValue *jyt_llvm_field_borrow_ic_into(const JytValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, JytValue *tmp);
JytValue *jyt_llvm_field_borrow_flat_ic_into(const JytValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic, JytValue *tmp);
JytValue *jyt_llvm_field_get_ic(const JytValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic);
long jyt_llvm_field_dot_i64_ic(const JytValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic);
/* L-PRF-15 Option A: Escaping Unboxed Flat Fixed-Slot Record descriptors & runtime ABI. */
typedef enum JytFlatSlotKind {
  JYT_FLAT_SLOT_I64   = 1,
  JYT_FLAT_SLOT_F64   = 2,
  JYT_FLAT_SLOT_BOOL  = 3,
  JYT_FLAT_SLOT_NIL   = 4,
  JYT_FLAT_SLOT_VALUE = 5
} JytFlatSlotKind;

typedef struct JytFlatRecordDesc {
  uint32_t count;
  uint32_t total_bytes;
  uint32_t shape_id;
  uint32_t layout_id;
  uint32_t flags;
  uint32_t reserved;
  const char *const *keys;
  const uint8_t *slot_kinds;
  const uint16_t *offsets;
} JytFlatRecordDesc;

_Static_assert(offsetof(JytFlatRecordDesc, layout_id) == 12, "JytFlatRecordDesc layout_id at offset 12");
_Static_assert(sizeof(JytFlatRecordDesc) == 48, "JytFlatRecordDesc must stay 48 bytes");

JytValue *jyt_llvm_flat_record_new_box(JytFlatRecordDesc *desc, JytJsonObject **out_obj);
JytValue *jyt_llvm_flat_record_new_box_reg(void *arena_ptr, JytFlatRecordDesc *desc, JytJsonObject **out_obj);
unsigned char *jyt_llvm_array_push_flat_record_begin(JytValue *collection, JytFlatRecordDesc *desc, JytJsonObject **out_fallback_obj, int64_t take_receiver);
JytValue *jyt_llvm_array_push_flat_record_finish(JytValue *collection, JytJsonObject *fallback_obj, int64_t take_receiver);
JytValue *jyt_llvm_array_borrow_record_field_ic_into(JytValue *collection, int64_t index, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *ric, JytValue *tmp, int64_t check_bounds);
int64_t jyt_llvm_array_get_record_field_i64_ic(JytValue *collection, int64_t index, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds);
JytValue *jyt_llvm_array_get_record_field_val_ic(JytValue *collection, int64_t index, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *ric, int64_t check_bounds);
int64_t jyt_llvm_json_try_encode_record_array_str(JytValue *root, int64_t canonical, JytStr *out, int64_t consume_root);
void jyt_llvm_flat_slot_store_value(JytValue *dst_slot, JytValue *val_box, int64_t take);
void jyt_llvm_flat_slot_store_str16(JytValue *dst_slot, const JytStr *str_val, int64_t take);
void jyt_llvm_value_release_inline(JytValue *v);
JytValue *jyt_llvm_value_clone_box(const JytValue *v);
int64_t jyt_llvm_field_dot_i64_flat_ic(const JytValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic);
double jyt_llvm_field_dot_f64_flat_ic(const JytValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic);
int64_t jyt_llvm_field_dot_bool_flat_ic(const JytValue *object, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic);
JytValue *jyt_llvm_field_get_flat_ic(const JytValue *collection, const char *key, size_t key_len, _Atomic uint64_t *ic, _Atomic uint64_t *fic);
JytValue *jyt_llvm_json_put_key_i64_owned_ic(JytValue *object, const char *key, size_t key_len, long value, _Atomic uint64_t *ic);
JytValue *jyt_llvm_json_put_key_f64_owned_ic(JytValue *object, const char *key, size_t key_len, double value, _Atomic uint64_t *ic);
JytValue *jyt_llvm_json_put_key_bool_owned_ic(JytValue *object, const char *key, size_t key_len, int64_t value, _Atomic uint64_t *ic);
JytValue *jyt_llvm_json_put_key_str_owned_ic(JytValue *object, const char *key, size_t key_len, const JytStr *value, _Atomic uint64_t *ic);
JytValue *jyt_llvm_json_put_key_value_owned_ic(JytValue *object, const char *key, size_t key_len, JytValue *value, _Atomic uint64_t *ic);
JytValue *jyt_llvm_json_put_key_value_owned_take_ic(JytValue *object, const char *key, size_t key_len, JytValue *value, _Atomic uint64_t *ic);
/* wtakeput MOVES the collection out of the caller's box (leaving nil) and the value out of its carrier, returning a FRESH box; legal only for a self-store with a FRESH value box. */
/* Borrows all input boxes and returns a fresh owned result box. */
JytValue *jyt_llvm_json_put_value(JytValue *collection, JytValue *key, JytValue *value);
/* S3 in-place indexed store returns THE SAME box: store it back and SKIP the slot release (releasing is a use-after-free); legal only when sole ownership was proven. */
JytValue *jyt_llvm_json_push_i64(JytValue *collection, long value);
JytValue *jyt_llvm_json_push_value(JytValue *collection, JytValue *value);
JytValue *jyt_llvm_json_put_key_i64_owned(JytValue *object, const char *key, long value);
JytValue *jyt_llvm_json_put_key_f64_owned(JytValue *object, const char *key, double value);
JytValue *jyt_llvm_json_put_key_bool_owned(JytValue *object, const char *key, int64_t value);
JytValue *jyt_llvm_json_put_key_str_owned(JytValue *object, const char *key, const JytStr *value);
JytValue *jyt_llvm_json_put_key_value_owned(JytValue *object, const char *key, JytValue *value);
JytValue *jyt_llvm_json_put_key_value_owned_take(JytValue *object, const char *key, JytValue *value);
JytValue *jyt_llvm_json_push_i64_owned(JytValue *collection, long value);
JytValue *jyt_llvm_json_push_value_owned(JytValue *collection, JytValue *value);
/* Persistent transfer: caller shadow protects the incoming box through failure. */
JytValue *jyt_llvm_json_push_value_take_receiver(JytValue *collection, JytValue *value);
JytValue *jyt_llvm_json_put_value_take_receiver(JytValue *collection, JytValue *key, JytValue *value);
JytValue *jyt_llvm_json_reuse_open_take(JytValue *record, long count);
JytValue *jyt_llvm_json_array_reuse_open_take(JytValue *array_box);
/* Direct unboxed homogeneous JytJsonArray MIR/LLVM entrypoints ([000.92]). */
int64_t jyt_llvm_array_get_i64(JytValue *collection, int64_t index);
double jyt_llvm_array_get_f64(JytValue *collection, int64_t index);
int64_t jyt_llvm_array_get_bool(JytValue *collection, int64_t index);
JytValue *jyt_llvm_array_set_i64(JytValue *collection, int64_t index, int64_t value);
JytValue *jyt_llvm_array_set_i64_take_receiver(JytValue *collection, int64_t index, int64_t value);
JytValue *jyt_llvm_array_set_f64(JytValue *collection, int64_t index, double value);
JytValue *jyt_llvm_array_set_f64_take_receiver(JytValue *collection, int64_t index, double value);
JytValue *jyt_llvm_array_set_bool(JytValue *collection, int64_t index, int64_t value);
JytValue *jyt_llvm_array_set_bool_take_receiver(JytValue *collection, int64_t index, int64_t value);
JytValue *jyt_llvm_array_push_i64(JytValue *collection, int64_t value);
JytValue *jyt_llvm_array_push_i64_owned(JytValue *collection, int64_t value);
JytValue *jyt_llvm_array_push_i64_take_receiver(JytValue *collection, int64_t value);
JytValue *jyt_llvm_array_push_f64(JytValue *collection, double value);
JytValue *jyt_llvm_array_push_f64_owned(JytValue *collection, double value);
JytValue *jyt_llvm_array_push_f64_take_receiver(JytValue *collection, double value);
JytValue *jyt_llvm_array_push_bool(JytValue *collection, int64_t value);
JytValue *jyt_llvm_array_push_bool_owned(JytValue *collection, int64_t value);
JytValue *jyt_llvm_array_push_bool_take_receiver(JytValue *collection, int64_t value);
int64_t jyt_llvm_array_get_mi_idx_i64(JytValue *collection, JytValue *index);
JytValue *jyt_llvm_array_get_mi(JytValue *collection, int64_t index);
JytValue *jyt_llvm_array_get_mi_mi(JytValue *collection, JytValue *index);
JytValue *jyt_llvm_array_set_mi(JytValue *collection, int64_t index, JytValue *value);
JytValue *jyt_llvm_array_set_mi_take_receiver(JytValue *collection, int64_t index, JytValue *value);
JytValue *jyt_llvm_array_set_mi_mi(JytValue *collection, JytValue *index, JytValue *value);
JytValue *jyt_llvm_array_set_mi_mi_take_receiver(JytValue *collection, JytValue *index, JytValue *value);
JytValue *jyt_llvm_array_push_mi(JytValue *collection, JytValue *value);
JytValue *jyt_llvm_array_push_mi_owned(JytValue *collection, JytValue *value);
JytValue *jyt_llvm_array_push_mi_take_receiver(JytValue *collection, JytValue *value);
JytValue *jyt_llvm_map_update_value(JytValue *map, JytValue *key, JytValue *default_value, JytValue *updater);
JytValue *jyt_llvm_map_update_value_take_receiver(JytValue *map, JytValue *key, JytValue *default_value, JytValue *updater);
JytValue *jyt_llvm_map_increment_value(JytValue *map, JytValue *key, JytValue *delta);
JytValue *jyt_llvm_map_increment_value_take_receiver(JytValue *map, JytValue *key, JytValue *delta);
JytValue *jyt_llvm_map_increment_i64_value(JytValue *map, JytValue *key, long delta);
JytValue *jyt_llvm_map_increment_i64_value_take_receiver(JytValue *map, JytValue *key, long delta);
/* M2.3: Direct compile-time size-class small allocators (classes 0..5 = 32..112 bytes). */
void *jyt_small_alloc_class_0(void);
void *jyt_small_alloc_class_1(void);
void *jyt_small_alloc_class_2(void);
void *jyt_small_alloc_class_3(void);
void *jyt_small_alloc_class_4(void);
void *jyt_small_alloc_class_5(void);
void jyt_small_free_block(void *block, size_t bytes);
JytValue *jyt_llvm_small_box_init_i64(void *raw, int64_t value);
JytValue *jyt_llvm_small_box_init_f64(void *raw, double value);
JytValue *jyt_llvm_small_box_init_bool(void *raw, int64_t value);
JytValue *jyt_llvm_small_array_seed_init(void *raw, long capacity);
JytValue *jyt_llvm_small_object_seed_init(void *raw, long capacity);
JytValue *jyt_llvm_small_record_seed_init(void *raw, const char *const *keys, long count);
/* M2.2: Single-probe SwissTable map upsert & 1BRC IC/split_once helpers. */
JytValue *jyt_map_upsert_add_str_val_take_receiver(JytValue *map, const JytStr *key, JytValue *init_val, JytValue *delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_str_val(JytValue *map, const JytStr *key, JytValue *init_val, JytValue *delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_val_take_receiver(JytValue *map, JytValue *key, JytValue *init_val, JytValue *delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_val(JytValue *map, JytValue *key, JytValue *init_val, JytValue *delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_i64_str_take_receiver(JytValue *map, const JytStr *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_i64_str(JytValue *map, const JytStr *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_i64_val_take_receiver(JytValue *map, JytValue *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_i64_val(JytValue *map, JytValue *key, int64_t init_val, int64_t delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_f64_str_take_receiver(JytValue *map, const JytStr *key, double init_val, double delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_f64_str(JytValue *map, const JytStr *key, double init_val, double delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_f64_val_take_receiver(JytValue *map, JytValue *key, double init_val, double delta_val, int64_t add_on_insert);
JytValue *jyt_map_upsert_add_f64_val(JytValue *map, JytValue *key, double init_val, double delta_val, int64_t add_on_insert);
long jyt_llvm_parse_fixed_str_boxed_i64(const JytStr *text, JytValue *scale);
/* Track C2: persistent owned-JytString self-append accumulator (Phase 2). */
JytValue *jyt_llvm_json_delete_value(JytValue *collection, JytValue *key);
void jyt_llvm_says_value(JytValue *value);
void jyt_llvm_print_value(JytValue *value);
void jyt_llvm_warn_value(JytValue *value);
JytValue jyt_cost_table_value(void);
void jyt_runtime_require_waitable_children(void);
/* Env: an empty variable differs from an absent one (L-LAN-09). */
JytValue jyt_env_has_builtin(JytValue name_value);
JytValue jyt_process_exit_builtin(JytValue status_value);
JytValue jyt_env_fetch_builtin(JytValue name_value);
int jyt_crypto_argon2id_raw(const unsigned char *password, size_t password_length, const unsigned char *salt, size_t salt_length,
                            const unsigned char *secret, size_t secret_length, const unsigned char *ad, size_t ad_length,
                            uint32_t t, uint32_t m, uint32_t p, unsigned char *out, size_t out_length);
/* Package 16 surface: evaluator cores and native shims (each shim borrows its boxes, returns an owned box). */
JytValue jyt_read_bytes_builtin(JytValue path);
JytValue jyt_read_text_builtin(JytValue path);
JytValue *jyt_llvm_secret_new_value(JytValue *value);
JytValue *jyt_llvm_secret_reveal_value(JytValue *value);
long jyt_llvm_secret_equal_i64(JytValue *left, JytValue *right);
JytValue *jyt_llvm_env_fetch_value(JytValue *name);
JytStr jyt_llvm_env_fetch_str(const JytStr *name);
JytStr jyt_llvm_env_fetch_boxed_str(JytValue *name);
JytValue *jyt_llvm_env_has_value(JytValue *name);
long jyt_llvm_env_has_str_i64(const JytStr *name);
long jyt_llvm_env_has_boxed_i64(JytValue *name);
JytValue *jyt_llvm_process_exit_value(JytValue *status);
JytValue *jyt_llvm_text_parse_int_value(JytValue *text);
JytValue *jyt_llvm_text_parse_float_value(JytValue *text);
JytValue *jyt_llvm_read_bytes_value(JytValue *path);
JytValue *jyt_llvm_read_text_value(JytValue *path);
JytStr jyt_llvm_read_text_str(JytValue *path);
JytValue jyt_env_pid_builtin(void);
JytValue jyt_path_mkdir_mode_builtin(JytValue path, JytValue mode);
JytValue jyt_path_chmod_builtin(JytValue path, JytValue mode);
JytValue jyt_path_symlink_builtin(JytValue target, JytValue path);
JytValue jyt_path_unlink_builtin(JytValue path);
JytValue jyt_path_realpath_builtin(JytValue path);
JytValue *jyt_llvm_env_pid_value(void);
int64_t jyt_llvm_env_pid_i64(void);
JytValue *jyt_llvm_path_mkdir_mode_value(JytValue *path, JytValue *mode);
JytValue *jyt_llvm_path_chmod_value(JytValue *path, JytValue *mode);
JytValue *jyt_llvm_path_symlink_value(JytValue *target, JytValue *path);
JytValue *jyt_llvm_path_unlink_value(JytValue *path);
JytValue *jyt_llvm_path_realpath_value(JytValue *path);
JytValue jyt_command_builtin(JytValue command);
JytValue jyt_command_argv_builtin(JytValue argv_value);
JytValue jyt_command_argv_timeout_builtin(JytValue argv_value, JytValue timeout_ms_value);
JytValue jyt_command_env_argv_builtin(JytValue env_value, JytValue argv_value);
JytValue jyt_process_exec_env_argv_builtin(JytValue env_value, JytValue argv_value);
JytValue jyt_env_executable_path_builtin(void);
JytValue jyt_env_cwd_builtin(void);
JytValue jyt_env_os_builtin(void);
JytValue jyt_env_arch_builtin(void);
JytValue jyt_split_builtin(JytValue text, JytValue separator);
JytValue jyt_parse_int_builtin(JytValue text);
JytValue jyt_to_i_builtin(JytValue value);
/* The one nil-returning parse (docket C2): an Int or a finite Float for number text, nil for anything else. */
JytValue jyt_int_parse_builtin(JytValue text);
JytValue jyt_float_parse_builtin(JytValue text);
/* On 1, writes an owned logical JytValue to caller's nonnull ordinary fresh/empty out slot
 * (no live payload, not an existing heap box); caller releases it. On 0, out is unchanged. */
int jyt_bigint_parse_radix(const char *text, size_t length, int base, JytValue *out);
int jyt_float_parse_text(const char *text, size_t length, double *out);
JytValue jyt_int_from_double_trunc(double value);
JytValue jyt_to_i_base_builtin(JytValue value, JytValue base);
JytValue jyt_to_s_builtin(JytValue value);
JytValue jyt_to_f_builtin(JytValue value);
JytValue *jyt_llvm_to_f_borrowed_value(JytValue *value);
JytValue jyt_parse_fixed_builtin(JytValue text, JytValue scale);
JytValue jyt_div_builtin(JytValue left, JytValue right);
JytValue jyt_format_fixed_builtin(JytValue value, JytValue scale);
JytValue *jyt_llvm_format_fixed_value(JytValue *value, JytValue *scale);
JytValue jyt_type(JytValue value);
JytValue jyt_bytes_builtin(JytValue value);
JytValue jyt_bytes_builtin2(JytValue value, JytValue encoding);
JytValue jyt_text_builtin(JytValue value);
JytValue jyt_text_builtin2(JytValue value, JytValue encoding);
JytValue jyt_slice_builtin(JytValue value, JytValue start, JytValue count);

JytValue jyt_actor_registry_json(void);
JytValue jyt_process_tree_value(void);
JytValue jyt_actor_info_value(JytValue actor);
JytValue jyt_actor_pid_value(JytValue actor);
JytValue jyt_actor_by_pid_value(JytValue pid_value);
JytValue jyt_actor_call_value(JytValue target, JytValue body, JytValue timeout);
JytValue jyt_actor_reply_value(JytValue reply_id, JytValue value);
JytValue *jyt_llvm_actor_call_value(JytValue *target, JytValue *body, JytValue *timeout);
JytValue *jyt_llvm_actor_reply_value(JytValue *reply_id, JytValue *value);
JytValue *jyt_llvm_actor_by_pid_value_i64(long pid);
long jyt_llvm_actor_send_pid_i64(long pid, JytValue *message);
long jyt_llvm_actor_send_pid_take_i64(long pid, JytValue *message);
JytValue jyt_actor_link_values(JytValue left, JytValue right);
JytValue jyt_actor_monitor_value(JytValue actor);
JytValue jyt_actor_monitor_to_values(JytValue watcher, JytValue target);
JytValue jyt_actor_monitor_info_value(JytValue monitor_id);

/* C8: the most messages this actor may have queued; past it the actor ends with reason `budget: mailbox_ceiling`.
 * Borrows `actor`. A ceiling below 1 restores the default. */
void jyt_actor_set_mailbox_ceiling(JytValue actor, long ceiling);
/* `spawn A(args, mailbox_ceiling: n)` on the LLVM route: `n` must be an Int of at least 1. Borrows both. */
void jyt_llvm_actor_set_mailbox_ceiling(JytValue *actor, JytValue *ceiling);
/* The isolating copy a value takes when it is handed to another actor (spawn arguments, supervised child arguments). */
JytValue jyt_scheduler_info_value(void);
JytValue jyt_workers_enqueue_builtin(JytValue pool, JytValue message);
JytValue jyt_workers_status_builtin(JytValue pool);
JytValue jyt_workers_stop_builtin(JytValue pool);
typedef JytValue (*JytJobsPalStepFn)(JytValue step_fn, JytValue *op, JytValue *state, JytValue *arg);
int jyt_jobs_pal_is_registered(void);
JytValue jyt_jobs_pal_register_with_invoker(JytValue step_fn, JytJobsPalStepFn invoker);
JytValue jyt_jobs_pal_lookup_borrowed(JytValue name_value);
JytValue jyt_jobs_pal_wait_result_borrowed(JytValue descriptor, JytValue receipt, JytValue timeout_ms);
JytValue jyt_jobs_pal_cancel_borrowed(JytValue descriptor, JytValue receipt);
JytValue jyt_jobs_pal_dead_letters_borrowed(JytValue descriptor);
JytValue jyt_jobs_pal_test_clock_borrowed(JytValue action, JytValue milliseconds);
JytValue jyt_jobs_named_enqueue_builtin(JytValue job, JytValue payload);
JytValue jyt_jobs_named_result_builtin(JytValue job, JytValue receipt, JytValue timeout_ms);
JytValue jyt_jobs_named_status_builtin(JytValue job);
JytValue jyt_jobs_named_stop_builtin(JytValue job);
JytValue jyt_jobs_test_clock_set_builtin(JytValue milliseconds);
JytValue jyt_jobs_test_clock_advance_builtin(JytValue milliseconds);
JytValue *jyt_llvm_workers_create_fixed64(const char *name, JytLlvmWorkerFn fn, int64_t count, int64_t capacity);
JytValue *jyt_llvm_workers_create_scaled64(const char *name, JytLlvmWorkerFn fn, int64_t count, int64_t capacity,
                                           int64_t scale_interval_ms, int64_t scale_down_idle_ms);
JytValue *jyt_llvm_workers_create_v3(const char *name, JytLlvmWorkerFn fn, int64_t count, int64_t capacity,
                                     int64_t scale_interval_ms, int64_t scale_down_idle_ms,
                                     int64_t min_workers, int64_t max_workers, int64_t latency_target_ns);
JytValue *jyt_llvm_workers_enqueue_value(JytValue *pool, JytValue *message);
JytValue *jyt_llvm_workers_status_value(JytValue *pool);
JytValue *jyt_llvm_workers_stop_value(JytValue *pool);
JytValue *jyt_llvm_workers_map_parallel_value(JytValue *items, JytValue *fn_ref, long concurrency);
JytValue *jyt_llvm_http_batch_raw_value(JytValue *specs, long concurrency);
JytValue *jyt_llvm_http_pool_take_value(JytValue *key_val);
int64_t jyt_llvm_http_pool_put_value(JytValue *key_val, JytValue *conn_val, int64_t is_tls);
JytValue *jyt_llvm_text_ascii_lower_value(JytValue *val);
JytValue *jyt_llvm_text_ascii_upper_value(JytValue *val);
JytValue *jyt_llvm_jobs_define_worker_value(const char *name, const char *worker_name, JytLlvmWorkerFn fn, long count,
                                            long min_workers, long max_workers, long latency_target_ns, long capacity,
                                            long retries, long result_capacity, long dead_letter_capacity,
                                            long backoff_ms, long max_backoff_ms, long idempotency_capacity,
                                            JytValue *journal_path_value, long journal_compact_after,
                                            const char *partition_name, JytLlvmWorkerFn partition_fn,
                                            long partition_count, long attempt_timeout_ns);
/* Private structured constructor adapters; source authority stays numeric. */
JytValue *jyt_llvm_jobs_define_boxed_name(JytValue *name_value, const char *worker_name, JytLlvmWorkerFn fn, int64_t count,
                                            int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                            int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                            int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                            JytValue *journal_path_value, int64_t journal_compact_after,
                                            const char *partition_name, JytLlvmWorkerFn partition_fn,
                                            int64_t partition_count, int64_t attempt_timeout_ns);
JytValue *jyt_llvm_jobs_ensure_boxed_name(JytValue *name_value, const char *worker_name, JytLlvmWorkerFn fn, int64_t count,
                                            int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                            int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                            int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                            JytValue *journal_path_value, int64_t journal_compact_after,
                                            const char *partition_name, JytLlvmWorkerFn partition_fn,
                                            int64_t partition_count, int64_t attempt_timeout_ns);
JytValue *jyt_llvm_jobs_define_boxed_name_v2(JytValue *name_value, const char *worker_name, JytLlvmWorkerFn fn, int64_t count,
                                             int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                             int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                             int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                             JytValue *journal_path_value, int64_t journal_compact_after,
                                             const char *partition_name, JytLlvmWorkerFn partition_fn,
                                             int64_t partition_count, int64_t attempt_timeout_ns,
                                             int64_t scale_interval_ms, int64_t scale_down_idle_ms);
JytValue *jyt_llvm_jobs_ensure_boxed_name_v2(JytValue *name_value, const char *worker_name, JytLlvmWorkerFn fn, int64_t count,
                                             int64_t min_workers, int64_t max_workers, int64_t latency_target_ns, int64_t capacity,
                                             int64_t retries, int64_t result_capacity, int64_t dead_letter_capacity,
                                             int64_t backoff_ms, int64_t max_backoff_ms, int64_t idempotency_capacity,
                                             JytValue *journal_path_value, int64_t journal_compact_after,
                                             const char *partition_name, JytLlvmWorkerFn partition_fn,
                                             int64_t partition_count, int64_t attempt_timeout_ns,
                                             int64_t scale_interval_ms, int64_t scale_down_idle_ms);
JytValue *jyt_llvm_worker_name_check(JytValue *value);
int64_t jyt_llvm_worker_integer_option(JytValue *value, int64_t minimum, const char *constructor, const char *option);
long jyt_pool_option_check(const char *constructor, const char *option, long value, long minimum);
JytValue *jyt_llvm_jobs_pal_register_value(JytValue *step_fn);
JytValue *jyt_llvm_jobs_pal_lookup_value(JytValue *name);
JytValue *jyt_llvm_jobs_pal_wait_result_value(JytValue *job, JytValue *receipt, JytValue *timeout_ms);
JytValue *jyt_llvm_jobs_pal_cancel_value(JytValue *job, JytValue *receipt);
JytValue *jyt_llvm_jobs_pal_dead_letters_value(JytValue *job);
JytValue *jyt_llvm_jobs_pal_test_clock_value(JytValue *action, JytValue *milliseconds);
void jyt_actor_send_value(JytValue actor, JytValue message);
void jyt_actor_send_move_value(JytValue actor, JytValue message);
void jyt_actor_stop_value(JytValue actor);
void jyt_actor_join_value(JytValue actor);
void jyt_actor_exit_self(JytActor *self);
const char *jyt_actor_name(JytActor *actor);
int jyt_actor_done_value(JytValue actor);

JytValue *jyt_llvm_argv_value(void);
JytValue *jyt_llvm_stdin_value(void);
JytValue *jyt_llvm_stdout_value(void);
JytValue *jyt_llvm_stderr_value(void);
const char *jyt_host_string_view(JytValue *value, size_t *length);

JytValue *jyt_mir_rt_check_bytes(JytValue *val);
JytValue *jyt_mir_rt_check_array(JytValue *val);
JytValue *jyt_mir_rt_check_object(JytValue *val);
JytValue *jyt_mir_rt_check_range(JytValue *val);
double jyt_mir_rt_check_f64_finite(double val);
double jyt_mir_rt_check_f64_div(double d);
int64_t jyt_mir_rt_mod_i64(int64_t a, int64_t b);
void jyt_mir_rt_extract_range_i64(JytValue *r, int64_t *out_start, int64_t *out_stop);
void jyt_mir_rt_unbox_range_i64(JytValue *val, int64_t *out_start, int64_t *out_stop);
void jyt_mir_rt_bounds_fail(long index, long count);
int64_t jyt_mir_rt_range_index_i64(int64_t start, int64_t stop_excl, int64_t index);
void jyt_mir_rt_lazy_mi_cf_pop(JytFrameCleanup *cf, uint8_t *pushed);
void jyt_mir_rt_lazy_mi_cslot_clear(JytValue **cslot, uint8_t *pushed);
void jyt_mir_rt_lazy_mi_cslot_store(JytValue *val, JytValue **cslot, uint8_t *pushed,
                                    JytFrameCleanup *cf, void *const *cslots,
                                    const char *kinds, int64_t scount);
void jyt_mir_rt_lazy_mi_cslot_clear_idx(int64_t slot_idx, JytValue **cslot_buf, uint8_t *pushed);
void jyt_mir_rt_lazy_mi_cslot_store_idx(JytValue *val, int64_t slot_idx, JytValue **cslot_buf,
                                        uint8_t *pushed, JytFrameCleanup *cf, void **cslots,
                                        const char *kinds, int64_t scount);
void jyt_mir_rt_register_globals(void *slots, int64_t count);
void *jyt_mir_rt_cagg_init(void *slot_ptr, const void *desc, int64_t len);
void *jyt_mir_rt_cagg_load(void *cagg, int64_t len);
int64_t jyt_mir_rt_pre_arr(JytValue *c, int64_t elem_kind, int64_t mut, int64_t *out_cnt, void **out_items);
int64_t jyt_mir_rt_pre_arr_ensure_unique(JytValue *c, int64_t elem_kind, int64_t mut, int64_t *out_cnt, void **out_items);
void jyt_debug_bounds_check(int64_t idx, int64_t cnt);
int64_t jyt_mir_rt_dense_get_i64(JytValue *c, const void *items, int64_t cnt, int64_t idx);
double jyt_mir_rt_dense_get_f64(JytValue *c, const void *items, int64_t cnt, int64_t idx);
int64_t jyt_mir_rt_dense_get_bool(JytValue *c, const void *items, int64_t cnt, int64_t idx);
JytValue *jyt_mir_rt_dense_get_mi(JytValue *c, const void *items, int64_t cnt, int64_t idx);
JytValue *jyt_mir_rt_dense_set_i64(JytValue *c, void *items, int64_t cnt, int64_t idx, int64_t val);
JytValue *jyt_mir_rt_dense_set_f64(JytValue *c, void *items, int64_t cnt, int64_t idx, double val);
JytValue *jyt_mir_rt_dense_set_bool(JytValue *c, void *items, int64_t cnt, int64_t idx, int64_t val);
JytValue *jyt_mir_rt_dense_set_mi(JytValue *c, void *items, int64_t *cnt_ptr, int64_t idx, JytValue *val);
void jyt_mir_rt_inplace_set_i64(void *items, int64_t cnt, int64_t idx, int64_t val,
                                uint8_t *dirty, int64_t *saved_idx, int64_t *saved_val);
void jyt_mir_rt_inplace_set_f64(void *items, int64_t cnt, int64_t idx, double val,
                                uint8_t *dirty, int64_t *saved_idx, double *saved_val);
void jyt_mir_rt_inplace_set_bool(void *items, int64_t cnt, int64_t idx, int64_t val,
                                 uint8_t *dirty, int64_t *saved_idx, uint8_t *saved_val);
void jyt_mir_rt_inplace_restore_i64(void *items, uint8_t *dirty, int64_t saved_idx, int64_t saved_val);
void jyt_mir_rt_inplace_restore_f64(void *items, uint8_t *dirty, int64_t saved_idx, double saved_val);
void jyt_mir_rt_inplace_restore_bool(void *items, uint8_t *dirty, int64_t saved_idx, uint8_t saved_val);
void jyt_mir_rt_post_dense_puts(int64_t count);
int64_t jyt_mir_rt_pre_push_i64(JytValue *c, int64_t add_count, void **out_dst);
void jyt_mir_rt_post_push_i64(JytValue *c, int64_t add_count);
int64_t jyt_mir_rt_pre_push_scalar(JytValue *c, int64_t elem_kind, int64_t add_count, void **out_dst);
void jyt_mir_rt_post_push_scalar(JytValue *c, int64_t add_count);

JytValue jyt_callable_direct(const char *name, long arity, JytCallableEntry entry);
JytValue *jyt_llvm_div_builtin_value(JytValue *a, JytValue *b);
JytValue *jyt_llvm_shape_value(JytValue *arg0);
JytValue *jyt_llvm_shape_id_value(JytValue *arg0);
JytValue *jyt_llvm_path_exists_value(JytValue *arg0);
JytValue *jyt_llvm_process_tree_value(void);
long jyt_llvm_memory_total_bytes_i64(void);
long jyt_llvm_memory_available_bytes_i64(void);
long jyt_llvm_memory_rss_bytes_i64(void);
char *jyt_llvm_env_os_string(void);
char *jyt_llvm_env_arch_string(void);
long jyt_llvm_path_exists_i64(const char *path);
JytValue *jyt_llvm_json_record_seed_value(const char *const *keys, long count);
JytValue *jyt_llvm_json_record_new_2(const char *const *keys, JytValue *v0, JytValue *v1, int64_t take_mask);
JytValue *jyt_llvm_json_record_new_3(const char *const *keys, JytValue *v0, JytValue *v1, JytValue *v2, int64_t take_mask);
JytValue *jyt_llvm_json_record_new_4(const char *const *keys, JytValue *v0, JytValue *v1, JytValue *v2, JytValue *v3, int64_t take_mask);
JytValue *jyt_llvm_json_record_new_2_ic(const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, int64_t take_mask);
JytValue *jyt_llvm_json_record_new_2_reg(void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, int64_t take_mask);
JytValue *jyt_llvm_json_record_new_3_reg(void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, JytValue *v2, int64_t take_mask);
JytValue *jyt_llvm_json_record_new_4_reg(void *arena, const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, JytValue *v2, JytValue *v3, int64_t take_mask);
JytValue *jyt_llvm_json_record_new_3_ic(const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, JytValue *v2, int64_t take_mask);
JytValue *jyt_llvm_json_record_new_4_ic(const char *const *keys, _Atomic uint32_t *shape_ic, JytValue *v0, JytValue *v1, JytValue *v2, JytValue *v3, int64_t take_mask);
JytValue *jyt_llvm_json_put_value_owned(JytValue *collection, JytValue *key, JytValue *value);
JytValue *jyt_llvm_json_put_value_take_both(JytValue *collection, JytValue *key, JytValue *value);
JytValue *jyt_llvm_json_put_str_value_take_both(JytValue *collection, const JytStr *key, JytValue *value);
JytValue *jyt_llvm_path_temp_dir_value(const char *parent, const char *prefix);
JytValue *jyt_llvm_path_make_executable_value(const char *path);
JytValue *jyt_llvm_debug_crash_value(JytValue *diagnostic);
JytValue *jyt_llvm_native_open_value(JytValue *path, JytValue *descriptor);
JytValue *jyt_llvm_native_status_value(JytValue *handle);
JytValue *jyt_llvm_native_call_value(JytValue *handle, JytValue *function, JytValue *arguments, JytValue *allow_blocking);
JytValue *jyt_llvm_native_call_nonblocking_value(JytValue *handle, JytValue *function, JytValue *arguments);
JytValue *jyt_llvm_native_call_blocking_value(JytValue *handle, JytValue *function, JytValue *arguments);
JytValue *jyt_llvm_native_materialize_rows_value(JytValue *bytes);
JytValue *jyt_llvm_native_call_rows_nonblocking_value(JytValue *handle, JytValue *function, JytValue *arguments);
JytValue *jyt_llvm_native_call_rows_blocking_value(JytValue *handle, JytValue *function, JytValue *arguments);
JytValue *jyt_llvm_native_close_value(JytValue *handle);
JytValue *jyt_llvm_read_range_value(const char *path, long offset, long count);
JytValue *jyt_llvm_read_bytes_at_value(const char *path, long offset, long count);
JytValue *jyt_llvm_map_readonly_value(const char *path);
JytValue *jyt_llvm_io_open_mapping_value(JytValue *path);
JytValue *jyt_llvm_io_mapping_bytes_value(JytValue *handle);
JytValue *jyt_llvm_io_mapping_slice_value(JytValue *handle, JytValue *start, JytValue *finish);
JytValue *jyt_llvm_io_capabilities_value(JytValue *handle);
JytValue *jyt_llvm_file_open_value(JytValue *path, JytValue *mode);
JytValue *jyt_llvm_file_lock_exclusive_value(JytValue *handle);
JytValue *jyt_llvm_stream_read_value(JytValue *handle, JytValue *count);
JytValue *jyt_llvm_stream_read_exact_value(JytValue *handle, JytValue *count);
JytValue *jyt_llvm_stream_read_until_value(JytValue *handle, JytValue *delimiter, JytValue *limit);
JytValue *jyt_llvm_stream_read_line_value(JytValue *handle, JytValue *limit);
JytValue *jyt_llvm_stream_write_value(JytValue *handle, JytValue *value);
JytValue *jyt_llvm_stream_write_all_value(JytValue *handle, JytValue *value);
JytValue *jyt_llvm_stream_flush_value(JytValue *handle);
JytValue *jyt_llvm_stream_close_value(JytValue *handle);
long jyt_llvm_stream_eof_i64(JytValue *handle);
long jyt_llvm_stream_closed_i64(JytValue *handle);
long jyt_llvm_io_terminal_i64(JytValue *stream);
JytValue *jyt_llvm_stream_set_timeout_value(JytValue *handle, JytValue *timeout);
JytValue *jyt_llvm_file_seek_value(JytValue *handle, JytValue *offset, JytValue *origin);
JytValue *jyt_llvm_file_tell_value(JytValue *handle);
JytValue *jyt_llvm_file_read_at_value(JytValue *handle, JytValue *offset, JytValue *count);
JytValue *jyt_llvm_file_write_at_value(JytValue *handle, JytValue *offset, JytValue *value);
JytValue *jyt_llvm_file_truncate_value(JytValue *handle, JytValue *size);
JytValue *jyt_llvm_file_sync_value(JytValue *handle);
JytValue *jyt_llvm_pipes_create_value(JytValue *capacity);
JytValue *jyt_llvm_process_spawn_value(JytValue *args, JytValue *options);
JytValue *jyt_llvm_net_listen_value(JytValue *host, JytValue *port, JytValue *options);
JytValue *jyt_llvm_net_connect_value(JytValue *host, JytValue *port, JytValue *options);
JytValue *jyt_llvm_listener_accept_value(JytValue *listener, JytValue *timeout);
JytValue *jyt_llvm_connection_shutdown_value(JytValue *connection, JytValue *direction);
JytValue *jyt_llvm_connection_address_value(JytValue *connection, JytValue *which);
JytValue *jyt_llvm_connection_set_nodelay_value(JytValue *connection, JytValue *enabled);
JytValue *jyt_llvm_udp_bind_value(JytValue *host, JytValue *port);
JytValue *jyt_llvm_udp_send_to_value(JytValue *socket_value, JytValue *data, JytValue *host, JytValue *port);
JytValue *jyt_llvm_udp_recv_from_value(JytValue *socket_value, JytValue *maximum, JytValue *timeout);
JytValue *jyt_llvm_cancel_token_value(void);
JytValue *jyt_llvm_cancel_value(JytValue *token);
JytValue *jyt_llvm_io_cancel_on_signals_value(JytValue *token, JytValue *signals);
JytValue *jyt_llvm_io_select_value(JytValue *handles, JytValue *timeout);
JytValue *jyt_llvm_io_select_async_value(JytValue *handles, JytValue *timeout, JytValue *watcher, JytValue *tag);
JytValue *jyt_llvm_io_reactor_backend_value(void);
JytValue *jyt_llvm_tls_available_value(void);
JytValue *jyt_llvm_tls_provider_value(void);
JytValue *jyt_llvm_tls_provider_version_value(void);
JytValue *jyt_llvm_tls_connect_value(JytValue *host, JytValue *port, JytValue *options);
JytValue *jyt_llvm_tls_listen_value(JytValue *host, JytValue *port, JytValue *options);
JytValue *jyt_llvm_tls_accept_value(JytValue *listener, JytValue *options);
JytValue *jyt_llvm_child_wait_value(JytValue *child, JytValue *timeout);
JytValue *jyt_llvm_child_poll_value(JytValue *child);
JytValue *jyt_llvm_child_terminate_value(JytValue *child);
JytValue *jyt_llvm_child_kill_value(JytValue *child);
long jyt_llvm_child_pid_i64(JytValue *child);
JytValue *jyt_llvm_process_signal_value(JytValue *target, JytValue *sig);
long jyt_llvm_process_install_sigterm_handler_i64(void);
long jyt_llvm_process_sigterm_requested_i64(void);
long jyt_llvm_process_clear_sigterm_i64(void);
long jyt_llvm_process_restore_sigterm_handler_i64(void);
long jyt_llvm_cpu_count_i64(void);

/* v614a Fast Binary Codec, IEEE-754 Bitcast, CRC32C & Wire v2 */
long jyt_llvm_float_to_bits_i64(double value);
double jyt_llvm_float_from_bits_f64(long bits);
long jyt_llvm_crc32c_bytes_i64(JytValue *bytes);
JytValue *jyt_llvm_codec_encode_value(JytValue *value);
JytValue *jyt_llvm_codec_decode_value(JytValue *buf, JytValue *limits);

/* v614a Parallel Work-Stealing Streams & Zero-Sleep Job Stages */
JytValue *jyt_llvm_streams_stage_parallel_value(JytValue *entries, JytValue *callable, JytValue *kind, long workers, long ordered);
JytValue *jyt_llvm_jobs_enqueue_wait_value(JytValue *job, JytValue *payload, long timeout_ms);
JytValue *jyt_llvm_jobs_collect_unordered_value(JytValue *job, JytValue *receipts, long timeout_ms);

/* v614a Distributed Cluster Links, Listener, Actors & Horizontal Jobs */
long jyt_llvm_dist_actor_bind_node_i64(JytValue *node_info);
long jyt_llvm_dist_actor_register_hook_i64(JytValue *hook_fn);
JytValue *jyt_llvm_dist_actor_make_proxy_value(JytValue *proxy_spec);
JytValue *jyt_llvm_dist_actor_info_value(JytValue *actor);
long jyt_llvm_dist_actor_notify_down_i64(JytValue *node_name, JytValue *incarnation, long remote_pid, JytValue *reason);
JytValue *jyt_llvm_dist_actor_seed_defs_value(void);
JytValue *jyt_llvm_dist_actor_def_name_value(JytValue *def_or_name);
JytValue *jyt_llvm_dist_actor_spawn_by_def_value(JytValue *def_or_name, JytValue *args_array);
long jyt_llvm_dist_register_inbound_i64(JytValue *handler_fn);
JytValue *jyt_llvm_dist_link_open_value(JytValue *cfg);
JytValue *jyt_llvm_dist_link_send_value(long link_id, long flags, long ftype, long channel, long corr_id, JytValue *payload);
JytValue *jyt_llvm_dist_link_rpc_value(long link_id, long channel, JytValue *payload, long timeout_ms);
long jyt_llvm_dist_link_close_i64(long link_id, long send_bye);
JytValue *jyt_llvm_dist_link_status_value(long link_id);
long jyt_llvm_dist_link_set_gossip_i64(JytValue *gossip_bytes);
JytValue *jyt_llvm_dist_listener_start_value(JytValue *cfg);
long jyt_llvm_dist_listener_stop_i64(long listener_id);
long jyt_llvm_jobs_cluster_register_i64(JytValue *hook_fn);
JytValue *jyt_llvm_jobs_local_names_value(void);
JytValue *jyt_llvm_jobs_exec_local_value(JytValue *job_name, JytValue *payload);
JytValue *jyt_llvm_dist_state_get_value(long slot);
long jyt_llvm_dist_state_set_i64(long slot, JytValue *val);
JytValue *jyt_llvm_dist_state_step_value(long slot, JytValue *step_fn, JytValue *arg);
JytValue *jyt_llvm_dist_state_wait_value(long slot, JytValue *poll_fn, JytValue *arg, long timeout_ms);
long jyt_llvm_dist_ticker_start_i64(long interval_ms, JytValue *tick_fn);
long jyt_llvm_dist_ticker_stop_i64(void);
long jyt_llvm_dist_spawn_work_i64(JytValue *work_fn, JytValue *arg);
JytValue *jyt_llvm_dist_plane_stats_value(void);

#ifdef __cplusplus
}
#endif

#endif
