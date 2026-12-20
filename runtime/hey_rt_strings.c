// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"
#if defined(__ARM_NEON) && defined(__aarch64__)
#include <arm_neon.h>
#endif

#if HEY_RT_IN_CORE
int hey_string_value_compare_cstr(const HeyValue *value, const char *literal) {
  size_t length = hey_string_value_length(value), literal_length = strlen(literal);
  size_t shared = length < literal_length ? length : literal_length;
  int order = shared ? memcmp(hey_string_value_data(value), literal, shared) : 0;
  return order ? order : (length > literal_length) - (length < literal_length);
}

/* The caller holds VALUE at its stable address and owns SCRATCH/HEAP_OUT.
 * A successful view remains borrowed; NUL refusal happens before C effects. */
const char *hey_string_value_cstr(const HeyValue *value, char *scratch, size_t scratch_size, char **heap_out) {
  *heap_out = NULL;
  if (!value || value->kind != HEY_STRING) return NULL;
  if (!hey_cstr_range_require(hey_string_value_data(value), hey_string_value_length(value), "String C-string view")) return NULL;
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  if (!hey_value_str_is_inline(value)) return value->as.str_sds ? value->as.str_sds : "";
  size_t len = hey_string_value_length(value);
  if (len + 1u <= scratch_size) {
    if (len) memcpy(scratch, value->as.str_inline.bytes, len);
    scratch[len] = '\0';
    return scratch;
  }
  char *copy = (char *)malloc(len + 1u);
  if (!copy) abort();
  if (len) memcpy(copy, value->as.str_inline.bytes, len);
  copy[len] = '\0';
  *heap_out = copy;
  return copy;
#else
  return hey_str_cstr(&value->as.str, scratch, scratch_size, heap_out);
#endif
}


#endif /* HEY_RT_IN_CORE */

#if HEY_RT_IN_CONTAINERS
static int hey_text_int_token_cstr(const char *src) {
  if (!src || !*src) return 0;
  size_t i = 0;
  if (src[0] == '-') i = 1;
  if (!src[i]) return 0;
  for (; src[i]; i++) {
    if (!isdigit((unsigned char)src[i])) return 0;
  }
  return 1;
}

/* The one integer reader for parse_int and Text.parse_int_result: exactly the text Text.int_token?
 * accepts (an optional '-', then one or more ASCII digits, nothing else), and only values that fit in
 * 64 bits. Returns 1 with *out set, 0 for text that is not an integer, -1 for one out of range. */
static int hey_text_parse_i64_cstr(const char *src, long *out) {
  if (!hey_text_int_token_cstr(src)) return 0;
  int negative = src[0] == '-';
  /* Accumulate toward the negative end, which holds one more value than the positive end. */
  long value = 0;
  for (const char *p = src + negative; *p; p++) {
    int digit = *p - '0';
    if (value < (LONG_MIN + digit) / 10) return -1;
    value = value * 10 - digit;
  }
  if (!negative) {
    if (value == LONG_MIN) return -1;
    value = -value;
  }
  *out = value;
  return 1;
}
#endif /* HEY_RT_IN_CONTAINERS */

#if HEY_RT_IN_CORE


/* Single funnel; retain==0 hands over the constructor's initial 1. A window not ending at base+length is copied -- terminating it would corrupt other holders. */
HEY_RT_INTERNAL HeyValue hey_string_from_str_owned(HeyStr owned) {
  HeyValue result = {0};
  hey_value_set_str_consume(&result, owned);
  hey_alloc_count(HEY_SHARD_STRING_VALUES);
  return result;
}

/* Convert the old buffer producer's owner into the one stored String value.
 * Only a full contiguous SDS block can be shared; windows/adopted buffers are
 * copied before their incoming credit is retired. */
HEY_RT_INTERNAL HeyValue hey_string_from_backing(HeyStringBacking *backing, size_t offset, size_t length, int retain) {
  if (!backing) return hey_string_from_str_owned(hey_str_empty());
  if (offset > backing->length) offset = backing->length;
  if (length > backing->length - offset) length = backing->length - offset;
  if (offset == 0 && length == backing->length &&
      hey_string_backing_origin(backing) == HEY_STRING_ORIGIN_INLINE && backing->base == (char *)(backing + 1)) {
    return hey_string_from_str_owned(retain ? hey_str_from_sds(backing->base) : hey_str_adopt_sds(backing->base));
  }
  HeyStr owned = hey_str_from_bytes(backing->base + offset, length);
  if (!retain) hey_string_backing_release(backing);
  return hey_string_from_str_owned(owned);
}

HEY_RT_INTERNAL char *hey_llvm_value_to_string_cstr_raw(HeyValue *value);

/* SDS STRINGS (docs/agents/sds-strings.md). The data pointer IS the String: an owned String is one allocation,
 * header then bytes then NUL, so the header is recovered from the data pointer. Shared short Strings map to their
 * permanent backings. Anything else is not an SDS String, and reaching here with one is a compiler or runtime bug. */
HeyStringBacking *hey_sds_header(const char *data) {
  if (!data) {
    fprintf(stderr, "hey: internal: NULL is not an SDS String\n");
    abort();
  }
  if (hey_raw_string_is_shared_short(data)) {
    return &hey_short_string_backings[(size_t)(data - &hey_short_string_text[0][0]) / sizeof(hey_short_string_text[0])];
  }
  /* Every SDS data pointer is 16-byte aligned (a malloc or `align 16` block, then a 32-byte header), so a
   * misaligned pointer is refused by name before anything ahead of it is read. */
  if (((uintptr_t)data & 15u) != 0) {
    fprintf(stderr, "hey: internal: %p is not an SDS String (misaligned)\n", (const void *)data);
    abort();
  }
  HeyStringBacking *header = (HeyStringBacking *)(void *)data - 1;
  if (header->base != data || hey_string_backing_origin(header) != HEY_STRING_ORIGIN_INLINE) {
    fprintf(stderr, "hey: internal: %p is not an SDS String (no inline header before it)\n", (const void *)data);
    abort();
  }
  return header;
}

/* A new SDS String holding BYTES[0..length); embedded NUL is data. Empty and one-byte Strings share. */
char *hey_sds_new(const char *bytes, size_t length) {
  char *shared = hey_raw_short_string(bytes, length);
  if (shared) return shared;
  return hey_string_backing_new_owned(bytes, length)->base;
}
/* A plain C string becomes a Hey String here: its length is first computed and stored (the one strlen). */
HeySds hey_sds_from_cstr(const char *text) {
  return (HeySds){text ? hey_sds_new(text, strlen(text)) : hey_sds_new("", 0)};
}

/* The one read of an SDS header's length; hey_string_length (hey_runtime.h) is its only caller. */
size_t hey_string_header_length(const char *data) { return hey_sds_header(data)->length; }
/* Compiled code's `len` of a raw String (the ABI symbol HeyLlvm emits). */
size_t hey_sds_length(const char *data) { return hey_string_length(data); }
/* Header length of an SDS input; NULL reads as the empty String. */
static inline size_t hey_sds_input_length(const char *data) { return data ? hey_string_length(data) : 0; }
/* A HeyBuffer whose bytes follow room for an SDS header (malloc alignment + the 32-byte header keeps data
 * 16-byte aligned, as hey_sds_header requires). */
HEY_RT_INTERNAL void hey_buffer_init_sds(HeyBuffer *buffer) {
  buffer->capacity = 128;
  buffer->length = 0;
  buffer->prefix = sizeof(HeyStringBacking);
  char *block = (char *)malloc(buffer->prefix + buffer->capacity);
  if (!block) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  buffer->data = block + buffer->prefix;
  buffer->data[0] = '\0';
}

/* Write the header in front of the bytes: the buffer's allocation becomes one inline SDS String. */
HEY_RT_INTERNAL char *hey_buffer_finish_sds(HeyBuffer *buffer) {
  HeyStringBacking *backing = (HeyStringBacking *)(void *)(buffer->data - buffer->prefix);
  hey_alloc_note_strdup(buffer->length + 1);
  if (hey_alloc_stats_enabled) hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_STRING_BACKINGS_MADE, 1);
  atomic_init(&backing->refs, 1);
  backing->base = buffer->data;
  backing->length = buffer->length;
  /* This header came from hey_buffer_init_sds's malloc, so it is heap-owned.
   * The setter preserves region provenance for reused headers; establish this
   * allocation's provenance before asking it to update capacity/origin. */
  backing->cap_origin = 0;
  hey_string_backing_set(backing, buffer->capacity - 1, HEY_STRING_ORIGIN_INLINE);
  buffer->data[buffer->length] = '\0';
  char *out = buffer->data;
  buffer->data = NULL;
  return out;
}
/* The String a producer computed as a HeyValue, handed to compiled code as an SDS String: a whole inline
 * String is shared, a view is copied once with its length; any other kind gives the empty String. VALUE
 * is consumed. */
HEY_RT_INTERNAL char *hey_sds_take_string(HeyValue value) {
  char *out = value.kind == HEY_STRING ? hey_sds_from_value(&value) : NULL;
  hey_value_release(value);
  return out ? out : hey_short_string_text[0];
}

/* A String value sharing an SDS String from compiled code (retain, no copy); NULL is the empty String. */
HEY_RT_INTERNAL HeyValue hey_sds_value(const char *data) { return data ? hey_sds_to_value(data) : hey_string(""); }
/* A borrowed view of an SDS String from compiled code: no backing (never released), length from the header. */
HEY_RT_INTERNAL HeyValue hey_string_borrowed_sds(const char *data) {
  HeyValue result = {0};
  result.kind = HEY_STRING;
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  return hey_string_from_range(data ? data : "", hey_sds_input_length(data));
#else
  result.as.str = hey_str_borrow_bytes(data ? data : "", hey_sds_input_length(data));
#endif
  return result;
}

