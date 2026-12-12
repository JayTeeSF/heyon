// SPDX-License-Identifier: Apache-2.0
/* JytStr: the 16-byte String value (runtime/jyt_str.h, docs/agents/hey-str.md). */
#include "jyt_str.h"
#include "jyt_runtime.h"
#include "jyt_runtime_internal.h"

#include <stdio.h>
#include <stdlib.h>

/* Internal invariant failures stop the process. */
static void jyt_str_fail(const char *message) {
  fprintf(stderr, "hey: %s\n", message);
  abort();
}

/* A program's own String misuse is an ordinary Hey failure: it unwinds to the nearest recovery (one request, one
 * actor) instead of killing the process. The caller returns a harmless value after reporting. */
static void jyt_str_user_fail(JytFailureKind kind, const char *message) {
  jyt_runtime_fail(kind, message);
}

static inline JytStr jyt_str_short(const char *bytes, size_t length) {
  JytStr s = jyt_str_empty();
  s.length = (uint32_t)length;
  if (length >= 8u) {
    memcpy(s.bytes, bytes, 8u);
    memcpy(s.bytes + length - 4u, bytes + length - 4u, 4u);
  } else if (length >= 4u) {
    memcpy(s.bytes, bytes, 4u);
    memcpy(s.bytes + length - 4u, bytes + length - 4u, 4u);
  } else {
    for (size_t i = 0; i < length; i++) s.bytes[i] = (unsigned char)bytes[i];
  }
  return s;
}

__attribute__((noinline, noreturn)) static void jyt_str_bad_addr(const char *data) {
  fprintf(stderr, "hey: internal: String address %p sets bits 54-55, which hold a String's storage class; "
                  "Hey supports 52-bit user addresses and must not run with x86-64 LAM48 enabled\n", (const void *)data);
  abort();
}

/* A long value: length, the first four bytes, and the tagged word. */
static inline JytStr jyt_str_long(const char *data, size_t length, JytStrClass klass) {
  uint64_t address = (uint64_t)(uintptr_t)data;
  if (__builtin_expect((address & JYT_STR_CLASS_BITS) != 0u, 0)) jyt_str_bad_addr(data);
  JytStr s;
  s.length = (uint32_t)length;
  memcpy(s.bytes, data, 4);
  uint64_t word = jyt_str_word_pack((uintptr_t)address, klass);
  memcpy(s.bytes + 4, &word, sizeof word);
  return s;
}

static void jyt_str_check_length(size_t length) {
  if (length > JYT_STR_MAX_LENGTH) jyt_str_fail("a String is limited to 4 GiB (use Bytes for larger data)");
}

/* OWNED and STATIC blocks come from SDS, whose data pointers are 16-byte aligned. */
static void jyt_str_check_block(const char *data) {
  if (((uintptr_t)data & 15u) != 0) jyt_str_fail("internal: an SDS data pointer is not 16-byte aligned");
}

static int jyt_str_sds_is_immortal(const char *data) {
  return atomic_load_explicit(&jyt_str_sds_header_of(data)->refs, memory_order_relaxed) >= JYT_STR_IMMORTAL_REFS;
}

JytStr jyt_str_from_bytes(const char *bytes, size_t length) {
  jyt_str_check_length(length);
  if (length <= JYT_STR_INLINE_MAX) return jyt_str_short(bytes, length);
  char *data = jyt_sds_new(bytes, length);
  jyt_str_check_block(data);
  return jyt_str_long(data, length, JYT_STR_OWNED);
}

JytStr jyt_str_from_sds(const char *data) {
  size_t length = jyt_sds_length(data); /* validates the header, or aborts naming the pointer */
  jyt_str_check_length(length);
  if (length <= JYT_STR_INLINE_MAX) return jyt_str_short(data, length);
  jyt_str_check_block(data);
  if (jyt_str_sds_is_immortal(data)) return jyt_str_long(data, length, JYT_STR_STATIC);
  jyt_sds_retain(data);
  return jyt_str_long(data, length, JYT_STR_OWNED);
}

JytStr jyt_str_adopt_sds(char *data) {
  size_t length = jyt_sds_length(data);
  jyt_str_check_length(length);
  if (length <= JYT_STR_INLINE_MAX) {
    JytStr s = jyt_str_short(data, length);
    jyt_sds_release(data);
    return s;
  }
  jyt_str_check_block(data);
  return jyt_str_long(data, length, jyt_str_sds_is_immortal(data) ? JYT_STR_STATIC : JYT_STR_OWNED);
}

