// SPDX-License-Identifier: Apache-2.0
/* HeyStr: the 16-byte String value (runtime/hey_str.h, docs/agents/hey-str.md). */
#include "hey_str.h"
#include "hey_runtime.h"
#include "hey_runtime_internal.h"

#include <stdio.h>
#include <stdlib.h>

/* Internal invariant failures stop the process. */
static void hey_str_fail(const char *message) {
  fprintf(stderr, "hey: %s\n", message);
  abort();
}

/* A program's own String misuse is an ordinary Hey failure: it unwinds to the nearest recovery (one request, one
 * actor) instead of killing the process. The caller returns a harmless value after reporting. */
static void hey_str_user_fail(HeyFailureKind kind, const char *message) {
  hey_runtime_fail(kind, message);
}

static inline HeyStr hey_str_short(const char *bytes, size_t length) {
  HeyStr s = hey_str_empty();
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

__attribute__((noinline, noreturn)) static void hey_str_bad_addr(const char *data) {
  fprintf(stderr, "hey: internal: String address %p sets bits 54-55, which hold a String's storage class; "
                  "Hey supports 52-bit user addresses and must not run with x86-64 LAM48 enabled\n", (const void *)data);
  abort();
}

/* A long value: length, the first four bytes, and the tagged word. */
static inline HeyStr hey_str_long(const char *data, size_t length, HeyStrClass klass) {
  uint64_t address = (uint64_t)(uintptr_t)data;
  if (__builtin_expect((address & HEY_STR_CLASS_BITS) != 0u, 0)) hey_str_bad_addr(data);
  HeyStr s;
  s.length = (uint32_t)length;
  memcpy(s.bytes, data, 4);
  uint64_t word = hey_str_word_pack((uintptr_t)address, klass);
  memcpy(s.bytes + 4, &word, sizeof word);
  return s;
}

static void hey_str_check_length(size_t length) {
  if (length > HEY_STR_MAX_LENGTH) hey_str_fail("a String is limited to 4 GiB (use Bytes for larger data)");
}

/* OWNED and STATIC blocks come from SDS, whose data pointers are 16-byte aligned. */
static void hey_str_check_block(const char *data) {
  if (((uintptr_t)data & 15u) != 0) hey_str_fail("internal: an SDS data pointer is not 16-byte aligned");
}

static int hey_str_sds_is_immortal(const char *data) {
  return atomic_load_explicit(&hey_str_sds_header_of(data)->refs, memory_order_relaxed) >= HEY_STR_IMMORTAL_REFS;
}

HeyStr hey_str_from_bytes(const char *bytes, size_t length) {
  hey_str_check_length(length);
  if (length <= HEY_STR_INLINE_MAX) return hey_str_short(bytes, length);
  char *data = hey_sds_new(bytes, length);
  hey_str_check_block(data);
  return hey_str_long(data, length, HEY_STR_OWNED);
}

HeyStr hey_str_from_sds(const char *data) {
  size_t length = hey_sds_length(data); /* validates the header, or aborts naming the pointer */
  hey_str_check_length(length);
  if (length <= HEY_STR_INLINE_MAX) return hey_str_short(data, length);
  hey_str_check_block(data);
  if (hey_str_sds_is_immortal(data)) return hey_str_long(data, length, HEY_STR_STATIC);
  hey_sds_retain(data);
  return hey_str_long(data, length, HEY_STR_OWNED);
}

HeyStr hey_str_adopt_sds(char *data) {
  size_t length = hey_sds_length(data);
  hey_str_check_length(length);
  if (length <= HEY_STR_INLINE_MAX) {
    HeyStr s = hey_str_short(data, length);
    hey_sds_release(data);
    return s;
  }
  hey_str_check_block(data);
  return hey_str_long(data, length, hey_str_sds_is_immortal(data) ? HEY_STR_STATIC : HEY_STR_OWNED);
}

HeyStr hey_str_from_static(const char *sds_literal) {
  size_t length = hey_sds_length(sds_literal);
  hey_str_check_length(length);
  if (length <= HEY_STR_INLINE_MAX) return hey_str_short(sds_literal, length);
  hey_str_check_block(sds_literal);
  if (!hey_str_sds_is_immortal(sds_literal)) hey_str_fail("internal: hey_str_from_static given a String that is not an immortal literal");
  return hey_str_long(sds_literal, length, HEY_STR_STATIC);
}

HeyStr hey_str_slice(const HeyStr *s, size_t start, size_t length) {
  if ((int64_t)start < 0 || (int64_t)length < 0) {
    hey_runtime_error("slice expects non-negative integer start and count");
    return hey_str_empty();
  }
  size_t total = s->length;
  if (start > total || length > total - start) {
    hey_str_user_fail(HEY_FAILURE_INDEX, "String slice out of range");
    return hey_str_empty();
  }
  const char *data = hey_str_data(s) + start;
  if (length <= HEY_STR_INLINE_MAX) return hey_str_short(data, length);
  return hey_str_long(data, length, HEY_STR_BORROWED);
}

HeyStr hey_str_borrow_bytes(const char *bytes, size_t length) {
  hey_str_check_length(length);
  if (length <= HEY_STR_INLINE_MAX) return hey_str_short(bytes, length);
  return hey_str_long(bytes, length, HEY_STR_BORROWED);
}

HeyStr hey_str_to_owned(const HeyStr *s) {
  switch (hey_str_class(s)) {
    case HEY_STR_SHORT:
    case HEY_STR_STATIC:
      return *s;
    case HEY_STR_OWNED:
      hey_str_retain(s);
      return *s;
    case HEY_STR_BORROWED:
      return hey_str_from_bytes(hey_str_data(s), s->length);
    case HEY_STR_CONCAT:
    default:
      break;
  }
  hey_str_fail("internal: hey_str_to_owned given a CONCAT String (reserved for step S8)");
  return *s;
}

void hey_str_append(HeyStr *s, const char *bytes, size_t length) {
  size_t old_length = s->length;
  if (length == 0) return;
  if (length > HEY_STR_MAX_LENGTH - old_length) {
    hey_str_user_fail(HEY_FAILURE_NATIVE, "a String is limited to 4 GiB (use Bytes for larger data)");
    return;
  }
  size_t total = old_length + length;
  if (total <= HEY_STR_INLINE_MAX) { /* old_length <= total, so *s is short too */
    memmove(s->bytes + old_length, bytes, length);
    s->length = (uint32_t)total;
    return;
  }
  if (hey_str_class(s) == HEY_STR_OWNED) {
    char *grown = hey_sds_append_unique((char *)(uintptr_t)hey_str_data(s), bytes, length);
    if (grown) {
      hey_str_check_block(grown);
      *s = hey_str_long(grown, total, HEY_STR_OWNED);
      return;
    }
  }
  char *joined = hey_sds_concat_slack(hey_str_data(s), old_length, bytes, length);
  hey_str_check_block(joined);
  HeyStr result = hey_str_long(joined, total, HEY_STR_OWNED);
  hey_str_release(s);
  *s = result;
}

char *hey_str_to_sds(const HeyStr *s) {
  HeyStrClass klass = hey_str_class(s);
  if (klass == HEY_STR_OWNED || klass == HEY_STR_STATIC) {
    char *data = (char *)(uintptr_t)hey_str_data(s);
    if (klass == HEY_STR_OWNED) hey_sds_retain(data);
    return data;
  }
  return hey_sds_new(hey_str_data(s), s->length);
}

/* ---- the C boundary ---- */

int hey_str_has_nul(const HeyStr *s) { return s->length && memchr(hey_str_data(s), 0, s->length) != NULL; }

const char *hey_str_cstr(const HeyStr *s, char *scratch, size_t scratch_size, char **heap_out) {
  *heap_out = NULL;
  size_t length = s->length;
  HeyStrClass klass = hey_str_class(s);
  if (klass == HEY_STR_OWNED || klass == HEY_STR_STATIC) return hey_str_data(s);
  if (klass == HEY_STR_SHORT && length < HEY_STR_INLINE_MAX) return (const char *)s->bytes;
  const char *data = hey_str_data(s);
  char *out = scratch;
  if (!scratch || length + 1 > scratch_size) {
    out = (char *)malloc(length + 1);
    if (!out) hey_str_fail("out of memory");
    *heap_out = out;
  }
  if (length) memcpy(out, data, length);
  out[length] = '\0';
  return out;
}

/* Counted String comparison ABI: borrowed values, fixed64 Bool, no allocation. */
int64_t hey_llvm_string_equal(const HeyStr *left, const HeyStr *right) { return hey_str_eq(left, right); }
int64_t hey_llvm_string_not_equal(const HeyStr *left, const HeyStr *right) { return !hey_str_eq(left, right); }
int64_t hey_llvm_string_less(const HeyStr *left, const HeyStr *right) { return hey_str_cmp(left, right) < 0; }
int64_t hey_llvm_string_less_equal(const HeyStr *left, const HeyStr *right) { return hey_str_cmp(left, right) <= 0; }
int64_t hey_llvm_string_greater(const HeyStr *left, const HeyStr *right) { return hey_str_cmp(left, right) > 0; }
int64_t hey_llvm_string_greater_equal(const HeyStr *left, const HeyStr *right) { return hey_str_cmp(left, right) >= 0; }

HeyStr hey_llvm_string_concat(const HeyStr *left, const HeyStr *right) {
  if (!left || !right) {
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "String concatenation requires two Strings");
    return hey_str_empty(); /* Explicit native probe/count-return modes only. */
  }
  size_t left_length = hey_str_length(left), right_length = hey_str_length(right);
  if (__builtin_expect(left_length == 0, 0)) {
    return hey_str_to_owned(right);
  }
  if (__builtin_expect(right_length == 0, 0)) {
    return hey_str_to_owned(left);
  }
  if (right_length > HEY_STR_MAX_LENGTH - left_length) {
    hey_runtime_fail(HEY_FAILURE_BUDGET, "a String is limited to 4 GiB (use Bytes for larger data)");
    return hey_str_empty();
  }
  size_t total = left_length + right_length;
  if (total <= HEY_STR_INLINE_MAX) {
    HeyStr result = hey_str_empty();
    result.length = (uint32_t)total;
    if (left_length) memcpy(result.bytes, hey_str_data(left), left_length);
    if (right_length) memcpy(result.bytes + left_length, hey_str_data(right), right_length);
    return result;
  }
  return hey_str_adopt_sds(hey_sds_concat(hey_str_data(left), left_length, hey_str_data(right), right_length));
}