/* Diagnostic only (gates): the current reference count; shared short Strings report their permanent count. */
size_t hey_sds_refs(const char *data) { return atomic_load_explicit(&hey_sds_header(data)->refs, memory_order_relaxed); }
void hey_sds_retain(const char *data) { hey_string_backing_retain(hey_sds_header(data)); }
void hey_sds_release(const char *data) {
  if (data) hey_string_backing_release(hey_sds_header(data));
}

/* HeyStr's inline decrement reached zero. Backing destruction stays in the
 * runtime so every compiled-frame cleanup uses the same SDS allocation rules. */
void hey_str_release_last(const char *data) {
  atomic_store_explicit(&hey_str_sds_header_of(data)->refs, 1, memory_order_relaxed);
  hey_sds_release(data);
}

/* Append BYTES[0..length) to the SDS String DATA in place, when DATA holds the only reference to an inline,
 * non-region, non-permanent block and BYTES do not point into that block (growing could move it). The block may
 * move: the caller adopts the returned data pointer, and any view into the old block is dead. Returns NULL, and
 * changes nothing, when the block is shared or not growable, so the caller copies instead (copy-on-write). */
char *hey_sds_append_unique(char *data, const char *bytes, size_t length) {
  if (!data || hey_raw_string_is_shared_short(data)) return NULL;
  HeyStringBacking *backing = hey_sds_header(data);
  if (hey_string_backing_is_permanent(backing) || hey_string_backing_in_region(backing)) return NULL;
  if (!hey_rc_count_is_unique(atomic_load_explicit(&backing->refs, memory_order_acquire))) return NULL;
  size_t old_length = backing->length;
  if (length > SIZE_MAX - old_length - 1) {
    fprintf(stderr, "hey: String concatenation too large\n");
    abort();
  }
  if (length && bytes >= backing->base && bytes <= backing->base + hey_string_backing_capacity(backing)) return NULL;
  if (length == 0) return data;
  backing = hey_string_backing_grow(backing, old_length + length);
  hey_string_backing_clear_hash(backing);
  memcpy(backing->base + old_length, bytes, length);
  backing->length = old_length + length;
  backing->base[backing->length] = '\0';
  return backing->base;
}

/* A new SDS String holding LEFT[0..left_length) then RIGHT[0..right_length). */
char *hey_sds_concat(const char *left, size_t left_length, const char *right, size_t right_length) {
  if (right_length > SIZE_MAX - left_length - 1) {
    fprintf(stderr, "hey: String concatenation too large\n");
    abort();
  }
  HeyStringBacking *joined = hey_string_backing_new_uninit(left_length + right_length);
  if (left_length) memcpy(joined->base, left, left_length);
  if (right_length) memcpy(joined->base + left_length, right, right_length);
  joined->base[left_length + right_length] = '\0';
  return joined->base;
}

/* Initial SDS backing promotion for in-place HeyStr append: ALWAYS reserves geometric slack on the heap
 * (even inside an active HeyRegion) so subsequent hey_sds_append_unique calls append in place in O(1)
 * amortized and immediately free superseded buffers instead of stranding O(N^2) unfreeable bytes in a region.
 * Falls back to exact-fit hey_sds_concat only under HEY_RC_COW_FORCE_SHARED. */
char *hey_sds_concat_slack(const char *left, size_t left_length, const char *right, size_t right_length) {
  if (!hey_rc_count_is_unique(1)) {
    return hey_sds_concat(left, left_length, right, right_length);
  }
  if (right_length > SIZE_MAX - left_length - 1) {
    fprintf(stderr, "hey: String concatenation too large\n");
    abort();
  }
  size_t total = left_length + right_length;
  hey_string_cap_require(total);
  size_t align = sizeof(void *) * 2;
  size_t cap = total < 32 ? 32 : (total <= (HEY_STRING_MAX_BYTES >> 1) ? total * 2 : HEY_STRING_MAX_BYTES);
  size_t bytes = (sizeof(HeyStringBacking) + cap + 1 + (align - 1)) & ~(align - 1);
  void *raw = hey_small_take(bytes);
  if (!raw) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  hey_alloc_note_strdup(total + 1);
  if (hey_alloc_stats_enabled) hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_STRING_BACKINGS_MADE, 1);
  HeyStringBacking *joined = (HeyStringBacking *)raw;
  atomic_init(&joined->refs, 1);
  joined->cap_origin = 0;
  joined->base = (char *)(joined + 1);
  joined->length = total;
  hey_string_backing_set(joined, bytes - sizeof(HeyStringBacking) - 1, HEY_STRING_ORIGIN_INLINE);
  if (left_length) memcpy(joined->base, left, left_length);
  if (right_length) memcpy(joined->base + left_length, right, right_length);
  joined->base[total] = '\0';
  return joined->base;
}

/* Adopt a malloc'd, NUL-terminated C string as an SDS String: one copy into the inline form, then free the input.
 * Temporary bridge for producers that still build plain malloc'd text (runbook Phase 2B removes each use). */
char *hey_sds_adopt(char *malloced) {
  if (!malloced) return hey_sds_new("", 0);
  if (hey_raw_string_is_shared_short(malloced)) return malloced;
  char *sds = (char *)hey_sds_from_cstr(malloced).data;
  free(malloced);
  return sds;
}

/* Box -> SDS: a whole inline String is shared (retain); a view, a slice or an adopted buffer is copied once. */
char *hey_sds_from_value(const HeyValue *value) {
  if (!value || value->kind != HEY_STRING) return NULL;
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  if (!hey_value_str_is_inline(value) && value->as.str_sds) {
    hey_sds_retain(value->as.str_sds);
    return (char *)value->as.str_sds;
  }
  return hey_sds_new(hey_string_value_data(value), hey_string_value_length(value));
#else
  return hey_str_to_sds(&value->as.str);
#endif
}

/* SDS -> box: the box shares the header (retain); its length is the header's, so embedded NUL survives. */
HeyValue hey_sds_to_value(const char *data) {
  HeyStringBacking *header = hey_sds_header(data);
  return hey_string_from_backing(header, 0, header->length, 1);
}

HeyValue hey_string(const char *value) {
  return hey_string_from_range(value ? value : "", value ? strlen(value) : 0);
}

/* COPY A LENGTH-DELIMITED RUN THAT IS NOT NUL-TERMINATED.
 *
 * hey_string_backing_new_owned has always taken (pointer, length) and NUL-terminated the copy it
 * makes; only hey_string's C-string signature hid that. A caller holding a run inside a larger
 * buffer -- a byte range, a slice of a mapped file -- therefore had to malloc a NUL-terminated
 * temporary and copy into it FIRST, purely so hey_string could copy it a SECOND time and free the
 * temporary. This is that same backing, reached directly: one allocation, one copy. */
HeyValue hey_string_from_range(const char *text, size_t length) {
  return hey_string_from_str_owned(hey_str_from_bytes(text ? text : "", text ? length : 0));
}

/* Adopt `owned` (malloc'd, NUL-terminated at [length]) without copying it. */
HEY_RT_INTERNAL HeyValue hey_string_take(char *owned, size_t length) {
  if (!owned) return hey_string("");
  HeyValue result = hey_string_from_range(owned, length);
  free(owned);
  return result;
}

HEY_RT_INTERNAL HeyBytesBacking *hey_bytes_backing_new_uninit(size_t length) {
  HeyBytesBacking *backing = (HeyBytesBacking *)hey_xmalloc(sizeof(HeyBytesBacking));
  atomic_init(&backing->refs, 1);
  backing->base = length ? (unsigned char *)hey_xmalloc(length) : NULL;
  backing->length = length;
  backing->mapped = 0;
  return backing;
}

HEY_RT_INTERNAL HeyBytesBacking *hey_bytes_backing_new_owned(const unsigned char *data, size_t length) {
  HeyBytesBacking *backing = (HeyBytesBacking *)hey_xmalloc(sizeof(HeyBytesBacking));
  atomic_init(&backing->refs, 1);
  backing->base = length ? (unsigned char *)hey_xmalloc(length) : NULL;
  backing->length = length;
  backing->mapped = 0;
  if (length && data) memcpy(backing->base, data, length);
  return backing;
}

HEY_RT_INTERNAL HeyBytesBacking *hey_bytes_backing_new_mapped(unsigned char *base, size_t length) {
  HeyBytesBacking *backing = (HeyBytesBacking *)hey_xmalloc(sizeof(HeyBytesBacking));
  atomic_init(&backing->refs, 1);
  backing->base = base;
  backing->length = length;
  backing->mapped = 1;
  return backing;
}

static void hey_bytes_backing_retain(HeyBytesBacking *backing) {
  if (backing) atomic_fetch_add_explicit(&backing->refs, 1, memory_order_relaxed);
}

HEY_RT_INTERNAL void hey_bytes_backing_release(HeyBytesBacking *backing) {
  if (!backing) return;
  if (atomic_fetch_sub_explicit(&backing->refs, 1, memory_order_acq_rel) != 1) return;
  if (backing->mapped) {
    if (backing->base && backing->length) munmap(backing->base, backing->length);
  } else {
    free(backing->base);
  }
  free(backing);
}