JytStr jyt_str_from_static(const char *sds_literal) {
  size_t length = jyt_sds_length(sds_literal);
  jyt_str_check_length(length);
  if (length <= JYT_STR_INLINE_MAX) return jyt_str_short(sds_literal, length);
  jyt_str_check_block(sds_literal);
  if (!jyt_str_sds_is_immortal(sds_literal)) jyt_str_fail("internal: jyt_str_from_static given a String that is not an immortal literal");
  return jyt_str_long(sds_literal, length, JYT_STR_STATIC);
}

JytStr jyt_str_slice(const JytStr *s, size_t start, size_t length) {
  if ((int64_t)start < 0 || (int64_t)length < 0) {
    jyt_runtime_error("slice expects non-negative integer start and count");
    return jyt_str_empty();
  }
  size_t total = s->length;
  if (start > total || length > total - start) {
    jyt_str_user_fail(JYT_FAILURE_INDEX, "String slice out of range");
    return jyt_str_empty();
  }
  const char *data = jyt_str_data(s) + start;
  if (length <= JYT_STR_INLINE_MAX) return jyt_str_short(data, length);
  return jyt_str_long(data, length, JYT_STR_BORROWED);
}

JytStr jyt_str_borrow_bytes(const char *bytes, size_t length) {
  jyt_str_check_length(length);
  if (length <= JYT_STR_INLINE_MAX) return jyt_str_short(bytes, length);
  return jyt_str_long(bytes, length, JYT_STR_BORROWED);
}

JytStr jyt_str_to_owned(const JytStr *s) {
  switch (jyt_str_class(s)) {
    case JYT_STR_SHORT:
    case JYT_STR_STATIC:
      return *s;
    case JYT_STR_OWNED:
      jyt_str_retain(s);
      return *s;
    case JYT_STR_BORROWED:
      return jyt_str_from_bytes(jyt_str_data(s), s->length);
    case JYT_STR_CONCAT:
    default:
      break;
  }
  jyt_str_fail("internal: jyt_str_to_owned given a CONCAT String (reserved for step S8)");
  return *s;
}

void jyt_str_append(JytStr *s, const char *bytes, size_t length) {
  size_t old_length = s->length;
  if (length == 0) return;
  if (length > JYT_STR_MAX_LENGTH - old_length) {
    jyt_str_user_fail(JYT_FAILURE_NATIVE, "a String is limited to 4 GiB (use Bytes for larger data)");
    return;
  }
  size_t total = old_length + length;
  if (total <= JYT_STR_INLINE_MAX) { /* old_length <= total, so *s is short too */
    memmove(s->bytes + old_length, bytes, length);
    s->length = (uint32_t)total;
    return;
  }
  if (jyt_str_class(s) == JYT_STR_OWNED) {
    char *grown = jyt_sds_append_unique((char *)(uintptr_t)jyt_str_data(s), bytes, length);
    if (grown) {
      jyt_str_check_block(grown);
      *s = jyt_str_long(grown, total, JYT_STR_OWNED);
      return;
    }
  }
  char *joined = jyt_sds_concat_slack(jyt_str_data(s), old_length, bytes, length);
  jyt_str_check_block(joined);
  JytStr result = jyt_str_long(joined, total, JYT_STR_OWNED);
  jyt_str_release(s);
  *s = result;
}

char *jyt_str_to_sds(const JytStr *s) {
  JytStrClass klass = jyt_str_class(s);
  if (klass == JYT_STR_OWNED || klass == JYT_STR_STATIC) {
    char *data = (char *)(uintptr_t)jyt_str_data(s);
    if (klass == JYT_STR_OWNED) jyt_sds_retain(data);
    return data;
  }
  return jyt_sds_new(jyt_str_data(s), s->length);
}

/* ---- the C boundary ---- */

int jyt_str_has_nul(const JytStr *s) { return s->length && memchr(jyt_str_data(s), 0, s->length) != NULL; }

const char *jyt_str_cstr(const JytStr *s, char *scratch, size_t scratch_size, char **heap_out) {
  *heap_out = NULL;
  size_t length = s->length;
  JytStrClass klass = jyt_str_class(s);
  if (klass == JYT_STR_OWNED || klass == JYT_STR_STATIC) return jyt_str_data(s);
  if (klass == JYT_STR_SHORT && length < JYT_STR_INLINE_MAX) return (const char *)s->bytes;
  const char *data = jyt_str_data(s);
  char *out = scratch;
  if (!scratch || length + 1 > scratch_size) {
    out = (char *)malloc(length + 1);
    if (!out) jyt_str_fail("out of memory");
    *heap_out = out;
  }
  if (length) memcpy(out, data, length);
  out[length] = '\0';
  return out;
}