HeyStr hey_llvm_string_append_owned(const HeyStr *left, const HeyStr *right) {
  if (!left || !right) {
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "String append requires two Strings");
    return hey_str_empty();
  }
  size_t left_length = hey_str_length(left), right_length = hey_str_length(right);
  if (__builtin_expect(left_length == 0, 0)) {
    return hey_str_to_owned(right);
  }
  if (__builtin_expect(right_length == 0, 0)) {
    return *left;
  }
  if (right_length > HEY_STR_MAX_LENGTH - left_length) {
    hey_runtime_fail(HEY_FAILURE_BUDGET, "a String is limited to 4 GiB (use Bytes for larger data)");
    return hey_str_empty();
  }
  /* The incoming owned credit is transferred, never retained. Append checks
   * backing uniqueness and RHS overlap itself, copying when an alias survives.
   * No managed failure is possible after the preconditions above: the SDS
   * allocator's OOM policy terminates the process. */
  HeyStr result = *left;
  hey_str_append(&result, hey_str_data(right), right_length);
  return result;
}

void hey_llvm_string_retain(const HeyStr *value) {
  hey_str_retain(value);
}

void hey_llvm_string_release(const HeyStr *value) {
  hey_alloc_note_string_release(!hey_str_is_short(value) && hey_str_class(value) == HEY_STR_OWNED);
  hey_str_release(value);
}

HeyValue *hey_llvm_string_box(const HeyStr *value) {
  if (!value) {
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "String boxing requires a String");
    return NULL;
  }
  HeyValue boxed = {0};
  hey_value_set_str_consume(&boxed, hey_str_to_owned(value));
  return hey_runtime_box_value(boxed);
}

HeyStr hey_llvm_string_unbox(const HeyValue *value) {
  if (!value || value->kind != HEY_STRING) {
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "String materialization requires a boxed String");
    return hey_str_empty();
  }
  return hey_value_to_heystr_owned(value);
}