HEY_RT_INTERNAL HeyValue hey_bytes_from_backing(HeyBytesBacking *backing, size_t offset, size_t length, int retain) {
  HeyValue result = {0};
  result.kind = HEY_BYTES;
  if (!backing) {
#ifdef HEY_VALUE_LAYOUT_COMPACT16
    result.as.bytes_box = NULL;
#else
    result.as.bytes_value.data = NULL;
    result.as.bytes_value.length = 0;
    result.as.bytes_value.backing = NULL;
#endif
    return result;
  }
  if (offset > backing->length) offset = backing->length;
  if (length > backing->length - offset) length = backing->length - offset;
  if (retain) hey_bytes_backing_retain(backing);
#ifdef HEY_VALUE_LAYOUT_COMPACT16
  result.as.bytes_box = hey_compact_bytes_new(backing->base ? backing->base + offset : NULL, length, backing);
#else
  result.as.bytes_value.data = backing->base ? backing->base + offset : NULL;
  result.as.bytes_value.length = length;
  result.as.bytes_value.backing = backing;
#endif
  hey_alloc_count(HEY_SHARD_BYTES_VALUES);
  return result;
}

HeyValue hey_bytes_from_parts(const unsigned char *data, size_t length) {
  HeyBytesBacking *backing = hey_bytes_backing_new_owned(data, length);
  return hey_bytes_from_backing(backing, 0, length, 0);
}

HeyValue hey_bytes_view(HeyValue bytes, size_t offset, size_t length) {
  if (bytes.kind != HEY_BYTES) {
    hey_runtime_error("bytes view expects bytes");
    hey_value_release(bytes);
    return hey_nil();
  }
  size_t blen = hey_bytes_value_length(&bytes);
  unsigned char *bdata = hey_bytes_value_data(&bytes);
  HeyBytesBacking *bback = hey_bytes_value_backing(&bytes);
  if (offset > blen) offset = blen;
  if (length > blen - offset) length = blen - offset;
  size_t backing_offset = 0;
  if (bback && bback->base && bdata) {
    backing_offset = (size_t)(bdata - bback->base);
  }
  HeyValue result = hey_bytes_from_backing(bback, backing_offset + offset, length, 1);
  hey_value_release(bytes);
  return result;
}

HeyValue hey_bytes_from_hex_cstr(const char *hex) {
  if (!hex) hex = "";
  size_t len = strlen(hex);
  if (len % 2 != 0) {
    hey_runtime_error("from_hex expects an even number of hex digits");
    return hey_nil();
  }
  unsigned char *data = len ? (unsigned char *)hey_xmalloc(len / 2) : NULL;
  for (size_t i = 0; i < len; i += 2) {
    int hi = hey_hex_nibble(hex[i]);
    int lo = hey_hex_nibble(hex[i + 1]);
    if (hi < 0 || lo < 0) {
      free(data);
      hey_runtime_error("from_hex expects hexadecimal text");
      return hey_nil();
    }
    data[i / 2] = (unsigned char)((hi << 4) | lo);
  }
  HeyValue result = hey_bytes_from_parts(data, len / 2);
  free(data);
  return result;
}

HeyValue hey_int(long value) {
  HeyValue result = {0};
  result.kind = HEY_INT;
  result.as.int_value = value;
  return result;
}

/* Floats are always finite (docket C1, Erlang's badarith): every Float the runtime builds passes through here, so an
 * operation or conversion that would produce infinity or NaN fails fast at the first place the value exists. */
HeyValue hey_float(double value) {
  if (!isfinite(value)) hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "a Float operation produced infinity or NaN; Hey Floats are always finite");
  HeyValue result = {0};
  result.kind = HEY_FLOAT;
  result.as.float_value = value;
  return result;
}

HeyValue hey_bool(int value) {
  HeyValue result = {0};
  result.kind = HEY_BOOL;
  result.as.bool_value = value ? 1 : 0;
  return result;
}

HeyValue hey_stop_value(void) {
  HeyValue result = {0};
  result.kind = HEY_STOP;
  result.as.int_value = 0;
  return result;
}
#endif /* HEY_RT_IN_CORE */

#if HEY_RT_IN_CONTAINERS
/* One piece of a split: through the text's backing, so a piece that ends where the text ends (the last one) is a
 * suffix view of the same text, retained rather than copied; any other piece is copied, as
 * hey_string_from_backing decides for every window. */
static void hey_split_append_piece(HeyJsonArray *array, const HeyValue *text, size_t offset, size_t length) {
  HeyStr text_s = hey_value_to_heystr_borrowed(text);
  HeyStr piece = hey_str_slice(&text_s, offset, length);
  hey_json_array_append_take(array, hey_string_from_str_owned(hey_str_to_owned(&piece)));
}

HEY_RT_INTERNAL void hey_array_append_cstr_range(HeyJsonArray *array, const char *start, size_t len) {
  hey_json_array_append_take(array, hey_string_from_range(start, len));
}

HeyValue hey_split_builtin(HeyValue text, HeyValue separator) {
  if (text.kind != HEY_STRING || separator.kind != HEY_STRING) {
    hey_value_release(text);
    hey_value_release(separator);
    hey_runtime_error("split expects string, string");
    return hey_json_empty_array();
  }
  HeyJsonArray *array = hey_json_array_new();
  const char *haystack = hey_string_value_data(&text) ? hey_string_value_data(&text) : "";
  const char *sep = hey_string_value_data(&separator) ? hey_string_value_data(&separator) : "";
  size_t hay_len = hey_string_value_length(&text), sep_len = hey_string_value_length(&separator);
  if (sep_len == 0) {
    for (size_t i = 0; i < hay_len; i++) hey_array_append_cstr_range(array, haystack + i, 1);
  } else {
    size_t offset = 0;
    long match;
    while ((match = hey_find_bytes((const unsigned char *)haystack + offset, hay_len - offset,
                                   (const unsigned char *)sep, sep_len)) >= 0) {
      hey_split_append_piece(array, &text, offset, (size_t)match);
      offset += (size_t)match + sep_len;
    }
    hey_split_append_piece(array, &text, offset, hay_len - offset);
  }
  hey_value_release(text);
  hey_value_release(separator);
  return hey_json_array_value_take(array);
}

/* Length-bounded substring search. A long haystack is searched Boyer-Moore-Horspool style (a mismatch on
 * the window's last byte skips ahead by up to the needle length); a short one jumps between candidate first
 * bytes with memchr. Calling memcmp at every byte position made `find` over a large text tens of times slower
 * than the strstr it replaced. */
HEY_RT_INTERNAL long hey_find_bytes(const unsigned char *haystack, size_t hay_len, const unsigned char *needle, size_t needle_len) {
  if (needle_len == 0) return 0;
  if (needle_len > hay_len) return -1;
  size_t last = needle_len - 1;
  if (needle_len < 3 || hay_len < 256) {
    const unsigned char *at = haystack;
    const unsigned char *stop = haystack + (hay_len - needle_len) + 1;
    while (at < stop) {
      at = (const unsigned char *)memchr(at, needle[0], (size_t)(stop - at));
      if (!at) return -1;
      if (at[last] == needle[last] && memcmp(at, needle, last) == 0) return (long)(at - haystack);
      at++;
    }
    return -1;
  }
  size_t skip[256];
  for (size_t c = 0; c < 256; c++) skip[c] = needle_len;
  for (size_t i = 0; i < last; i++) skip[needle[i]] = last - i;
  for (size_t i = 0; i + needle_len <= hay_len; i += skip[haystack[i + last]]) {
    if (haystack[i + last] == needle[last] && memcmp(haystack + i, needle, last) == 0) return (long)i;
  }
  return -1;
}

/* R5b: read through `*_view` and release the ORIGINAL handle -- releasing the view frees the node's own field storage. */
/* Text search and byte-read checks are pure: each answers its result and, on a rejected operand, the
 * diagnostic it would raise, without publishing it. A consuming entry retires its owned operands first and
 * then raises, so a recovering caller unwinds with nothing live; a borrowed entry raises at once. */
static long hey_text_check_raise(long result, const char *diagnostic) {
  if (diagnostic) hey_runtime_error(diagnostic);
  return result;
}

/* T2: the only list of find's kind rules; every lane raises through it, so do not copy this dispatch into an LLVM helper. */
static long hey_find_check(HeyValue text, HeyValue needle, const char **diagnostic) {
  HeyValue text_view = text;
  HeyValue needle_view = needle;
  if (text_view.kind == HEY_STRING && needle_view.kind == HEY_STRING) {
    return hey_find_bytes((const unsigned char *)hey_string_value_data(&text_view), hey_string_length(&text_view),
                          (const unsigned char *)hey_string_value_data(&needle_view), hey_string_length(&needle_view));
  }
  if (text_view.kind == HEY_BYTES && needle_view.kind == HEY_BYTES) {
    return hey_find_bytes(hey_bytes_value_data(&text_view), hey_bytes_value_length(&text_view), hey_bytes_value_data(&needle_view), hey_bytes_value_length(&needle_view));
  }
  *diagnostic = "find expects string/string or bytes/bytes";
  return -1;
}

static long hey_find_raw(HeyValue text, HeyValue needle) {
  const char *diagnostic = NULL;
  long index = hey_find_check(text, needle, &diagnostic);
  return hey_text_check_raise(index, diagnostic);
}

/* T2: type-tagged `find` for the compiled lanes; nothing is cloned, retained or released. */
long hey_llvm_value_find_i64(HeyValue *text, HeyValue *needle) {
  return hey_find_raw(text ? *text : hey_nil(), needle ? *needle : hey_nil());
}

/* The tag check is shared by the consuming interpreter entry and the borrowed
 * LLVM ABI. A raw cstr contract cannot describe a dynamic Hey operand: converting
 * it first would make starts_with(123, "1") silently succeed. */
static long hey_starts_with_check(HeyValue text, HeyValue prefix, const char **diagnostic) {
  HeyValue text_view = text;
  HeyValue prefix_view = prefix;
  if (text_view.kind != HEY_STRING || prefix_view.kind != HEY_STRING) {
    *diagnostic = "starts_with expects string, string";
    return 0;
  }
  const char *haystack = hey_string_value_data(&text_view);
  const char *needle = hey_string_value_data(&prefix_view);
  size_t hlen = hey_string_length(&text_view), nlen = hey_string_length(&prefix_view);
  return nlen <= hlen && (nlen == 0 || memcmp(haystack, needle, nlen) == 0);
}