/* Counted String comparison ABI: borrowed values, fixed64 Bool, no allocation. */
int64_t jyt_llvm_string_equal(const JytStr *left, const JytStr *right) { return jyt_str_eq(left, right); }
int64_t jyt_llvm_string_not_equal(const JytStr *left, const JytStr *right) { return !jyt_str_eq(left, right); }
int64_t jyt_llvm_string_less(const JytStr *left, const JytStr *right) { return jyt_str_cmp(left, right) < 0; }
int64_t jyt_llvm_string_less_equal(const JytStr *left, const JytStr *right) { return jyt_str_cmp(left, right) <= 0; }
int64_t jyt_llvm_string_greater(const JytStr *left, const JytStr *right) { return jyt_str_cmp(left, right) > 0; }
int64_t jyt_llvm_string_greater_equal(const JytStr *left, const JytStr *right) { return jyt_str_cmp(left, right) >= 0; }

JytStr jyt_llvm_string_concat(const JytStr *left, const JytStr *right) {
  if (!left || !right) {
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "String concatenation requires two Strings");
    return jyt_str_empty(); /* Explicit native probe/count-return modes only. */
  }
  size_t left_length = jyt_str_length(left), right_length = jyt_str_length(right);
  if (__builtin_expect(left_length == 0, 0)) {
    return jyt_str_to_owned(right);
  }
  if (__builtin_expect(right_length == 0, 0)) {
    return jyt_str_to_owned(left);
  }
  if (right_length > JYT_STR_MAX_LENGTH - left_length) {
    jyt_runtime_fail(JYT_FAILURE_BUDGET, "a String is limited to 4 GiB (use Bytes for larger data)");
    return jyt_str_empty();
  }
  size_t total = left_length + right_length;
  if (total <= JYT_STR_INLINE_MAX) {
    JytStr result = jyt_str_empty();
    result.length = (uint32_t)total;
    if (left_length) memcpy(result.bytes, jyt_str_data(left), left_length);
    if (right_length) memcpy(result.bytes + left_length, jyt_str_data(right), right_length);
    return result;
  }
  return jyt_str_adopt_sds(jyt_sds_concat(jyt_str_data(left), left_length, jyt_str_data(right), right_length));
}

JytStr jyt_llvm_string_append_owned(const JytStr *left, const JytStr *right) {
  if (!left || !right) {
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "String append requires two Strings");
    return jyt_str_empty();
  }
  size_t left_length = jyt_str_length(left), right_length = jyt_str_length(right);
  if (__builtin_expect(left_length == 0, 0)) {
    return jyt_str_to_owned(right);
  }
  if (__builtin_expect(right_length == 0, 0)) {
    return *left;
  }
  if (right_length > JYT_STR_MAX_LENGTH - left_length) {
    jyt_runtime_fail(JYT_FAILURE_BUDGET, "a String is limited to 4 GiB (use Bytes for larger data)");
    return jyt_str_empty();
  }
  /* The incoming owned credit is transferred, never retained. Append checks
   * backing uniqueness and RHS overlap itself, copying when an alias survives.
   * No managed failure is possible after the preconditions above: the SDS
   * allocator's OOM policy terminates the process. */
  JytStr result = *left;
  jyt_str_append(&result, jyt_str_data(right), right_length);
  return result;
}

void jyt_llvm_string_retain(const JytStr *value) {
  jyt_str_retain(value);
}

void jyt_llvm_string_release(const JytStr *value) {
  jyt_alloc_note_string_release(!jyt_str_is_short(value) && jyt_str_class(value) == JYT_STR_OWNED);
  jyt_str_release(value);
}

JytValue *jyt_llvm_string_box(const JytStr *value) {
  if (!value) {
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "String boxing requires a String");
    return NULL;
  }
  JytValue boxed = {0};
  jyt_value_set_str_consume(&boxed, jyt_str_to_owned(value));
  return jyt_runtime_box_value(boxed);
}

JytStr jyt_llvm_string_unbox(const JytValue *value) {
  if (!value || value->kind != JYT_STRING) {
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "String materialization requires a boxed String");
    return jyt_str_empty();
  }
  return jyt_value_to_heystr_owned(value);
}