static long hey_ends_with_check(HeyValue text, HeyValue suffix, const char **diagnostic) {
  HeyValue text_view = text;
  HeyValue suffix_view = suffix;
  if (text_view.kind != HEY_STRING || suffix_view.kind != HEY_STRING) {
    *diagnostic = "ends_with expects string, string";
    return 0;
  }
  const char *haystack = hey_string_value_data(&text_view);
  const char *needle = hey_string_value_data(&suffix_view);
  size_t hlen = hey_string_length(&text_view), nlen = hey_string_length(&suffix_view);
  return nlen <= hlen && (nlen == 0 || memcmp(haystack + hlen - nlen, needle, nlen) == 0);
}

/* Borrow both boxes and their payloads; no allocation, retain or release. */
long hey_llvm_value_starts_with_i64(HeyValue *text, HeyValue *prefix) {
  const char *diagnostic = NULL;
  long ok = hey_starts_with_check(text ? *text : hey_nil(), prefix ? *prefix : hey_nil(), &diagnostic);
  return hey_text_check_raise(ok, diagnostic);
}
long hey_llvm_value_ends_with_i64(HeyValue *text, HeyValue *suffix) {
  const char *diagnostic = NULL;
  long ok = hey_ends_with_check(text ? *text : hey_nil(), suffix ? *suffix : hey_nil(), &diagnostic);
  return hey_text_check_raise(ok, diagnostic);
}

/* TEXT BYTE READS. Text.byte_at(text, i) answers the byte at offset i as an Int from 0 to 255, and
 * Text.starts_with_at?(text, prefix, i) answers whether prefix occurs at offset i. Offsets are byte offsets,
 * exactly as for slice and len, so byte_at answers a RAW BYTE: a non-ASCII character, encoded in UTF-8, answers
 * one of its encoding bytes (each 128 to 255), never a code point. Neither allocates, retains or releases.
 * An offset outside the text fails at once (byte_at needs 0 <= i < len(text); starts_with_at? needs
 * 0 <= i <= len(text)), while a prefix that runs past the end simply answers false. Every lane reaches these
 * same two cores. Every operand's length is the one it stores (hey_string_length). */
static long hey_text_byte_at_check(const char *text, size_t length, long index, const char **diagnostic) {
  if (index < 0 || (size_t)index >= length) {
    *diagnostic = "Text.byte_at index out of range";
    return 0;
  }
  return (long)(unsigned char)text[index];
}

static long hey_text_starts_with_at_check(const char *text, size_t length, const char *prefix, size_t prefix_length, long index, const char **diagnostic) {
  if (index < 0 || (size_t)index > length) {
    *diagnostic = "Text.starts_with_at? index out of range";
    return 0;
  }
  const char *at = text + index;
  const char *p = prefix ? prefix : "";
  size_t room = length - (size_t)index;
  size_t i = 0;
  for (; i < prefix_length; i++) {
    if (i >= room || at[i] != p[i]) return 0;
  }
  return 1;
}


/* The String operand of a boxed entry, or NULL with the diagnostic set when it is not a String. */
static const char *hey_text_operand(const HeyValue *value, size_t *length, const char *rejected, const char **diagnostic) {
  const HeyValue *view = value;
  if (!view || view->kind != HEY_STRING) {
    *diagnostic = rejected;
    return NULL;
  }
  *length = hey_string_length(view);
  return hey_string_value_data(view);
}

static long hey_text_byte_at_boxed_check(HeyValue text, HeyValue index, const char **diagnostic) {
  size_t length = 0;
  const char *t = hey_text_operand(&text, &length, "Text.byte_at expects a string", diagnostic);
  if (!t) return 0;
  if (index.kind != HEY_INT) {
    *diagnostic = "Text.byte_at expects an integer index";
    return 0;
  }
  return hey_text_byte_at_check(t, length, index.as.int_value, diagnostic);
}

static long hey_text_starts_with_at_boxed_check(HeyValue text, HeyValue prefix, HeyValue index, const char **diagnostic) {
  size_t length = 0, prefix_length = 0;
  const char *t = hey_text_operand(&text, &length, "Text.starts_with_at? expects a string", diagnostic);
  if (!t) return 0;
  const char *p = hey_text_operand(&prefix, &prefix_length, "Text.starts_with_at? expects a string", diagnostic);
  if (!p) return 0;
  if (index.kind != HEY_INT) {
    *diagnostic = "Text.starts_with_at? expects an integer index";
    return 0;
  }
  return hey_text_starts_with_at_check(t, length, p, prefix_length, index.as.int_value, diagnostic);
}

static long hey_text_byte_at_raw(HeyValue text, HeyValue index) {
  const char *diagnostic = NULL;
  long byte = hey_text_byte_at_boxed_check(text, index, &diagnostic);
  return hey_text_check_raise(byte, diagnostic);
}

static long hey_text_starts_with_at_raw(HeyValue text, HeyValue prefix, HeyValue index) {
  const char *diagnostic = NULL;
  long ok = hey_text_starts_with_at_boxed_check(text, prefix, index, &diagnostic);
  return hey_text_check_raise(ok, diagnostic);
}

/* LLVM entries: the boxed declaration borrows its boxes; the representation alternatives take a str binding
 * as a borrowed raw String in the same slot. */
long hey_llvm_text_byte_at_boxed_i64(HeyValue *text, HeyValue *index) {
  return hey_text_byte_at_raw(text ? *text : hey_nil(), index ? *index : hey_nil());
}

int64_t hey_llvm_text_byte_at_str_i64(const HeyStr *text, int64_t index) {
  const char *data = text ? hey_str_data(text) : "";
  size_t length = text ? hey_str_length(text) : 0u;
  if (__builtin_expect(index >= 0 && (size_t)index < length, 1)) {
    return (int64_t)(unsigned char)data[(size_t)index];
  }
  const char *diagnostic = NULL;
  long byte = hey_text_byte_at_check(data, length, (long)index, &diagnostic);
  return (int64_t)hey_text_check_raise(byte, diagnostic);
}

int64_t hey_llvm_text_byte_at_value_i64(HeyValue *text, int64_t index) {
  if (__builtin_expect(text != NULL && text->kind == HEY_STRING, 1)) {
    size_t length = hey_string_length(text);
    if (__builtin_expect(index >= 0 && (size_t)index < length, 1)) {
      return (int64_t)(unsigned char)hey_string_value_data(text)[(size_t)index];
    }
  }
  const char *diagnostic = NULL;
  size_t length = 0;
  const char *t = hey_text_operand(text, &length, "Text.byte_at expects a string", &diagnostic);
  if (!t) return (int64_t)hey_text_check_raise(0, diagnostic);
  long byte = hey_text_byte_at_check(t, length, (long)index, &diagnostic);
  return (int64_t)hey_text_check_raise(byte, diagnostic);
}

long hey_llvm_text_starts_with_at_boxed_i64(HeyValue *text, HeyValue *prefix, HeyValue *index) {
  return hey_text_starts_with_at_raw(text ? *text : hey_nil(), prefix ? *prefix : hey_nil(), index ? *index : hey_nil());
}

int64_t hey_llvm_text_starts_with_at_str_i64(const HeyStr *text, const HeyStr *prefix, int64_t index) {
  const char *t = text ? hey_str_data(text) : "";
  size_t tlen = text ? hey_str_length(text) : 0u;
  const char *p = prefix ? hey_str_data(prefix) : "";
  size_t plen = prefix ? hey_str_length(prefix) : 0u;
  const char *diagnostic = NULL;
  long ok = hey_text_starts_with_at_check(t, tlen, p, plen, (long)index, &diagnostic);
  return (int64_t)hey_text_check_raise(ok, diagnostic);
}

int64_t hey_llvm_text_find_byte_below_or2_str_i64(const HeyStr *text, int64_t start, int64_t below, int64_t b1, int64_t b2) {
  if (!text) return -1;
  size_t len = hey_str_length(text);
  if (start < 0) start = 0;
  size_t i = (size_t)start;
  if (i >= len) return -1;
  const unsigned char *p = (const unsigned char *)hey_str_data(text);
  unsigned char lim = (below <= 0) ? 0u : (below > 255 ? 255u : (unsigned char)below);
  int has_lim = (below > 0);
  unsigned char c1 = (b1 >= 0 && b1 <= 255) ? (unsigned char)b1 : 0u;
  int has_b1 = (b1 >= 0 && b1 <= 255);
  unsigned char c2 = (b2 >= 0 && b2 <= 255) ? (unsigned char)b2 : 0u;
  int has_b2 = (b2 >= 0 && b2 <= 255);
#if defined(__ARM_NEON) && defined(__aarch64__)
  if (has_lim && has_b1 && has_b2 && below <= 255) {
    uint8x16_t vlim = vdupq_n_u8(lim);
    uint8x16_t vc1 = vdupq_n_u8(c1);
    uint8x16_t vc2 = vdupq_n_u8(c2);
    while (i + 16u <= len) {
      uint8x16_t v = vld1q_u8(p + i);
      uint8x16_t m = vorrq_u8(vcltq_u8(v, vlim), vorrq_u8(vceqq_u8(v, vc1), vceqq_u8(v, vc2)));
      if (vmaxvq_u8(m) != 0) {
        for (size_t k = 0; k < 16u; k++) {
          unsigned char ch = p[i + k];
          if (ch < lim || ch == c1 || ch == c2) return (int64_t)(i + k);
        }
      }
      i += 16u;
    }
  }
#endif
  if (has_lim && has_b1 && has_b2 && below <= 255) {
    for (; i < len; i++) {
      unsigned char ch = p[i];
      if (ch < lim || ch == c1 || ch == c2) return (int64_t)i;
    }
    return -1;
  }
  for (; i < len; i++) {
    unsigned char ch = p[i];
    if ((has_lim && (int64_t)ch < below) || (has_b1 && ch == c1) || (has_b2 && ch == c2)) return (int64_t)i;
  }
  return -1;
}

int64_t hey_llvm_text_find_byte_in_set_str_i64(const HeyStr *text, int64_t start, const HeyStr *set) {
  if (!text || !set) return -1;
  size_t len = hey_str_length(text);
  size_t slen = hey_str_length(set);
  if (slen == 0u) return -1;
  if (start < 0) start = 0;
  size_t i = (size_t)start;
  if (i >= len) return -1;
  uint64_t mask[4] = {0u, 0u, 0u, 0u};
  const unsigned char *sp = (const unsigned char *)hey_str_data(set);
  for (size_t k = 0; k < slen; k++) {
    unsigned char b = sp[k];
    mask[b >> 6] |= (1ULL << (b & 63u));
  }
  const unsigned char *p = (const unsigned char *)hey_str_data(text);
  for (; i < len; i++) {
    unsigned char ch = p[i];
    if ((mask[ch >> 6] >> (ch & 63u)) & 1ULL) return (int64_t)i;
  }
  return -1;
}



HeyValue hey_parse_int_builtin(HeyValue text) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&text};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  long out = 0;
  if (text.kind != HEY_STRING) {
    hey_value_release(text); text = hey_nil();
    hey_runtime_error("parse_int expects a string");
    { HeyValue returned = hey_int(0); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  /* The whole counted text must be the token: an interior NUL is invalid text, as for Text.int_token?. */
  int parsed = 0;
  if (!memchr(hey_string_value_data(&text), 0, hey_string_length(&text))) {
    HeyCstrLease lease;
    const char *token = hey_cstr_lease_take(&lease, &text, "integer text");
    if (token) {
      parsed = hey_text_parse_i64_cstr(token, &out);
      hey_cstr_lease_close(&lease);
    }
  }
  hey_value_release(text); text = hey_nil();
  if (parsed == 0) hey_runtime_fail(HEY_FAILURE_CONVERSION, "parse_int found invalid integer text");
  if (parsed < 0) hey_runtime_fail(HEY_FAILURE_CONVERSION, "parse_int found an integer outside the 64-bit range");
  { HeyValue returned = hey_int(parsed == 1 ? out : 0); hey_frame_cleanup_pop(&owned_frame); return returned; }
}

/* Strict text to Int (docket C2): the whole text is an integer in the base, or the conversion fails fast naming the
 * text. The result is exact: a big Int when it does not fit i64. */
HEY_RT_INTERNAL HeyValue hey_text_to_int_strict(const char *data, size_t length, int base) {
  HeyValue out;
  if (data && hey_bigint_parse_radix(data, length, base, &out)) return out;
  char message[160];
  int shown = length > 60 ? 60 : (int)length;
  snprintf(message, sizeof(message), "\"%.*s%s\" is not an integer; use Text.parse_int for text that may not be one",
           shown, data ? data : "", length > 60 ? "..." : "");
  hey_runtime_fail(HEY_FAILURE_CONVERSION, message);
  return hey_int(0);
}

/* The same conversion where compiled code needs an i64: a big result fails fast rather than wrapping. */
HEY_RT_INTERNAL long hey_text_to_i64_strict(const char *data, size_t length, int base) {
  HeyValue out = hey_text_to_int_strict(data, length, base);
  if (out.kind == HEY_BIGINT) {
    hey_value_release(out);
    hey_runtime_error("integer does not fit in 64 bits where a 64-bit integer is required");
    return 0;
  }
  return out.as.int_value;
}

/* Doctrine 6b `to_i`: identity for Ints, truncation toward zero for Floats (exact, so a large Float gives a big Int),
 * 0/1 for Bools, and strict text (C2). */
HeyValue hey_to_i_builtin(HeyValue value) {
  void *owned_slots[] = {&value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  HeyValue result;
  if (value.kind == HEY_INT || value.kind == HEY_BIGINT) {
    result = value; value = hey_nil();
  } else if (value.kind == HEY_FLOAT) {
    result = hey_int_from_double_trunc(value.as.float_value);
  } else if (value.kind == HEY_STRING) {
    result = hey_text_to_int_strict(hey_string_value_data(&value), hey_string_length(&value), 10);
  } else if (value.kind == HEY_BOOL) {
    result = hey_int(value.as.bool_value ? 1 : 0);
  } else {
    hey_value_release(value); value = hey_nil();
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "Int() expects an integer, float, boolean, or numeric string");
    hey_frame_cleanup_pop(&owned_frame);
    return hey_int(0);
  }
  hey_value_release(value); value = hey_nil();
  hey_frame_cleanup_pop(&owned_frame);
  return result;
}

/* The one nil-returning parse (C2): an Int for integer text, nil for anything else. Untrusted input goes here. */
HeyValue hey_int_parse_builtin(HeyValue text) {
  HeyValue out = hey_nil();
  if (text.kind == HEY_STRING && hey_bigint_parse_radix(hey_string_value_data(&text), hey_string_length(&text), 10, &out)) {
    hey_value_release(text);
    return out;
  }
  hey_value_release(text);
  return hey_nil();
}

/* The Float twin: a finite Float for decimal number text, nil for anything else (including text beyond the range). */
HeyValue hey_float_parse_builtin(HeyValue text) {
  double out = 0.0;
  int ok = text.kind == HEY_STRING && hey_float_parse_text(hey_string_value_data(&text), hey_string_length(&text), &out);
  hey_value_release(text);
  return ok ? hey_float(out) : hey_nil();
}

HeyValue hey_to_i_base_builtin(HeyValue value, HeyValue base_value) {
  if (base_value.kind != HEY_INT || (base_value.as.int_value != 0 &&
      (base_value.as.int_value < 2 || base_value.as.int_value > 36))) {
    hey_value_release(value);
    hey_value_release(base_value);
    hey_runtime_error("to_i base must be 0 or an integer between 2 and 36");
    return hey_int(0);
  }
  if (value.kind != HEY_STRING) {
    hey_value_release(value);
    hey_value_release(base_value);
    hey_runtime_error("to_i with a base expects a string");
    return hey_int(0);
  }
  HeyValue result = hey_text_to_int_strict(hey_string_value_data(&value), hey_string_length(&value), (int)base_value.as.int_value);
  hey_value_release(value);
  hey_value_release(base_value);
  return result;
}

/* Doctrine 6b `to_s`: the value's display string, identity for strings. */
HeyValue hey_to_s_builtin(HeyValue value) {
  void *owned_slots[] = {&value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (value.kind == HEY_STRING) { hey_frame_cleanup_pop(&owned_frame); return value; }
  char *text = hey_value_to_owned_cstr(value);
  HeyValue out = hey_string(text ? text : "");
  free(text);
  hey_value_release(value); value = hey_nil();
  hey_frame_cleanup_pop(&owned_frame);
  return out;
}

/* Doctrine 6b numeric conversion, with C2's strict counted-text rule. Keep the
 * owned input registered across parsing, BigInt widening and finite checks. */
HeyValue hey_to_f_builtin(HeyValue value) {
  void *owned_slots[] = {&value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  double out = 0.0;
  if (value.kind == HEY_FLOAT) out = value.as.float_value;
  else if (value.kind == HEY_INT) out = (double)value.as.int_value;
  else if (value.kind == HEY_BIGINT) hey_bigint_to_double(value.as.bigint_value, &out);
  else if (value.kind == HEY_BOOL) out = value.as.bool_value ? 1.0 : 0.0;
  else if (value.kind == HEY_STRING) {
    if (!hey_float_parse_text(hey_string_value_data(&value), hey_string_length(&value), &out)) {
      char message[160];
      size_t length = hey_string_length(&value);
      int shown = length > 60 ? 60 : (int)length;
      snprintf(message, sizeof(message), "\"%.*s%s\" is not a finite number; use Text.parse_float for text that may not be one",
               shown, hey_string_value_data(&value), length > 60 ? "..." : "");
      hey_value_release(value); value = hey_nil();
      hey_runtime_fail(HEY_FAILURE_CONVERSION, message);
      hey_frame_cleanup_pop(&owned_frame);
      return hey_float(0.0);
    }
  } else {
    hey_value_release(value); value = hey_nil();
    hey_runtime_fail(HEY_FAILURE_CONVERSION, "Float() expects a number, boolean, or numeric string");
    hey_frame_cleanup_pop(&owned_frame);
    return hey_float(0.0);
  }
  hey_value_release(value); value = hey_nil();
  HeyValue result = hey_float(out);
  hey_frame_cleanup_pop(&owned_frame);
  return result;
}

HeyValue hey_parse_fixed_builtin(HeyValue text, HeyValue scale_value) {
  if (text.kind != HEY_STRING || scale_value.kind != HEY_INT || scale_value.as.int_value < 0 || scale_value.as.int_value > 9) {
    hey_value_release(text);
    hey_value_release(scale_value);
    hey_runtime_error("parse_fixed expects string, non-negative integer scale <= 9");
    return hey_int(0);
  }
  const char *p = hey_string_value_data(&text);
  const char *end = p + hey_string_length(&text);
  while (p < end && isspace((unsigned char)*p)) p++;
  int negative = 0;
  if (p < end && *p == '-') { negative = 1; p++; }
  else if (p < end && *p == '+') p++;
  unsigned long whole = 0;
  int saw_digit = 0, whole_fits = 1;
  while (p < end && *p >= '0' && *p <= '9') {
    saw_digit = 1;
    if (whole_fits) whole_fits = hey_fixed_digit_push(&whole, (unsigned long)(*p - '0'));
    p++;
  }
  long scale = scale_value.as.int_value;
  unsigned long factor = 1;
  for (long i = 0; i < scale; i++) factor *= 10;
  unsigned long frac = 0;
  long digits = 0;
  int excess = 0;
  if (p < end && *p == '.') {
    p++;
    while (p < end && *p >= '0' && *p <= '9') {
      if (digits >= scale) { excess = 1; break; }
      frac = frac * 10 + (unsigned long)(*p - '0');
      digits++;
      p++;
    }
  }
  while (digits < scale) { frac *= 10; digits++; }
  while (p < end && isspace((unsigned char)*p)) p++;
  int invalid = !saw_digit || p != end;
  long out = 0;
  int fits = whole_fits && hey_fixed_compose(whole, factor, frac, negative, &out);
  /* Retire both owners, then raise in scan order; a range failure is reported only for text that is otherwise valid. */
  hey_value_release(text);
  hey_value_release(scale_value);
  if (excess) hey_runtime_error("parse_fixed has too many fractional digits for scale");
  if (invalid) hey_runtime_fail(HEY_FAILURE_CONVERSION, "parse_fixed found invalid fixed-point text");
  if (!fits && !excess && !invalid) hey_runtime_fail(HEY_FAILURE_CONVERSION, "parse_fixed found a value outside the 64-bit range");
  return hey_int(out);
}

HeyValue hey_div_builtin(HeyValue left, HeyValue right) {
  void *owned_slots[] = {&left, &right};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!hey_value_is_int(left) || !hey_value_is_int(right)) {
    hey_runtime_error("div expects two integers");
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_int(0));
  }
  if (hey_int_compare_any(right, hey_int(0)) == 0) {
    hey_runtime_fail(HEY_FAILURE_ARITHMETIC, "div by zero");
    return hey_owned_binary_finish(&owned_frame, &left, &right, hey_int(0));
  }
  /* Integer division has one arithmetic owner: exact truncation over both
   * canonical Int forms, including LONG_MIN / -1 promotion. */
  return hey_owned_binary_finish(&owned_frame, &left, &right,
      hey_div_op(hey_owned_binary_take(&left), hey_owned_binary_take(&right)));
}

HeyValue hey_format_fixed_builtin(HeyValue value, HeyValue scale_value) {
  if (value.kind != HEY_INT || scale_value.kind != HEY_INT || scale_value.as.int_value < 0 || scale_value.as.int_value > 9) {
    hey_runtime_error("format_fixed expects integer value and scale 0..9");
    hey_value_release(value);
    hey_value_release(scale_value);
    return hey_string("");
  }
  long raw = value.as.int_value;
  long scale = scale_value.as.int_value;
  hey_value_release(value);
  hey_value_release(scale_value);
  long factor = 1;
  for (long i = 0; i < scale; i++) factor *= 10;
  int negative = raw < 0;
  unsigned long abs_raw = negative ? (unsigned long)(-raw) : (unsigned long)raw;
  unsigned long whole = factor ? abs_raw / (unsigned long)factor : abs_raw;
  unsigned long frac = factor ? abs_raw % (unsigned long)factor : 0;
  char buf[128];
  if (scale == 0) {
    snprintf(buf, sizeof(buf), "%s%lu", negative ? "-" : "", whole);
  } else {
    char frac_buf[32];
    snprintf(frac_buf, sizeof(frac_buf), "%0*lu", (int)scale, frac);
    snprintf(buf, sizeof(buf), "%s%lu.%s", negative ? "-" : "", whole, frac_buf);
  }
  return hey_string(buf);
}


/* The `debug_crash` / `debug_fail_at` rows: the same calls the runtime diagnostic builtins make, boxed like every other
 * row so the declared result kind is a value kind. Both builtins exit the process, so the returned nil is never observed. */
HeyValue *hey_llvm_debug_crash_value(HeyValue *diagnostic) {
  hey_fail_diagnostic(diagnostic ? hey_value_clone(*diagnostic) : hey_nil());
  return hey_llvm_box_value(hey_nil());
}

/* Canonical ABI borrows opaque tagged metadata and message; the existing
 * consuming builtin owns defaults, display bytes, and pre-jump cleanup. */
HeyValue *hey_llvm_debug_fail_at_borrowed_value(HeyValue *file, long line, long column, HeyValue *function_name, HeyValue *message) {
  return hey_llvm_box_value(hey_debug_fail_at_builtin(
    file ? hey_value_clone(*file) : hey_nil(), hey_int(line), hey_int(column),
    function_name ? hey_value_clone(*function_name) : hey_nil(),
    message ? hey_value_clone(*message) : hey_nil()));
}

/* Encoding labels are ASCII, so they fold ASCII letters only. This used to call tolower(), a locale
 * lookup per character, twice per character, on every text(bytes, encoding) and Bytes.decode call. */
static inline unsigned char hey_ascii_lower(unsigned char c) {
  return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static int hey_string_equals_ci(const char *left, const char *right) {
  if (!left || !right) return 0;
  while (*left && *right) {
    if (hey_ascii_lower((unsigned char)*left) != hey_ascii_lower((unsigned char)*right)) return 0;
    left++;
    right++;
  }
  return *left == '\0' && *right == '\0';
}

static int hey_encoding_is_utf8(const char *encoding) {
  if (encoding && strcmp(encoding, "utf-8") == 0) return 1;
  return hey_string_equals_ci(encoding, "utf-8") || hey_string_equals_ci(encoding, "utf8");
}

static int hey_encoding_is_ascii(const char *encoding) {
  return hey_string_equals_ci(encoding, "ascii") || hey_string_equals_ci(encoding, "us-ascii");
}

static char *hey_encoding_from_value(HeyValue encoding, const char *caller) {
  if (encoding.kind != HEY_STRING) {
    char message[128];
    snprintf(message, sizeof(message), "%s encoding must be a string", caller);
    hey_runtime_error(message);
    hey_value_release(encoding);
    return NULL;
  }
  char *result = hey_value_to_owned_cstr(encoding);
  hey_value_release(encoding);
  return result;
}

static int hey_bytes_are_ascii(const unsigned char *data, size_t length) {
  for (size_t i = 0; i < length; i++) {
    if (data[i] > 0x7f) return 0;
  }
  return 1;
}

/* HEY_FALSIFY_BYTES_FROM_INTS=1 drops the integer-array entry shape back to the pre-slice rejection (rc=70); read per call, compiled in unconditionally. */
static int hey_bytes_from_ints_falsified(void) {
  const char *flag = hey_test_hook_getenv("HEY_FALSIFY_BYTES_FROM_INTS");
  return flag && *flag && strcmp(flag, "0") != 0;
}

/* The integer-array entry shape is TAKEN only here, so the falsification hook has exactly one place to switch it off. */
static int hey_text_takes_int_array(HeyValue value) {
  return value.kind == HEY_ARRAY && !hey_bytes_from_ints_falsified();
}

/* Integer arrays normalize into the same HEY_BYTES payload (no second decoder); FAIL CLOSED on any non-integer or element outside 0..255 before any byte is handed on. */
static HeyValue hey_byte_sequence_from_int_array(HeyValue value, const char *caller) {
  if (value.kind != HEY_ARRAY) return value;
  HeyJsonArray *array = value.as.array_value;
  size_t count = array ? array->count : 0;
  unsigned char *data = count ? (unsigned char *)hey_xmalloc(count) : NULL;
  for (size_t i = 0; i < count; i++) {
    HeyValue element = hey_json_array_get_elem(array, i);
    char message[192];
    if (element.kind != HEY_INT) {
      snprintf(message, sizeof(message), "%s array element %zu is not an integer byte value", caller, i);
      free(data);
      hey_runtime_error(message);
      hey_value_release(value);
      return hey_nil();
    }
    if (element.as.int_value < 0 || element.as.int_value > 255) {
      snprintf(message, sizeof(message), "%s array element %zu is %ld, outside the byte range 0..255", caller, i, element.as.int_value);
      free(data);
      hey_runtime_error(message);
      hey_value_release(value);
      return hey_nil();
    }
    data[i] = (unsigned char)element.as.int_value;
  }
  HeyValue result = hey_bytes_from_parts(data, count);
  free(data);
  hey_value_release(value);
  return result;
}

HeyValue hey_bytes_builtin(HeyValue value) {
  if (value.kind == HEY_BYTES) return value;
  if (value.kind == HEY_STRING) {
    HeyValue result = hey_bytes_from_parts((const unsigned char *)hey_string_value_data(&value), hey_string_value_length(&value));
    hey_value_release(value);
    return result;
  }
  hey_runtime_error("bytes expects a string or bytes value");
  hey_value_release(value);
  return hey_nil();
}

/* The prelude declares `bytes(value, encoding = nil)` and `text(value, encoding = nil)`: an explicit nil
 * encoding is the default, exactly as if it were omitted, on every route. */
HeyValue hey_bytes_builtin2(HeyValue value, HeyValue encoding_value) {
  if (encoding_value.kind == HEY_NIL) return hey_bytes_builtin(value);
  if (!hey_cstr_value_require(encoding_value, "text encoding")) {
    hey_value_release(value); hey_value_release(encoding_value); return hey_nil();
  }
  char *encoding = hey_encoding_from_value(encoding_value, "bytes");
  if (!encoding) {
    hey_value_release(value);
    return hey_nil();
  }
  int utf8 = hey_encoding_is_utf8(encoding);
  int ascii = hey_encoding_is_ascii(encoding);
  free(encoding);
  if (!utf8 && !ascii) {
    hey_runtime_error("bytes only supports utf-8 and ascii encodings for now");
    hey_value_release(value);
    return hey_nil();
  }
  if (value.kind == HEY_BYTES) return value;
  if (value.kind != HEY_STRING) {
    hey_runtime_error("bytes expects a string or bytes value");
    hey_value_release(value);
    return hey_nil();
  }
  if (ascii && !hey_bytes_are_ascii((const unsigned char *)hey_string_value_data(&value), hey_string_value_length(&value))) {
    hey_runtime_error("bytes ascii encoding expects ASCII text");
    hey_value_release(value);
    return hey_nil();
  }
  return hey_bytes_builtin(value);
}

HeyValue hey_text_builtin(HeyValue value) {
  if (hey_text_takes_int_array(value)) {
    value = hey_byte_sequence_from_int_array(value, "text");
    if (value.kind != HEY_BYTES) return value; /* already reported, fail closed */
  }
  if (value.kind == HEY_STRING) return value;
  if (value.kind == HEY_BYTES) {
    if (!hey_bytes_are_utf8(hey_bytes_value_data(&value), hey_bytes_value_length(&value))) {
      hey_runtime_error("text expects UTF-8 bytes");
      hey_value_release(value);
      return hey_nil();
    }
    /* The decoded run goes straight into the string backing. The NUL-terminated temporary this used
     * to build first was a whole extra allocation and a whole extra copy of every decoded value. */
    HeyValue result = hey_string_from_range((const char *)hey_bytes_value_data(&value), hey_bytes_value_length(&value));
    hey_value_release(value);
    return result;
  }
  hey_runtime_error("text expects a string, a bytes value, or an array of byte values");
  hey_value_release(value);
  return hey_nil();
}

/* ONE BODY, TWO ENTRIES (standing rule 25). Everything below wants the encoding as a plain C string,
 * and that is what every caller already has or can get once. Splitting the C-string core out is what
 * lets the LLVM shim -- which holds the encoding literal's char* directly -- stop boxing it into a
 * HeyValue solely for hey_encoding_from_value to strdup it straight back out and free it. Those two
 * allocations were pure round-trip on EVERY `text(bytes, encoding)` / `Bytes.decode` call in the
 * compiled lane. hey_text_builtin2 keeps the HeyValue signature and its exact error behaviour. */
static HeyValue hey_text_builtin_encoded(HeyValue value, const char *encoding) {
  int utf8 = hey_encoding_is_utf8(encoding);
  int ascii = hey_encoding_is_ascii(encoding);
  if (!utf8 && !ascii) {
    hey_runtime_error("text only supports utf-8 and ascii encodings for now");
    hey_value_release(value);
    return hey_nil();
  }
  /* Normalize the integer-array entry shape FIRST so the ascii check and every hey_text_builtin check see identical bytes for either shape. */
  if (hey_text_takes_int_array(value)) {
    value = hey_byte_sequence_from_int_array(value, "text");
    if (value.kind != HEY_BYTES) return value; /* already reported, fail closed */
  }
  if (value.kind == HEY_BYTES && ascii && !hey_bytes_are_ascii(hey_bytes_value_data(&value), hey_bytes_value_length(&value))) {
    hey_runtime_error("text ascii decoding expects ASCII bytes");
    hey_value_release(value);
    return hey_nil();
  }
  return hey_text_builtin(value);
}

HeyValue hey_text_builtin2(HeyValue value, HeyValue encoding_value) {
  if (encoding_value.kind == HEY_NIL) return hey_text_builtin(value);
  if (!hey_cstr_value_require(encoding_value, "text encoding")) {
    hey_value_release(value); hey_value_release(encoding_value); return hey_nil();
  }
  char *encoding = hey_encoding_from_value(encoding_value, "text");
  if (!encoding) {
    hey_value_release(value);
    return hey_nil();
  }
  HeyValue result = hey_text_builtin_encoded(value, encoding);
  free(encoding);
  return result;
}

HeyValue hey_slice_builtin(HeyValue value, HeyValue start, HeyValue count) {
  if (start.kind != HEY_INT || count.kind != HEY_INT || start.as.int_value < 0 || count.as.int_value < 0) {
    hey_runtime_error("slice expects non-negative integer start and count");
    hey_value_release(value);
    hey_value_release(start);
    hey_value_release(count);
    return hey_nil();
  }
  size_t offset = (size_t)start.as.int_value;
  size_t length = (size_t)count.as.int_value;
  if (value.kind == HEY_STRING) {
    /* One allocation: the run is copied straight into the new string's own storage, never into a
     * temporary buffer first. */
    HeyStr val_s = hey_value_to_heystr_borrowed(&value);
    HeyStr piece = hey_str_slice(&val_s, offset, length);
    HeyValue result = hey_string_from_str_owned(hey_str_to_owned(&piece));
    hey_value_release(value);
    hey_value_release(start);
    hey_value_release(count);
    return result;
  }
  if (value.kind == HEY_BYTES) {
    size_t blen = hey_bytes_value_length(&value);
    if (offset > blen) offset = blen;
    if (length > blen - offset) length = blen - offset;
    HeyValue result = hey_bytes_view(value, offset, length);
    hey_value_release(start);
    hey_value_release(count);
    return result;
  }
  hey_runtime_error("slice expects string or bytes");
  hey_value_release(value);
  hey_value_release(start);
  hey_value_release(count);
  return hey_nil();
}

/* Semantic code/message values are borrowed, with independent owned fields. */

/* Borrow both tagged operands; the shared find contract owns type checks. */

/* The characters of a String, for `for ch in text`: one one-character String per Unicode code point, in order.
 * The walk reads the UTF-8 lead byte for each character's width; a byte that cannot start a character stands for
 * itself, so no input byte is lost. A one-byte character is a shared permanent String (no allocation, no count);
 * wider characters are allocated. This is the one place the walk lives (the compiled code and the interpreter
 * both call it), so a new String layout changes only it. */
HeyValue hey_text_code_points(const char *text, size_t length) {
  HeyJsonArray *characters = hey_json_array_new();
  size_t at = 0;
  while (text && at < length) {
    unsigned char lead = (unsigned char)text[at];
    size_t width = 1;
    if (lead >= 0xF0 && lead <= 0xF4) width = 4;
    else if (lead >= 0xE0) width = lead <= 0xEF ? 3 : 1;
    else if (lead >= 0xC2) width = 2;
    if (at + width > length) width = 1;
    for (size_t k = 1; k < width; k++) {
      if (((unsigned char)text[at + k] & 0xC0) != 0x80) { width = 1; break; }
    }
    hey_json_array_append_take(characters, hey_string_from_range(text + at, width));
    at += width;
  }
  return hey_json_array_value_take(characters);
}


long hey_llvm_range_bound_i64(HeyValue *value) {
  HeyValue viewed = value ? *value : hey_nil();
  if (!hey_int_is_canonical(viewed)) {
    hey_runtime_error("half-open ranges require integer bounds");
    return 0;
  }
  return viewed.kind == HEY_INT ? viewed.as.int_value : 0;
}

HeyValue *hey_llvm_range_until_value(long start, long stop) {
  return hey_llvm_box_value(hey_range_until(hey_int(start), hey_int(stop)));
}

HeyStr hey_llvm_type_value_string(HeyValue *value) {
  const char *name = hey_type_name_borrowed(value);
  return hey_str_from_bytes(name, strlen(name));
}
/* An Int is written straight into the SDS String (the digits hey_value_to_owned_cstr writes), and a String is
 * shared or copied once, without the heap copy hey_sds_adopt would copy again and free; every other kind keeps
 * the checked path. */
char *hey_llvm_value_to_string_cstr(HeyValue *value) {
  if (value && value->kind == HEY_INT) {
    char digits[24];
    int length = hey_i64_to_decimal(digits, value->as.int_value);
    return hey_sds_new(digits, (size_t)length);
  }
  if (value && value->kind == HEY_STRING) {
    if (!hey_cstr_value_require(*value, "String C-string ABI")) return hey_sds_new("", 0);
    return hey_sds_from_value(value);
  }
  return hey_sds_adopt(hey_llvm_value_to_string_cstr_raw(value));
}

/* THE HOST STRING ABI (ledger L-CLI-24). A mobile host reads a String result through its bytes AND its stored byte
 * length, the same length `len` answers, so embedded NUL survives and the host never strlen()s. The bytes are
 * borrowed from the value: copy them before releasing it. A non-String answers NULL and length 0. A String argument
 * is made with hey_llvm_string_range_value(bytes, length). */
const char *hey_host_string_view(HeyValue *value, size_t *length) {
  const HeyValue *viewed = value;
  if (length) *length = 0;
  if (!viewed || viewed->kind != HEY_STRING) return NULL;
  if (length) *length = hey_string_value_length(viewed);
  return hey_string_value_data(viewed);
}

#if defined(__APPLE__)
#include <pthread/qos.h>
#endif

static pthread_once_t hey_default_thread_attr_once = PTHREAD_ONCE_INIT;
static pthread_attr_t hey_worker_attr_val;
static pthread_attr_t hey_actor_attr_val;
static int hey_worker_attr_ok = 0;
static int hey_actor_attr_ok = 0;

static void hey_init_default_thread_attrs(void) {
  size_t worker_kb = 8192u;
  size_t actor_kb = 2048u;
  const char *we = getenv("HEY_THREAD_STACK_KB");
  if (we && we[0]) {
    long v = strtol(we, NULL, 10);
    if (v >= 128) worker_kb = (size_t)v;
  }
  const char *ae = getenv("HEY_ACTOR_STACK_KB");
  if (ae && ae[0]) {
    long v = strtol(ae, NULL, 10);
    if (v >= 128) actor_kb = (size_t)v;
  }
  if (pthread_attr_init(&hey_worker_attr_val) == 0) {
    size_t bytes = worker_kb * 1024u;
    if (bytes < (size_t)PTHREAD_STACK_MIN) bytes = (size_t)PTHREAD_STACK_MIN;
#if defined(__APPLE__)
    (void)pthread_attr_set_qos_class_np(&hey_worker_attr_val, QOS_CLASS_USER_INITIATED, 0);
#endif
    if (pthread_attr_setstacksize(&hey_worker_attr_val, bytes) == 0) hey_worker_attr_ok = 1;
  }
  if (pthread_attr_init(&hey_actor_attr_val) == 0) {
    size_t bytes = actor_kb * 1024u;
    if (bytes < (size_t)PTHREAD_STACK_MIN) bytes = (size_t)PTHREAD_STACK_MIN;
#if defined(__APPLE__)
    (void)pthread_attr_set_qos_class_np(&hey_actor_attr_val, QOS_CLASS_USER_INITIATED, 0);
#endif
    if (pthread_attr_setstacksize(&hey_actor_attr_val, bytes) == 0) hey_actor_attr_ok = 1;
  }
}

HEY_RT_INTERNAL const pthread_attr_t *hey_default_worker_thread_attr(int is_actor) {
  pthread_once(&hey_default_thread_attr_once, hey_init_default_thread_attrs);
  if (is_actor) return hey_actor_attr_ok ? &hey_actor_attr_val : NULL;
  return hey_worker_attr_ok ? &hey_worker_attr_val : NULL;
}

/* Native ASCII fast path for Text.lower / Text.upper: zero-copy string backing when no
 * byte changes (always materializing a fresh owned box so borrowed field/element pointers
 * are never returned as owned boxes), zero-malloc stack buffer for strings <= 256B,
 * single allocation + tight C loop otherwise; preserves all non-ASCII UTF-8 bytes verbatim. */
HeyValue *hey_llvm_text_ascii_lower_value(HeyValue *val) {
  if (!val || val->kind != HEY_STRING) {
    hey_runtime_error("Text.lower expects a string");
    return hey_llvm_box_value(hey_nil());
  }
  const unsigned char *s = (const unsigned char *)hey_string_value_data(val);
  size_t n = hey_string_value_length(val);
  size_t first = 0;
  while (first < n && !(s[first] >= 'A' && s[first] <= 'Z')) first++;
  if (first == n) return hey_llvm_box_value(hey_value_clone(*val));
  char sbuf[256];
  char *dst = (n <= sizeof(sbuf)) ? sbuf : (char *)hey_xmalloc(n);
  if (first > 0) memcpy(dst, s, first);
  for (size_t i = first; i < n; i++) {
    unsigned char c = s[i];
    dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c | 0x20u) : (char)c;
  }
  HeyValue out = hey_string_from_range(dst, n);
  if (dst != sbuf) free(dst);
  return hey_llvm_box_value(out);
}

HeyValue *hey_llvm_text_ascii_upper_value(HeyValue *val) {
  if (!val || val->kind != HEY_STRING) {
    hey_runtime_error("Text.upper expects a string");
    return hey_llvm_box_value(hey_nil());
  }
  const unsigned char *s = (const unsigned char *)hey_string_value_data(val);
  size_t n = hey_string_value_length(val);
  size_t first = 0;
  while (first < n && !(s[first] >= 'a' && s[first] <= 'z')) first++;
  if (first == n) return hey_llvm_box_value(hey_value_clone(*val));
  char sbuf[256];
  char *dst = (n <= sizeof(sbuf)) ? sbuf : (char *)hey_xmalloc(n);
  if (first > 0) memcpy(dst, s, first);
  for (size_t i = first; i < n; i++) {
    unsigned char c = s[i];
    dst[i] = (c >= 'a' && c <= 'z') ? (char)(c & (unsigned char)~0x20u) : (char)c;
  }
  HeyValue out = hey_string_from_range(dst, n);
  if (dst != sbuf) free(dst);
  return hey_llvm_box_value(out);
}

HeyValue *hey_llvm_text_parse_int_value(HeyValue *text) { return hey_llvm_box_value(hey_int_parse_builtin(HEY_F_CLONE(text))); }
HeyValue *hey_llvm_text_parse_float_value(HeyValue *text) { return hey_llvm_box_value(hey_float_parse_builtin(HEY_F_CLONE(text))); }

__attribute__((noinline)) static int64_t hey_str_split_once_raw_slow(const char *tdata, size_t tlen, const char *sdata, size_t slen, HeyStr *out_left, HeyStr *out_right) {
  if (slen == 0) {
    *out_left = hey_str_empty();
    *out_right = hey_str_borrow_bytes(tdata ? tdata : "", tlen);
    return 0;
  }
  if (slen > tlen) return -1;
  unsigned char first = (unsigned char)sdata[0];
  const char *p = tdata;
  const char *end = tdata + (tlen - slen + 1u);
  const char *hit = NULL;
  while (p < end) {
    const char *cand = (const char *)memchr(p, first, (size_t)(end - p));
    if (!cand) break;
    if (memcmp(cand + 1, sdata + 1, slen - 1u) == 0) {
      hit = cand;
      break;
    }
    p = cand + 1;
  }
  if (!hit) return -1;
  size_t pos = (size_t)(hit - tdata);
  size_t rlen = tlen - pos - slen;
  *out_left = hey_str_borrow_bytes(tdata, pos);
  *out_right = hey_str_borrow_bytes(hit + slen, rlen);
  return (int64_t)pos;
}

HEY_ALWAYS_INLINE int64_t hey_str_split_once_raw(const HeyStr *text, const HeyStr *separator, HeyStr *out_left, HeyStr *out_right) {
  if (__builtin_expect(!text || !separator, 0)) return -1;
  const char *tdata = hey_str_data(text);
  size_t tlen = hey_str_length(text);
  const char *sdata = hey_str_data(separator);
  size_t slen = hey_str_length(separator);
  if (__builtin_expect(slen != 1u, 0)) {
    return hey_str_split_once_raw_slow(tdata, tlen, sdata, slen, out_left, out_right);
  }
  if (__builtin_expect(tlen == 0u, 0)) return -1;
  unsigned char needle = (unsigned char)sdata[0];
  const char *hit = NULL;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
  if (__builtin_expect(tlen <= 128u, 1)) {
    uint64_t mask = (uint64_t)needle * 0x0101010101010101ULL;
    size_t i = 0;
    while (i + 8u <= tlen) {
      uint64_t word = 0;
      memcpy(&word, tdata + i, 8u);
      uint64_t x = word ^ mask;
      uint64_t has = (x - 0x0101010101010101ULL) & ~x & 0x8080808080808080ULL;
      if (has) {
        hit = tdata + i + ((unsigned)__builtin_ctzll(has) >> 3);
        break;
      }
      i += 8u;
    }
    if (!hit) {
      for (; i < tlen; i++) {
        if ((unsigned char)tdata[i] == needle) {
          hit = tdata + i;
          break;
        }
      }
    }
  } else
#endif
  {
    hit = (const char *)memchr(tdata, needle, tlen);
  }
  if (__builtin_expect(!hit, 0)) return -1;
  size_t pos = (size_t)(hit - tdata);
  size_t rlen = tlen - pos - 1u;
  *out_left = hey_str_borrow_bytes(tdata, pos);
  *out_right = hey_str_borrow_bytes(hit + 1u, rlen);
  return (int64_t)pos;
}

HeyValue *hey_llvm_text_split_once_str_value(const HeyStr *text, const HeyStr *separator) {
  static const char *const split_keys[3] = {"left", "right", "index"};
  HeyStr left_s, right_s;
  int64_t pos = hey_str_split_once_raw(text, separator, &left_s, &right_s);
  if (pos < 0) return hey_llvm_nil_value();
  HeyJsonObject *out = hey_json_shaped_new_uninit(split_keys, 3);
  HeyValue *fields = hey_json_shaped_values(out);
  hey_value_set_str_consume(&fields[0], hey_str_to_owned(&left_s));
  hey_value_set_str_consume(&fields[1], hey_str_to_owned(&right_s));
  fields[2] = hey_int((long)pos);
  return hey_llvm_box_value(hey_json_value_take(out));
}

HeyValue *hey_llvm_text_split_once_value(HeyValue *text, HeyValue *separator) {
  if (!text || text->kind != HEY_STRING || !separator || separator->kind != HEY_STRING) {
    hey_runtime_error("Text.split_once expects string and string");
    return hey_llvm_nil_value();
  }
  HeyStr ts = hey_value_to_heystr_borrowed(text);
  HeyStr ss = hey_value_to_heystr_borrowed(separator);
  return hey_llvm_text_split_once_str_value(&ts, &ss);
}
#endif /* HEY_RT_IN_CONTAINERS */

/* ============================ [000.104] + [000.105] ============================
 * 1. Inline 63-Bit Tagged SmallInt (`managed_int` / `InlineInt`):
 *      - LSB == 1: immediate signed 63-bit integer `v` in [-2^62, 2^62 - 1],
 *        encoded as `(HeyValue *)(((uintptr_t)(uint64_t)v << 1) | 1ULL)`.
 *      - LSB == 0: NULL or 8-byte aligned heap `HeyValue *` holding canonical
 *        `HEY_INT` outside [-2^62, 2^62 - 1] or `HEY_BIGINT` (`L-LAN-30`).
 *      - `dynamic` (`HeyValue *`) remains 100% untagged across all C boundaries.
 * 2. Unboxed `IntArray` (`HEY_ARRAY_REPR_I64`) accessors/mutators for `managed_int`,
 *    widening to `HEY_ARRAY_REPR_BOXED` only on `HEY_BIGINT` overflow.
 * 3. Single-probe `Map.update`, `Map.increment`, and `HeyStr`-keyed `put` +
 *    zero-copy `Bytes.{slice_equals?,parse_int_slice,parse_fixed_slice,each_line}`.
 * ============================================================================== */

