// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"

#if JYT_RT_IN_CORE
int jyt_string_value_compare_cstr(const JytValue *value, const char *literal) {
  size_t length = jyt_string_value_length(value), literal_length = strlen(literal);
  size_t shared = length < literal_length ? length : literal_length;
  int order = shared ? memcmp(jyt_string_value_data(value), literal, shared) : 0;
  return order ? order : (length > literal_length) - (length < literal_length);
}

/* The caller holds VALUE at its stable address and owns SCRATCH/HEAP_OUT.
 * A successful view remains borrowed; NUL refusal happens before C effects. */
const char *jyt_string_value_cstr(const JytValue *value, char *scratch, size_t scratch_size, char **heap_out) {
  *heap_out = NULL;
  if (!value || value->kind != JYT_STRING) return NULL;
  if (!jyt_cstr_range_require(jyt_string_value_data(value), jyt_string_value_length(value), "String C-string view")) return NULL;
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  if (!jyt_value_str_is_inline(value)) return value->as.str_sds ? value->as.str_sds : "";
  size_t len = jyt_string_value_length(value);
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
  return jyt_str_cstr(&value->as.str, scratch, scratch_size, heap_out);
#endif
}


#endif /* JYT_RT_IN_CORE */

#if JYT_RT_IN_CONTAINERS
static int jyt_text_int_token_cstr(const char *src) {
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
static int jyt_text_parse_i64_cstr(const char *src, long *out) {
  if (!jyt_text_int_token_cstr(src)) return 0;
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
#endif /* JYT_RT_IN_CONTAINERS */

#if JYT_RT_IN_CORE


/* Single funnel; retain==0 hands over the constructor's initial 1. A window not ending at base+length is copied -- terminating it would corrupt other holders. */
JYT_RT_INTERNAL JytValue jyt_string_from_str_owned(JytStr owned) {
  JytValue result = {0};
  jyt_value_set_str_consume(&result, owned);
  jyt_alloc_count(JYT_SHARD_STRING_VALUES);
  return result;
}

/* Convert the old buffer producer's owner into the one stored String value.
 * Only a full contiguous SDS block can be shared; windows/adopted buffers are
 * copied before their incoming credit is retired. */
JYT_RT_INTERNAL JytValue jyt_string_from_backing(JytStringBacking *backing, size_t offset, size_t length, int retain) {
  if (!backing) return jyt_string_from_str_owned(jyt_str_empty());
  if (offset > backing->length) offset = backing->length;
  if (length > backing->length - offset) length = backing->length - offset;
  if (offset == 0 && length == backing->length &&
      jyt_string_backing_origin(backing) == JYT_STRING_ORIGIN_INLINE && backing->base == (char *)(backing + 1)) {
    return jyt_string_from_str_owned(retain ? jyt_str_from_sds(backing->base) : jyt_str_adopt_sds(backing->base));
  }
  JytStr owned = jyt_str_from_bytes(backing->base + offset, length);
  if (!retain) jyt_string_backing_release(backing);
  return jyt_string_from_str_owned(owned);
}

JYT_RT_INTERNAL char *jyt_llvm_value_to_string_cstr_raw(JytValue *value);

/* SDS STRINGS (docs/agents/sds-strings.md). The data pointer IS the String: an owned String is one allocation,
 * header then bytes then NUL, so the header is recovered from the data pointer. Shared short Strings map to their
 * permanent backings. Anything else is not an SDS String, and reaching here with one is a compiler or runtime bug. */
JytStringBacking *jyt_sds_header(const char *data) {
  if (!data) {
    fprintf(stderr, "hey: internal: NULL is not an SDS String\n");
    abort();
  }
  if (jyt_raw_string_is_shared_short(data)) {
    return &jyt_short_string_backings[(size_t)(data - &jyt_short_string_text[0][0]) / sizeof(jyt_short_string_text[0])];
  }
  /* Every SDS data pointer is 16-byte aligned (a malloc or `align 16` block, then a 32-byte header), so a
   * misaligned pointer is refused by name before anything ahead of it is read. */
  if (((uintptr_t)data & 15u) != 0) {
    fprintf(stderr, "hey: internal: %p is not an SDS String (misaligned)\n", (const void *)data);
    abort();
  }
  JytStringBacking *header = (JytStringBacking *)(void *)data - 1;
  if (header->base != data || jyt_string_backing_origin(header) != JYT_STRING_ORIGIN_INLINE) {
    fprintf(stderr, "hey: internal: %p is not an SDS String (no inline header before it)\n", (const void *)data);
    abort();
  }
  return header;
}

/* A new SDS String holding BYTES[0..length); embedded NUL is data. Empty and one-byte Strings share. */
char *jyt_sds_new(const char *bytes, size_t length) {
  char *shared = jyt_raw_short_string(bytes, length);
  if (shared) return shared;
  return jyt_string_backing_new_owned(bytes, length)->base;
}
/* A plain C string becomes a Hey String here: its length is first computed and stored (the one strlen). */
JytSds jyt_sds_from_cstr(const char *text) {
  return (JytSds){text ? jyt_sds_new(text, strlen(text)) : jyt_sds_new("", 0)};
}

/* The one read of an SDS header's length; jyt_string_length (jyt_runtime.h) is its only caller. */
size_t jyt_string_header_length(const char *data) { return jyt_sds_header(data)->length; }
/* Compiled code's `len` of a raw String (the ABI symbol JytLlvm emits). */
size_t jyt_sds_length(const char *data) { return jyt_string_length(data); }
/* Header length of an SDS input; NULL reads as the empty String. */
static inline size_t jyt_sds_input_length(const char *data) { return data ? jyt_string_length(data) : 0; }
/* A JytBuffer whose bytes follow room for an SDS header (malloc alignment + the 32-byte header keeps data
 * 16-byte aligned, as jyt_sds_header requires). */
JYT_RT_INTERNAL void jyt_buffer_init_sds(JytBuffer *buffer) {
  buffer->capacity = 128;
  buffer->length = 0;
  buffer->prefix = sizeof(JytStringBacking);
  char *block = (char *)malloc(buffer->prefix + buffer->capacity);
  if (!block) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  buffer->data = block + buffer->prefix;
  buffer->data[0] = '\0';
}

/* Write the header in front of the bytes: the buffer's allocation becomes one inline SDS String. */
JYT_RT_INTERNAL char *jyt_buffer_finish_sds(JytBuffer *buffer) {
  JytStringBacking *backing = (JytStringBacking *)(void *)(buffer->data - buffer->prefix);
  jyt_alloc_note_strdup(buffer->length + 1);
  if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_STRING_BACKINGS_MADE, 1);
  atomic_init(&backing->refs, 1);
  backing->base = buffer->data;
  backing->length = buffer->length;
  /* This header came from jyt_buffer_init_sds's malloc, so it is heap-owned.
   * The setter preserves region provenance for reused headers; establish this
   * allocation's provenance before asking it to update capacity/origin. */
  backing->cap_origin = 0;
  jyt_string_backing_set(backing, buffer->capacity - 1, JYT_STRING_ORIGIN_INLINE);
  buffer->data[buffer->length] = '\0';
  char *out = buffer->data;
  buffer->data = NULL;
  return out;
}
/* The String a producer computed as a JytValue, handed to compiled code as an SDS String: a whole inline
 * String is shared, a view is copied once with its length; any other kind gives the empty String. VALUE
 * is consumed. */
JYT_RT_INTERNAL char *jyt_sds_take_string(JytValue value) {
  char *out = value.kind == JYT_STRING ? jyt_sds_from_value(&value) : NULL;
  jyt_value_release(value);
  return out ? out : jyt_short_string_text[0];
}

/* A String value sharing an SDS String from compiled code (retain, no copy); NULL is the empty String. */
JYT_RT_INTERNAL JytValue jyt_sds_value(const char *data) { return data ? jyt_sds_to_value(data) : jyt_string(""); }
/* A borrowed view of an SDS String from compiled code: no backing (never released), length from the header. */
JYT_RT_INTERNAL JytValue jyt_string_borrowed_sds(const char *data) {
  JytValue result = {0};
  result.kind = JYT_STRING;
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  return jyt_string_from_range(data ? data : "", jyt_sds_input_length(data));
#else
  result.as.str = jyt_str_borrow_bytes(data ? data : "", jyt_sds_input_length(data));
#endif
  return result;
}

/* Diagnostic only (gates): the current reference count; shared short Strings report their permanent count. */
size_t jyt_sds_refs(const char *data) { return atomic_load_explicit(&jyt_sds_header(data)->refs, memory_order_relaxed); }
void jyt_sds_retain(const char *data) { jyt_string_backing_retain(jyt_sds_header(data)); }
void jyt_sds_release(const char *data) {
  if (data) jyt_string_backing_release(jyt_sds_header(data));
}

/* JytStr's inline decrement reached zero. Backing destruction stays in the
 * runtime so every compiled-frame cleanup uses the same SDS allocation rules. */
void jyt_str_release_last(const char *data) {
  atomic_store_explicit(&jyt_str_sds_header_of(data)->refs, 1, memory_order_relaxed);
  jyt_sds_release(data);
}

/* Append BYTES[0..length) to the SDS String DATA in place, when DATA holds the only reference to an inline,
 * non-region, non-permanent block and BYTES do not point into that block (growing could move it). The block may
 * move: the caller adopts the returned data pointer, and any view into the old block is dead. Returns NULL, and
 * changes nothing, when the block is shared or not growable, so the caller copies instead (copy-on-write). */
char *jyt_sds_append_unique(char *data, const char *bytes, size_t length) {
  if (!data || jyt_raw_string_is_shared_short(data)) return NULL;
  JytStringBacking *backing = jyt_sds_header(data);
  if (jyt_string_backing_is_permanent(backing) || jyt_string_backing_in_region(backing)) return NULL;
  if (!jyt_rc_count_is_unique(atomic_load_explicit(&backing->refs, memory_order_acquire))) return NULL;
  size_t old_length = backing->length;
  if (length > SIZE_MAX - old_length - 1) {
    fprintf(stderr, "hey: String concatenation too large\n");
    abort();
  }
  if (length && bytes >= backing->base && bytes <= backing->base + jyt_string_backing_capacity(backing)) return NULL;
  if (length == 0) return data;
  backing = jyt_string_backing_grow(backing, old_length + length);
  jyt_string_backing_clear_hash(backing);
  memcpy(backing->base + old_length, bytes, length);
  backing->length = old_length + length;
  backing->base[backing->length] = '\0';
  return backing->base;
}

/* A new SDS String holding LEFT[0..left_length) then RIGHT[0..right_length). */
char *jyt_sds_concat(const char *left, size_t left_length, const char *right, size_t right_length) {
  if (right_length > SIZE_MAX - left_length - 1) {
    fprintf(stderr, "hey: String concatenation too large\n");
    abort();
  }
  JytStringBacking *joined = jyt_string_backing_new_uninit(left_length + right_length);
  if (left_length) memcpy(joined->base, left, left_length);
  if (right_length) memcpy(joined->base + left_length, right, right_length);
  joined->base[left_length + right_length] = '\0';
  return joined->base;
}

/* Initial SDS backing promotion for in-place JytStr append: ALWAYS reserves geometric slack on the heap
 * (even inside an active JytRegion) so subsequent jyt_sds_append_unique calls append in place in O(1)
 * amortized and immediately free superseded buffers instead of stranding O(N^2) unfreeable bytes in a region.
 * Falls back to exact-fit jyt_sds_concat only under JYT_RC_COW_FORCE_SHARED. */
char *jyt_sds_concat_slack(const char *left, size_t left_length, const char *right, size_t right_length) {
  if (!jyt_rc_count_is_unique(1)) {
    return jyt_sds_concat(left, left_length, right, right_length);
  }
  if (right_length > SIZE_MAX - left_length - 1) {
    fprintf(stderr, "hey: String concatenation too large\n");
    abort();
  }
  size_t total = left_length + right_length;
  jyt_string_cap_require(total);
  size_t align = sizeof(void *) * 2;
  size_t cap = total < 32 ? 32 : (total <= (JYT_STRING_MAX_BYTES >> 1) ? total * 2 : JYT_STRING_MAX_BYTES);
  size_t bytes = (sizeof(JytStringBacking) + cap + 1 + (align - 1)) & ~(align - 1);
  void *raw = jyt_small_take(bytes);
  if (!raw) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  jyt_alloc_note_strdup(total + 1);
  if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_STRING_BACKINGS_MADE, 1);
  JytStringBacking *joined = (JytStringBacking *)raw;
  atomic_init(&joined->refs, 1);
  joined->cap_origin = 0;
  joined->base = (char *)(joined + 1);
  joined->length = total;
  jyt_string_backing_set(joined, bytes - sizeof(JytStringBacking) - 1, JYT_STRING_ORIGIN_INLINE);
  if (left_length) memcpy(joined->base, left, left_length);
  if (right_length) memcpy(joined->base + left_length, right, right_length);
  joined->base[total] = '\0';
  return joined->base;
}

/* Adopt a malloc'd, NUL-terminated C string as an SDS String: one copy into the inline form, then free the input.
 * Temporary bridge for producers that still build plain malloc'd text (runbook Phase 2B removes each use). */
char *jyt_sds_adopt(char *malloced) {
  if (!malloced) return jyt_sds_new("", 0);
  if (jyt_raw_string_is_shared_short(malloced)) return malloced;
  char *sds = (char *)jyt_sds_from_cstr(malloced).data;
  free(malloced);
  return sds;
}

/* Box -> SDS: a whole inline String is shared (retain); a view, a slice or an adopted buffer is copied once. */
char *jyt_sds_from_value(const JytValue *value) {
  if (!value || value->kind != JYT_STRING) return NULL;
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  if (!jyt_value_str_is_inline(value) && value->as.str_sds) {
    jyt_sds_retain(value->as.str_sds);
    return (char *)value->as.str_sds;
  }
  return jyt_sds_new(jyt_string_value_data(value), jyt_string_value_length(value));
#else
  return jyt_str_to_sds(&value->as.str);
#endif
}

/* SDS -> box: the box shares the header (retain); its length is the header's, so embedded NUL survives. */
JytValue jyt_sds_to_value(const char *data) {
  JytStringBacking *header = jyt_sds_header(data);
  return jyt_string_from_backing(header, 0, header->length, 1);
}

JytValue jyt_string(const char *value) {
  return jyt_string_from_range(value ? value : "", value ? strlen(value) : 0);
}

/* COPY A LENGTH-DELIMITED RUN THAT IS NOT NUL-TERMINATED.
 *
 * jyt_string_backing_new_owned has always taken (pointer, length) and NUL-terminated the copy it
 * makes; only jyt_string's C-string signature hid that. A caller holding a run inside a larger
 * buffer -- a byte range, a slice of a mapped file -- therefore had to malloc a NUL-terminated
 * temporary and copy into it FIRST, purely so jyt_string could copy it a SECOND time and free the
 * temporary. This is that same backing, reached directly: one allocation, one copy. */
JytValue jyt_string_from_range(const char *text, size_t length) {
  return jyt_string_from_str_owned(jyt_str_from_bytes(text ? text : "", text ? length : 0));
}

/* Adopt `owned` (malloc'd, NUL-terminated at [length]) without copying it. */
JYT_RT_INTERNAL JytValue jyt_string_take(char *owned, size_t length) {
  if (!owned) return jyt_string("");
  JytValue result = jyt_string_from_range(owned, length);
  free(owned);
  return result;
}

JYT_RT_INTERNAL JytBytesBacking *jyt_bytes_backing_new_uninit(size_t length) {
  JytBytesBacking *backing = (JytBytesBacking *)jyt_xmalloc(sizeof(JytBytesBacking));
  atomic_init(&backing->refs, 1);
  backing->base = length ? (unsigned char *)jyt_xmalloc(length) : NULL;
  backing->length = length;
  backing->mapped = 0;
  return backing;
}

JYT_RT_INTERNAL JytBytesBacking *jyt_bytes_backing_new_owned(const unsigned char *data, size_t length) {
  JytBytesBacking *backing = (JytBytesBacking *)jyt_xmalloc(sizeof(JytBytesBacking));
  atomic_init(&backing->refs, 1);
  backing->base = length ? (unsigned char *)jyt_xmalloc(length) : NULL;
  backing->length = length;
  backing->mapped = 0;
  if (length && data) memcpy(backing->base, data, length);
  return backing;
}

JYT_RT_INTERNAL JytBytesBacking *jyt_bytes_backing_new_mapped(unsigned char *base, size_t length) {
  JytBytesBacking *backing = (JytBytesBacking *)jyt_xmalloc(sizeof(JytBytesBacking));
  atomic_init(&backing->refs, 1);
  backing->base = base;
  backing->length = length;
  backing->mapped = 1;
  return backing;
}

static void jyt_bytes_backing_retain(JytBytesBacking *backing) {
  if (backing) atomic_fetch_add_explicit(&backing->refs, 1, memory_order_relaxed);
}

JYT_RT_INTERNAL void jyt_bytes_backing_release(JytBytesBacking *backing) {
  if (!backing) return;
  if (atomic_fetch_sub_explicit(&backing->refs, 1, memory_order_acq_rel) != 1) return;
  if (backing->mapped) {
    if (backing->base && backing->length) munmap(backing->base, backing->length);
  } else {
    free(backing->base);
  }
  free(backing);
}

JYT_RT_INTERNAL JytValue jyt_bytes_from_backing(JytBytesBacking *backing, size_t offset, size_t length, int retain) {
  JytValue result = {0};
  result.kind = JYT_BYTES;
  if (!backing) {
#ifdef JYT_VALUE_LAYOUT_COMPACT16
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
  if (retain) jyt_bytes_backing_retain(backing);
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  result.as.bytes_box = jyt_compact_bytes_new(backing->base ? backing->base + offset : NULL, length, backing);
#else
  result.as.bytes_value.data = backing->base ? backing->base + offset : NULL;
  result.as.bytes_value.length = length;
  result.as.bytes_value.backing = backing;
#endif
  jyt_alloc_count(JYT_SHARD_BYTES_VALUES);
  return result;
}

JytValue jyt_bytes_from_parts(const unsigned char *data, size_t length) {
  JytBytesBacking *backing = jyt_bytes_backing_new_owned(data, length);
  return jyt_bytes_from_backing(backing, 0, length, 0);
}

JytValue jyt_bytes_view(JytValue bytes, size_t offset, size_t length) {
  if (bytes.kind != JYT_BYTES) {
    jyt_runtime_error("bytes view expects bytes");
    jyt_value_release(bytes);
    return jyt_nil();
  }
  size_t blen = jyt_bytes_value_length(&bytes);
  unsigned char *bdata = jyt_bytes_value_data(&bytes);
  JytBytesBacking *bback = jyt_bytes_value_backing(&bytes);
  if (offset > blen) offset = blen;
  if (length > blen - offset) length = blen - offset;
  size_t backing_offset = 0;
  if (bback && bback->base && bdata) {
    backing_offset = (size_t)(bdata - bback->base);
  }
  JytValue result = jyt_bytes_from_backing(bback, backing_offset + offset, length, 1);
  jyt_value_release(bytes);
  return result;
}

JytValue jyt_bytes_from_hex_cstr(const char *hex) {
  if (!hex) hex = "";
  size_t len = strlen(hex);
  if (len % 2 != 0) {
    jyt_runtime_error("from_hex expects an even number of hex digits");
    return jyt_nil();
  }
  unsigned char *data = len ? (unsigned char *)jyt_xmalloc(len / 2) : NULL;
  for (size_t i = 0; i < len; i += 2) {
    int hi = jyt_hex_nibble(hex[i]);
    int lo = jyt_hex_nibble(hex[i + 1]);
    if (hi < 0 || lo < 0) {
      free(data);
      jyt_runtime_error("from_hex expects hexadecimal text");
      return jyt_nil();
    }
    data[i / 2] = (unsigned char)((hi << 4) | lo);
  }
  JytValue result = jyt_bytes_from_parts(data, len / 2);
  free(data);
  return result;
}

JytValue jyt_int(long value) {
  JytValue result = {0};
  result.kind = JYT_INT;
  result.as.int_value = value;
  return result;
}

/* Floats are always finite (docket C1, Erlang's badarith): every Float the runtime builds passes through here, so an
 * operation or conversion that would produce infinity or NaN fails fast at the first place the value exists. */
JytValue jyt_float(double value) {
  if (!isfinite(value)) jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "a Float operation produced infinity or NaN; Hey Floats are always finite");
  JytValue result = {0};
  result.kind = JYT_FLOAT;
  result.as.float_value = value;
  return result;
}

JytValue jyt_bool(int value) {
  JytValue result = {0};
  result.kind = JYT_BOOL;
  result.as.bool_value = value ? 1 : 0;
  return result;
}

JytValue jyt_stop_value(void) {
  JytValue result = {0};
  result.kind = JYT_STOP;
  result.as.int_value = 0;
  return result;
}
#endif /* JYT_RT_IN_CORE */

#if JYT_RT_IN_CONTAINERS
/* One piece of a split: through the text's backing, so a piece that ends where the text ends (the last one) is a
 * suffix view of the same text, retained rather than copied; any other piece is copied, as
 * jyt_string_from_backing decides for every window. */
static void jyt_split_append_piece(JytJsonArray *array, const JytValue *text, size_t offset, size_t length) {
  JytStr text_s = jyt_value_to_heystr_borrowed(text);
  JytStr piece = jyt_str_slice(&text_s, offset, length);
  jyt_json_array_append_take(array, jyt_string_from_str_owned(jyt_str_to_owned(&piece)));
}

JytValue jyt_split_builtin(JytValue text, JytValue separator) {
  if (text.kind != JYT_STRING || separator.kind != JYT_STRING) {
    jyt_value_release(text);
    jyt_value_release(separator);
    jyt_runtime_error("split expects string, string");
    return jyt_json_empty_array();
  }
  JytJsonArray *array = jyt_json_array_new();
  const char *haystack = jyt_string_value_data(&text) ? jyt_string_value_data(&text) : "";
  const char *sep = jyt_string_value_data(&separator) ? jyt_string_value_data(&separator) : "";
  size_t hay_len = jyt_string_value_length(&text), sep_len = jyt_string_value_length(&separator);
  if (sep_len == 0) {
    for (size_t i = 0; i < hay_len; i++) jyt_array_append_cstr_range(array, haystack + i, 1);
  } else {
    size_t offset = 0;
    long match;
    while ((match = jyt_find_bytes((const unsigned char *)haystack + offset, hay_len - offset,
                                   (const unsigned char *)sep, sep_len)) >= 0) {
      jyt_split_append_piece(array, &text, offset, (size_t)match);
      offset += (size_t)match + sep_len;
    }
    jyt_split_append_piece(array, &text, offset, hay_len - offset);
  }
  jyt_value_release(text);
  jyt_value_release(separator);
  return jyt_json_array_value_take(array);
}

/* Length-bounded substring search. A long haystack is searched Boyer-Moore-Horspool style (a mismatch on
 * the window's last byte skips ahead by up to the needle length); a short one jumps between candidate first
 * bytes with memchr. Calling memcmp at every byte position made `find` over a large text tens of times slower
 * than the strstr it replaced. */
JYT_RT_INTERNAL long jyt_find_bytes(const unsigned char *haystack, size_t hay_len, const unsigned char *needle, size_t needle_len) {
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
static long jyt_text_check_raise(long result, const char *diagnostic) {
  if (diagnostic) jyt_runtime_error(diagnostic);
  return result;
}

/* T2: the only list of find's kind rules; every lane raises through it, so do not copy this dispatch into an LLVM helper. */
static long jyt_find_check(JytValue text, JytValue needle, const char **diagnostic) {
  JytValue text_view = text;
  JytValue needle_view = needle;
  if (text_view.kind == JYT_STRING && needle_view.kind == JYT_STRING) {
    return jyt_find_bytes((const unsigned char *)jyt_string_value_data(&text_view), jyt_string_length(&text_view),
                          (const unsigned char *)jyt_string_value_data(&needle_view), jyt_string_length(&needle_view));
  }
  if (text_view.kind == JYT_BYTES && needle_view.kind == JYT_BYTES) {
    return jyt_find_bytes(jyt_bytes_value_data(&text_view), jyt_bytes_value_length(&text_view), jyt_bytes_value_data(&needle_view), jyt_bytes_value_length(&needle_view));
  }
  *diagnostic = "find expects string/string or bytes/bytes";
  return -1;
}

static long jyt_find_raw(JytValue text, JytValue needle) {
  const char *diagnostic = NULL;
  long index = jyt_find_check(text, needle, &diagnostic);
  return jyt_text_check_raise(index, diagnostic);
}

/* T2: type-tagged `find` for the compiled lanes; nothing is cloned, retained or released. */
long jyt_llvm_value_find_i64(JytValue *text, JytValue *needle) {
  return jyt_find_raw(text ? *text : jyt_nil(), needle ? *needle : jyt_nil());
}

/* The tag check is shared by the consuming interpreter entry and the borrowed
 * LLVM ABI. A raw cstr contract cannot describe a dynamic Hey operand: converting
 * it first would make starts_with(123, "1") silently succeed. */
static long jyt_starts_with_check(JytValue text, JytValue prefix, const char **diagnostic) {
  JytValue text_view = text;
  JytValue prefix_view = prefix;
  if (text_view.kind != JYT_STRING || prefix_view.kind != JYT_STRING) {
    *diagnostic = "starts_with expects string, string";
    return 0;
  }
  const char *haystack = jyt_string_value_data(&text_view);
  const char *needle = jyt_string_value_data(&prefix_view);
  size_t hlen = jyt_string_length(&text_view), nlen = jyt_string_length(&prefix_view);
  return nlen <= hlen && (nlen == 0 || memcmp(haystack, needle, nlen) == 0);
}

static long jyt_ends_with_check(JytValue text, JytValue suffix, const char **diagnostic) {
  JytValue text_view = text;
  JytValue suffix_view = suffix;
  if (text_view.kind != JYT_STRING || suffix_view.kind != JYT_STRING) {
    *diagnostic = "ends_with expects string, string";
    return 0;
  }
  const char *haystack = jyt_string_value_data(&text_view);
  const char *needle = jyt_string_value_data(&suffix_view);
  size_t hlen = jyt_string_length(&text_view), nlen = jyt_string_length(&suffix_view);
  return nlen <= hlen && (nlen == 0 || memcmp(haystack + hlen - nlen, needle, nlen) == 0);
}

/* Borrow both boxes and their payloads; no allocation, retain or release. */
long jyt_llvm_value_starts_with_i64(JytValue *text, JytValue *prefix) {
  const char *diagnostic = NULL;
  long ok = jyt_starts_with_check(text ? *text : jyt_nil(), prefix ? *prefix : jyt_nil(), &diagnostic);
  return jyt_text_check_raise(ok, diagnostic);
}
long jyt_llvm_value_ends_with_i64(JytValue *text, JytValue *suffix) {
  const char *diagnostic = NULL;
  long ok = jyt_ends_with_check(text ? *text : jyt_nil(), suffix ? *suffix : jyt_nil(), &diagnostic);
  return jyt_text_check_raise(ok, diagnostic);
}

/* TEXT BYTE READS. Text.byte_at(text, i) answers the byte at offset i as an Int from 0 to 255, and
 * Text.starts_with_at?(text, prefix, i) answers whether prefix occurs at offset i. Offsets are byte offsets,
 * exactly as for slice and len, so byte_at answers a RAW BYTE: a non-ASCII character, encoded in UTF-8, answers
 * one of its encoding bytes (each 128 to 255), never a code point. Neither allocates, retains or releases.
 * An offset outside the text fails at once (byte_at needs 0 <= i < len(text); starts_with_at? needs
 * 0 <= i <= len(text)), while a prefix that runs past the end simply answers false. Every lane reaches these
 * same two cores. Every operand's length is the one it stores (jyt_string_length). */
static long jyt_text_byte_at_check(const char *text, size_t length, long index, const char **diagnostic) {
  if (index < 0 || (size_t)index >= length) {
    *diagnostic = "Text.byte_at index out of range";
    return 0;
  }
  return (long)(unsigned char)text[index];
}

static long jyt_text_starts_with_at_check(const char *text, size_t length, const char *prefix, size_t prefix_length, long index, const char **diagnostic) {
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
static const char *jyt_text_operand(const JytValue *value, size_t *length, const char *rejected, const char **diagnostic) {
  const JytValue *view = value;
  if (!view || view->kind != JYT_STRING) {
    *diagnostic = rejected;
    return NULL;
  }
  *length = jyt_string_length(view);
  return jyt_string_value_data(view);
}

static long jyt_text_byte_at_boxed_check(JytValue text, JytValue index, const char **diagnostic) {
  size_t length = 0;
  const char *t = jyt_text_operand(&text, &length, "Text.byte_at expects a string", diagnostic);
  if (!t) return 0;
  if (index.kind != JYT_INT) {
    *diagnostic = "Text.byte_at expects an integer index";
    return 0;
  }
  return jyt_text_byte_at_check(t, length, index.as.int_value, diagnostic);
}

static long jyt_text_starts_with_at_boxed_check(JytValue text, JytValue prefix, JytValue index, const char **diagnostic) {
  size_t length = 0, prefix_length = 0;
  const char *t = jyt_text_operand(&text, &length, "Text.starts_with_at? expects a string", diagnostic);
  if (!t) return 0;
  const char *p = jyt_text_operand(&prefix, &prefix_length, "Text.starts_with_at? expects a string", diagnostic);
  if (!p) return 0;
  if (index.kind != JYT_INT) {
    *diagnostic = "Text.starts_with_at? expects an integer index";
    return 0;
  }
  return jyt_text_starts_with_at_check(t, length, p, prefix_length, index.as.int_value, diagnostic);
}

static long jyt_text_byte_at_raw(JytValue text, JytValue index) {
  const char *diagnostic = NULL;
  long byte = jyt_text_byte_at_boxed_check(text, index, &diagnostic);
  return jyt_text_check_raise(byte, diagnostic);
}

static long jyt_text_starts_with_at_raw(JytValue text, JytValue prefix, JytValue index) {
  const char *diagnostic = NULL;
  long ok = jyt_text_starts_with_at_boxed_check(text, prefix, index, &diagnostic);
  return jyt_text_check_raise(ok, diagnostic);
}

/* LLVM entries: the boxed declaration borrows its boxes; the representation alternatives take a str binding
 * as a borrowed raw String in the same slot. */
long jyt_llvm_text_byte_at_boxed_i64(JytValue *text, JytValue *index) {
  return jyt_text_byte_at_raw(text ? *text : jyt_nil(), index ? *index : jyt_nil());
}

long jyt_llvm_text_starts_with_at_boxed_i64(JytValue *text, JytValue *prefix, JytValue *index) {
  return jyt_text_starts_with_at_raw(text ? *text : jyt_nil(), prefix ? *prefix : jyt_nil(), index ? *index : jyt_nil());
}



JytValue jyt_parse_int_builtin(JytValue text) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&text};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  long out = 0;
  if (text.kind != JYT_STRING) {
    jyt_value_release(text); text = jyt_nil();
    jyt_runtime_error("parse_int expects a string");
    { JytValue returned = jyt_int(0); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  /* The whole counted text must be the token: an interior NUL is invalid text, as for Text.int_token?. */
  int parsed = 0;
  if (!memchr(jyt_string_value_data(&text), 0, jyt_string_length(&text))) {
    JytCstrLease lease;
    const char *token = jyt_cstr_lease_take(&lease, &text, "integer text");
    if (token) {
      parsed = jyt_text_parse_i64_cstr(token, &out);
      jyt_cstr_lease_close(&lease);
    }
  }
  jyt_value_release(text); text = jyt_nil();
  if (parsed == 0) jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_int found invalid integer text");
  if (parsed < 0) jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_int found an integer outside the 64-bit range");
  { JytValue returned = jyt_int(parsed == 1 ? out : 0); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

/* Strict text to Int (docket C2): the whole text is an integer in the base, or the conversion fails fast naming the
 * text. The result is exact: a big Int when it does not fit i64. */
JYT_RT_INTERNAL JytValue jyt_text_to_int_strict(const char *data, size_t length, int base) {
  JytValue out;
  if (data && jyt_bigint_parse_radix(data, length, base, &out)) return out;
  char message[160];
  int shown = length > 60 ? 60 : (int)length;
  snprintf(message, sizeof(message), "\"%.*s%s\" is not an integer; use Text.parse_int for text that may not be one",
           shown, data ? data : "", length > 60 ? "..." : "");
  jyt_runtime_fail(JYT_FAILURE_CONVERSION, message);
  return jyt_int(0);
}

/* The same conversion where compiled code needs an i64: a big result fails fast rather than wrapping. */
JYT_RT_INTERNAL long jyt_text_to_i64_strict(const char *data, size_t length, int base) {
  JytValue out = jyt_text_to_int_strict(data, length, base);
  if (out.kind == JYT_BIGINT) {
    jyt_value_release(out);
    jyt_runtime_error("integer does not fit in 64 bits where a 64-bit integer is required");
    return 0;
  }
  return out.as.int_value;
}

/* Doctrine 6b `to_i`: identity for Ints, truncation toward zero for Floats (exact, so a large Float gives a big Int),
 * 0/1 for Bools, and strict text (C2). */
JytValue jyt_to_i_builtin(JytValue value) {
  void *owned_slots[] = {&value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  JytValue result;
  if (value.kind == JYT_INT || value.kind == JYT_BIGINT) {
    result = value; value = jyt_nil();
  } else if (value.kind == JYT_FLOAT) {
    result = jyt_int_from_double_trunc(value.as.float_value);
  } else if (value.kind == JYT_STRING) {
    result = jyt_text_to_int_strict(jyt_string_value_data(&value), jyt_string_length(&value), 10);
  } else if (value.kind == JYT_BOOL) {
    result = jyt_int(value.as.bool_value ? 1 : 0);
  } else {
    jyt_value_release(value); value = jyt_nil();
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "Int() expects an integer, float, boolean, or numeric string");
    jyt_frame_cleanup_pop(&owned_frame);
    return jyt_int(0);
  }
  jyt_value_release(value); value = jyt_nil();
  jyt_frame_cleanup_pop(&owned_frame);
  return result;
}

/* The one nil-returning parse (C2): an Int for integer text, nil for anything else. Untrusted input goes here. */
JytValue jyt_int_parse_builtin(JytValue text) {
  JytValue out = jyt_nil();
  if (text.kind == JYT_STRING && jyt_bigint_parse_radix(jyt_string_value_data(&text), jyt_string_length(&text), 10, &out)) {
    jyt_value_release(text);
    return out;
  }
  jyt_value_release(text);
  return jyt_nil();
}

/* The Float twin: a finite Float for decimal number text, nil for anything else (including text beyond the range). */
JytValue jyt_float_parse_builtin(JytValue text) {
  double out = 0.0;
  int ok = text.kind == JYT_STRING && jyt_float_parse_text(jyt_string_value_data(&text), jyt_string_length(&text), &out);
  jyt_value_release(text);
  return ok ? jyt_float(out) : jyt_nil();
}

JytValue jyt_to_i_base_builtin(JytValue value, JytValue base_value) {
  if (base_value.kind != JYT_INT || (base_value.as.int_value != 0 &&
      (base_value.as.int_value < 2 || base_value.as.int_value > 36))) {
    jyt_value_release(value);
    jyt_value_release(base_value);
    jyt_runtime_error("to_i base must be 0 or an integer between 2 and 36");
    return jyt_int(0);
  }
  if (value.kind != JYT_STRING) {
    jyt_value_release(value);
    jyt_value_release(base_value);
    jyt_runtime_error("to_i with a base expects a string");
    return jyt_int(0);
  }
  JytValue result = jyt_text_to_int_strict(jyt_string_value_data(&value), jyt_string_length(&value), (int)base_value.as.int_value);
  jyt_value_release(value);
  jyt_value_release(base_value);
  return result;
}

/* Doctrine 6b `to_s`: the value's display string, identity for strings. */
JytValue jyt_to_s_builtin(JytValue value) {
  void *owned_slots[] = {&value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (value.kind == JYT_STRING) { jyt_frame_cleanup_pop(&owned_frame); return value; }
  char *text = jyt_value_to_owned_cstr(value);
  JytValue out = jyt_string(text ? text : "");
  free(text);
  jyt_value_release(value); value = jyt_nil();
  jyt_frame_cleanup_pop(&owned_frame);
  return out;
}

/* Doctrine 6b numeric conversion, with C2's strict counted-text rule. Keep the
 * owned input registered across parsing, BigInt widening and finite checks. */
JytValue jyt_to_f_builtin(JytValue value) {
  void *owned_slots[] = {&value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  double out = 0.0;
  if (value.kind == JYT_FLOAT) out = value.as.float_value;
  else if (value.kind == JYT_INT) out = (double)value.as.int_value;
  else if (value.kind == JYT_BIGINT) jyt_bigint_to_double(value.as.bigint_value, &out);
  else if (value.kind == JYT_BOOL) out = value.as.bool_value ? 1.0 : 0.0;
  else if (value.kind == JYT_STRING) {
    if (!jyt_float_parse_text(jyt_string_value_data(&value), jyt_string_length(&value), &out)) {
      char message[160];
      size_t length = jyt_string_length(&value);
      int shown = length > 60 ? 60 : (int)length;
      snprintf(message, sizeof(message), "\"%.*s%s\" is not a finite number; use Text.parse_float for text that may not be one",
               shown, jyt_string_value_data(&value), length > 60 ? "..." : "");
      jyt_value_release(value); value = jyt_nil();
      jyt_runtime_fail(JYT_FAILURE_CONVERSION, message);
      jyt_frame_cleanup_pop(&owned_frame);
      return jyt_float(0.0);
    }
  } else {
    jyt_value_release(value); value = jyt_nil();
    jyt_runtime_fail(JYT_FAILURE_CONVERSION, "Float() expects a number, boolean, or numeric string");
    jyt_frame_cleanup_pop(&owned_frame);
    return jyt_float(0.0);
  }
  jyt_value_release(value); value = jyt_nil();
  JytValue result = jyt_float(out);
  jyt_frame_cleanup_pop(&owned_frame);
  return result;
}

JytValue jyt_parse_fixed_builtin(JytValue text, JytValue scale_value) {
  if (text.kind != JYT_STRING || scale_value.kind != JYT_INT || scale_value.as.int_value < 0 || scale_value.as.int_value > 9) {
    jyt_value_release(text);
    jyt_value_release(scale_value);
    jyt_runtime_error("parse_fixed expects string, non-negative integer scale <= 9");
    return jyt_int(0);
  }
  const char *p = jyt_string_value_data(&text);
  const char *end = p + jyt_string_length(&text);
  while (p < end && isspace((unsigned char)*p)) p++;
  int negative = 0;
  if (p < end && *p == '-') { negative = 1; p++; }
  else if (p < end && *p == '+') p++;
  unsigned long whole = 0;
  int saw_digit = 0, whole_fits = 1;
  while (p < end && *p >= '0' && *p <= '9') {
    saw_digit = 1;
    if (whole_fits) whole_fits = jyt_fixed_digit_push(&whole, (unsigned long)(*p - '0'));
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
  int fits = whole_fits && jyt_fixed_compose(whole, factor, frac, negative, &out);
  /* Retire both owners, then raise in scan order; a range failure is reported only for text that is otherwise valid. */
  jyt_value_release(text);
  jyt_value_release(scale_value);
  if (excess) jyt_runtime_error("parse_fixed has too many fractional digits for scale");
  if (invalid) jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_fixed found invalid fixed-point text");
  if (!fits && !excess && !invalid) jyt_runtime_fail(JYT_FAILURE_CONVERSION, "parse_fixed found a value outside the 64-bit range");
  return jyt_int(out);
}

JytValue jyt_div_builtin(JytValue left, JytValue right) {
  void *owned_slots[] = {&left, &right};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!jyt_value_is_int(left) || !jyt_value_is_int(right)) {
    jyt_runtime_error("div expects two integers");
    return jyt_owned_binary_finish(&owned_frame, &left, &right, jyt_int(0));
  }
  if (jyt_int_compare_any(right, jyt_int(0)) == 0) {
    jyt_runtime_fail(JYT_FAILURE_ARITHMETIC, "div by zero");
    return jyt_owned_binary_finish(&owned_frame, &left, &right, jyt_int(0));
  }
  /* Integer division has one arithmetic owner: exact truncation over both
   * canonical Int forms, including LONG_MIN / -1 promotion. */
  return jyt_owned_binary_finish(&owned_frame, &left, &right,
      jyt_div_op(jyt_owned_binary_take(&left), jyt_owned_binary_take(&right)));
}

JytValue jyt_format_fixed_builtin(JytValue value, JytValue scale_value) {
  if (value.kind != JYT_INT || scale_value.kind != JYT_INT || scale_value.as.int_value < 0 || scale_value.as.int_value > 9) {
    jyt_runtime_error("format_fixed expects integer value and scale 0..9");
    jyt_value_release(value);
    jyt_value_release(scale_value);
    return jyt_string("");
  }
  long raw = value.as.int_value;
  long scale = scale_value.as.int_value;
  jyt_value_release(value);
  jyt_value_release(scale_value);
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
  return jyt_string(buf);
}


/* The `debug_crash` / `debug_fail_at` rows: the same calls the runtime diagnostic builtins make, boxed like every other
 * row so the declared result kind is a value kind. Both builtins exit the process, so the returned nil is never observed. */
JytValue *jyt_llvm_debug_crash_value(JytValue *diagnostic) {
  jyt_fail_diagnostic(diagnostic ? jyt_value_clone(*diagnostic) : jyt_nil());
  return jyt_llvm_box_value(jyt_nil());
}

/* Canonical ABI borrows opaque tagged metadata and message; the existing
 * consuming builtin owns defaults, display bytes, and pre-jump cleanup. */
JytValue *jyt_llvm_debug_fail_at_borrowed_value(JytValue *file, long line, long column, JytValue *function_name, JytValue *message) {
  return jyt_llvm_box_value(jyt_debug_fail_at_builtin(
    file ? jyt_value_clone(*file) : jyt_nil(), jyt_int(line), jyt_int(column),
    function_name ? jyt_value_clone(*function_name) : jyt_nil(),
    message ? jyt_value_clone(*message) : jyt_nil()));
}

/* Encoding labels are ASCII, so they fold ASCII letters only. This used to call tolower(), a locale
 * lookup per character, twice per character, on every text(bytes, encoding) and Bytes.decode call. */
static inline unsigned char jyt_ascii_lower(unsigned char c) {
  return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static int jyt_string_equals_ci(const char *left, const char *right) {
  if (!left || !right) return 0;
  while (*left && *right) {
    if (jyt_ascii_lower((unsigned char)*left) != jyt_ascii_lower((unsigned char)*right)) return 0;
    left++;
    right++;
  }
  return *left == '\0' && *right == '\0';
}

static int jyt_encoding_is_utf8(const char *encoding) {
  if (encoding && strcmp(encoding, "utf-8") == 0) return 1;
  return jyt_string_equals_ci(encoding, "utf-8") || jyt_string_equals_ci(encoding, "utf8");
}

static int jyt_encoding_is_ascii(const char *encoding) {
  return jyt_string_equals_ci(encoding, "ascii") || jyt_string_equals_ci(encoding, "us-ascii");
}

static char *jyt_encoding_from_value(JytValue encoding, const char *caller) {
  if (encoding.kind != JYT_STRING) {
    char message[128];
    snprintf(message, sizeof(message), "%s encoding must be a string", caller);
    jyt_runtime_error(message);
    jyt_value_release(encoding);
    return NULL;
  }
  char *result = jyt_value_to_owned_cstr(encoding);
  jyt_value_release(encoding);
  return result;
}

static int jyt_bytes_are_ascii(const unsigned char *data, size_t length) {
  for (size_t i = 0; i < length; i++) {
    if (data[i] > 0x7f) return 0;
  }
  return 1;
}

/* JYT_FALSIFY_BYTES_FROM_INTS=1 drops the integer-array entry shape back to the pre-slice rejection (rc=70); read per call, compiled in unconditionally. */
static int jyt_bytes_from_ints_falsified(void) {
  const char *flag = jyt_test_hook_getenv("JYT_FALSIFY_BYTES_FROM_INTS");
  return flag && *flag && strcmp(flag, "0") != 0;
}

/* The integer-array entry shape is TAKEN only here, so the falsification hook has exactly one place to switch it off. */
static int jyt_text_takes_int_array(JytValue value) {
  return value.kind == JYT_ARRAY && !jyt_bytes_from_ints_falsified();
}

/* Integer arrays normalize into the same JYT_BYTES payload (no second decoder); FAIL CLOSED on any non-integer or element outside 0..255 before any byte is handed on. */
static JytValue jyt_byte_sequence_from_int_array(JytValue value, const char *caller) {
  if (value.kind != JYT_ARRAY) return value;
  JytJsonArray *array = value.as.array_value;
  size_t count = array ? array->count : 0;
  unsigned char *data = count ? (unsigned char *)jyt_xmalloc(count) : NULL;
  for (size_t i = 0; i < count; i++) {
    JytValue element = jyt_json_array_get_elem(array, i);
    char message[192];
    if (element.kind != JYT_INT) {
      snprintf(message, sizeof(message), "%s array element %zu is not an integer byte value", caller, i);
      free(data);
      jyt_runtime_error(message);
      jyt_value_release(value);
      return jyt_nil();
    }
    if (element.as.int_value < 0 || element.as.int_value > 255) {
      snprintf(message, sizeof(message), "%s array element %zu is %ld, outside the byte range 0..255", caller, i, element.as.int_value);
      free(data);
      jyt_runtime_error(message);
      jyt_value_release(value);
      return jyt_nil();
    }
    data[i] = (unsigned char)element.as.int_value;
  }
  JytValue result = jyt_bytes_from_parts(data, count);
  free(data);
  jyt_value_release(value);
  return result;
}

JytValue jyt_bytes_builtin(JytValue value) {
  if (value.kind == JYT_BYTES) return value;
  if (value.kind == JYT_STRING) {
    JytValue result = jyt_bytes_from_parts((const unsigned char *)jyt_string_value_data(&value), jyt_string_value_length(&value));
    jyt_value_release(value);
    return result;
  }
  jyt_runtime_error("bytes expects a string or bytes value");
  jyt_value_release(value);
  return jyt_nil();
}

/* The prelude declares `bytes(value, encoding = nil)` and `text(value, encoding = nil)`: an explicit nil
 * encoding is the default, exactly as if it were omitted, on every route. */
JytValue jyt_bytes_builtin2(JytValue value, JytValue encoding_value) {
  if (encoding_value.kind == JYT_NIL) return jyt_bytes_builtin(value);
  if (!jyt_cstr_value_require(encoding_value, "text encoding")) {
    jyt_value_release(value); jyt_value_release(encoding_value); return jyt_nil();
  }
  char *encoding = jyt_encoding_from_value(encoding_value, "bytes");
  if (!encoding) {
    jyt_value_release(value);
    return jyt_nil();
  }
  int utf8 = jyt_encoding_is_utf8(encoding);
  int ascii = jyt_encoding_is_ascii(encoding);
  free(encoding);
  if (!utf8 && !ascii) {
    jyt_runtime_error("bytes only supports utf-8 and ascii encodings for now");
    jyt_value_release(value);
    return jyt_nil();
  }
  if (value.kind == JYT_BYTES) return value;
  if (value.kind != JYT_STRING) {
    jyt_runtime_error("bytes expects a string or bytes value");
    jyt_value_release(value);
    return jyt_nil();
  }
  if (ascii && !jyt_bytes_are_ascii((const unsigned char *)jyt_string_value_data(&value), jyt_string_value_length(&value))) {
    jyt_runtime_error("bytes ascii encoding expects ASCII text");
    jyt_value_release(value);
    return jyt_nil();
  }
  return jyt_bytes_builtin(value);
}

JytValue jyt_text_builtin(JytValue value) {
  if (jyt_text_takes_int_array(value)) {
    value = jyt_byte_sequence_from_int_array(value, "text");
    if (value.kind != JYT_BYTES) return value; /* already reported, fail closed */
  }
  if (value.kind == JYT_STRING) return value;
  if (value.kind == JYT_BYTES) {
    if (!jyt_bytes_are_utf8(jyt_bytes_value_data(&value), jyt_bytes_value_length(&value))) {
      jyt_runtime_error("text expects UTF-8 bytes");
      jyt_value_release(value);
      return jyt_nil();
    }
    /* The decoded run goes straight into the string backing. The NUL-terminated temporary this used
     * to build first was a whole extra allocation and a whole extra copy of every decoded value. */
    JytValue result = jyt_string_from_range((const char *)jyt_bytes_value_data(&value), jyt_bytes_value_length(&value));
    jyt_value_release(value);
    return result;
  }
  jyt_runtime_error("text expects a string, a bytes value, or an array of byte values");
  jyt_value_release(value);
  return jyt_nil();
}

/* ONE BODY, TWO ENTRIES (standing rule 25). Everything below wants the encoding as a plain C string,
 * and that is what every caller already has or can get once. Splitting the C-string core out is what
 * lets the LLVM shim -- which holds the encoding literal's char* directly -- stop boxing it into a
 * JytValue solely for jyt_encoding_from_value to strdup it straight back out and free it. Those two
 * allocations were pure round-trip on EVERY `text(bytes, encoding)` / `Bytes.decode` call in the
 * compiled lane. jyt_text_builtin2 keeps the JytValue signature and its exact error behaviour. */
static JytValue jyt_text_builtin_encoded(JytValue value, const char *encoding) {
  int utf8 = jyt_encoding_is_utf8(encoding);
  int ascii = jyt_encoding_is_ascii(encoding);
  if (!utf8 && !ascii) {
    jyt_runtime_error("text only supports utf-8 and ascii encodings for now");
    jyt_value_release(value);
    return jyt_nil();
  }
  /* Normalize the integer-array entry shape FIRST so the ascii check and every jyt_text_builtin check see identical bytes for either shape. */
  if (jyt_text_takes_int_array(value)) {
    value = jyt_byte_sequence_from_int_array(value, "text");
    if (value.kind != JYT_BYTES) return value; /* already reported, fail closed */
  }
  if (value.kind == JYT_BYTES && ascii && !jyt_bytes_are_ascii(jyt_bytes_value_data(&value), jyt_bytes_value_length(&value))) {
    jyt_runtime_error("text ascii decoding expects ASCII bytes");
    jyt_value_release(value);
    return jyt_nil();
  }
  return jyt_text_builtin(value);
}

JytValue jyt_text_builtin2(JytValue value, JytValue encoding_value) {
  if (encoding_value.kind == JYT_NIL) return jyt_text_builtin(value);
  if (!jyt_cstr_value_require(encoding_value, "text encoding")) {
    jyt_value_release(value); jyt_value_release(encoding_value); return jyt_nil();
  }
  char *encoding = jyt_encoding_from_value(encoding_value, "text");
  if (!encoding) {
    jyt_value_release(value);
    return jyt_nil();
  }
  JytValue result = jyt_text_builtin_encoded(value, encoding);
  free(encoding);
  return result;
}

JytValue jyt_slice_builtin(JytValue value, JytValue start, JytValue count) {
  if (start.kind != JYT_INT || count.kind != JYT_INT || start.as.int_value < 0 || count.as.int_value < 0) {
    jyt_runtime_error("slice expects non-negative integer start and count");
    jyt_value_release(value);
    jyt_value_release(start);
    jyt_value_release(count);
    return jyt_nil();
  }
  size_t offset = (size_t)start.as.int_value;
  size_t length = (size_t)count.as.int_value;
  if (value.kind == JYT_STRING) {
    /* One allocation: the run is copied straight into the new string's own storage, never into a
     * temporary buffer first. */
    JytStr val_s = jyt_value_to_heystr_borrowed(&value);
    JytStr piece = jyt_str_slice(&val_s, offset, length);
    JytValue result = jyt_string_from_str_owned(jyt_str_to_owned(&piece));
    jyt_value_release(value);
    jyt_value_release(start);
    jyt_value_release(count);
    return result;
  }
  if (value.kind == JYT_BYTES) {
    size_t blen = jyt_bytes_value_length(&value);
    if (offset > blen) offset = blen;
    if (length > blen - offset) length = blen - offset;
    JytValue result = jyt_bytes_view(value, offset, length);
    jyt_value_release(start);
    jyt_value_release(count);
    return result;
  }
  jyt_runtime_error("slice expects string or bytes");
  jyt_value_release(value);
  jyt_value_release(start);
  jyt_value_release(count);
  return jyt_nil();
}

/* Semantic code/message values are borrowed, with independent owned fields. */

/* Borrow both tagged operands; the shared find contract owns type checks. */

/* The characters of a String, for `for ch in text`: one one-character String per Unicode code point, in order.
 * The walk reads the UTF-8 lead byte for each character's width; a byte that cannot start a character stands for
 * itself, so no input byte is lost. A one-byte character is a shared permanent String (no allocation, no count);
 * wider characters are allocated. This is the one place the walk lives (the compiled code and the interpreter
 * both call it), so a new String layout changes only it. */
JytValue jyt_text_code_points(const char *text, size_t length) {
  JytJsonArray *characters = jyt_json_array_new();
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
    jyt_json_array_append_take(characters, jyt_string_from_range(text + at, width));
    at += width;
  }
  return jyt_json_array_value_take(characters);
}


long jyt_llvm_range_bound_i64(JytValue *value) {
  JytValue viewed = value ? *value : jyt_nil();
  if (!jyt_int_is_canonical(viewed)) {
    jyt_runtime_error("half-open ranges require integer bounds");
    return 0;
  }
  return viewed.kind == JYT_INT ? viewed.as.int_value : 0;
}

JytValue *jyt_llvm_range_until_value(long start, long stop) {
  return jyt_llvm_box_value(jyt_range_until(jyt_int(start), jyt_int(stop)));
}

JytStr jyt_llvm_type_value_string(JytValue *value) {
  const char *name = jyt_type_name_borrowed(value);
  return jyt_str_from_bytes(name, strlen(name));
}
/* An Int is written straight into the SDS String (the digits jyt_value_to_owned_cstr writes), and a String is
 * shared or copied once, without the heap copy jyt_sds_adopt would copy again and free; every other kind keeps
 * the checked path. */
char *jyt_llvm_value_to_string_cstr(JytValue *value) {
  if (value && value->kind == JYT_INT) {
    char digits[24];
    int length = jyt_i64_to_decimal(digits, value->as.int_value);
    return jyt_sds_new(digits, (size_t)length);
  }
  if (value && value->kind == JYT_STRING) {
    if (!jyt_cstr_value_require(*value, "String C-string ABI")) return jyt_sds_new("", 0);
    return jyt_sds_from_value(value);
  }
  return jyt_sds_adopt(jyt_llvm_value_to_string_cstr_raw(value));
}

/* THE HOST STRING ABI (ledger L-CLI-24). A mobile host reads a String result through its bytes AND its stored byte
 * length, the same length `len` answers, so embedded NUL survives and the host never strlen()s. The bytes are
 * borrowed from the value: copy them before releasing it. A non-String answers NULL and length 0. A String argument
 * is made with jyt_llvm_string_range_value(bytes, length). */
const char *jyt_host_string_view(JytValue *value, size_t *length) {
  const JytValue *viewed = value;
  if (length) *length = 0;
  if (!viewed || viewed->kind != JYT_STRING) return NULL;
  if (length) *length = jyt_string_value_length(viewed);
  return jyt_string_value_data(viewed);
}

static pthread_once_t jyt_default_thread_attr_once = PTHREAD_ONCE_INIT;
static pthread_attr_t jyt_worker_attr_val;
static pthread_attr_t jyt_actor_attr_val;
static int jyt_worker_attr_ok = 0;
static int jyt_actor_attr_ok = 0;

static void jyt_init_default_thread_attrs(void) {
  size_t worker_kb = 8192u;
  size_t actor_kb = 2048u;
  const char *we = getenv("JYT_THREAD_STACK_KB");
  if (we && we[0]) {
    long v = strtol(we, NULL, 10);
    if (v >= 128) worker_kb = (size_t)v;
  }
  const char *ae = getenv("JYT_ACTOR_STACK_KB");
  if (ae && ae[0]) {
    long v = strtol(ae, NULL, 10);
    if (v >= 128) actor_kb = (size_t)v;
  }
  if (pthread_attr_init(&jyt_worker_attr_val) == 0) {
    size_t bytes = worker_kb * 1024u;
    if (bytes < (size_t)PTHREAD_STACK_MIN) bytes = (size_t)PTHREAD_STACK_MIN;
    if (pthread_attr_setstacksize(&jyt_worker_attr_val, bytes) == 0) jyt_worker_attr_ok = 1;
  }
  if (pthread_attr_init(&jyt_actor_attr_val) == 0) {
    size_t bytes = actor_kb * 1024u;
    if (bytes < (size_t)PTHREAD_STACK_MIN) bytes = (size_t)PTHREAD_STACK_MIN;
    if (pthread_attr_setstacksize(&jyt_actor_attr_val, bytes) == 0) jyt_actor_attr_ok = 1;
  }
}

JYT_RT_INTERNAL const pthread_attr_t *jyt_default_worker_thread_attr(int is_actor) {
  pthread_once(&jyt_default_thread_attr_once, jyt_init_default_thread_attrs);
  if (is_actor) return jyt_actor_attr_ok ? &jyt_actor_attr_val : NULL;
  return jyt_worker_attr_ok ? &jyt_worker_attr_val : NULL;
}

/* Native ASCII fast path for Text.lower / Text.upper: zero-copy when no byte changes,
 * zero-malloc stack buffer for strings <= 256B, single allocation + tight C loop otherwise;
 * preserves all non-ASCII UTF-8 bytes verbatim. */
JytValue *jyt_llvm_text_ascii_lower_value(JytValue *val) {
  if (!val || val->kind != JYT_STRING) {
    jyt_runtime_error("Text.lower expects a string");
    return jyt_llvm_box_value(jyt_nil());
  }
  const unsigned char *s = (const unsigned char *)jyt_string_value_data(val);
  size_t n = jyt_string_value_length(val);
  size_t first = 0;
  while (first < n && !(s[first] >= 'A' && s[first] <= 'Z')) first++;
  if (first == n) return jyt_llvm_box_retain(val);
  char sbuf[256];
  char *dst = (n <= sizeof(sbuf)) ? sbuf : (char *)jyt_xmalloc(n);
  if (first > 0) memcpy(dst, s, first);
  for (size_t i = first; i < n; i++) {
    unsigned char c = s[i];
    dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c | 0x20u) : (char)c;
  }
  JytValue out = jyt_string_from_range(dst, n);
  if (dst != sbuf) free(dst);
  return jyt_llvm_box_value(out);
}

JytValue *jyt_llvm_text_ascii_upper_value(JytValue *val) {
  if (!val || val->kind != JYT_STRING) {
    jyt_runtime_error("Text.upper expects a string");
    return jyt_llvm_box_value(jyt_nil());
  }
  const unsigned char *s = (const unsigned char *)jyt_string_value_data(val);
  size_t n = jyt_string_value_length(val);
  size_t first = 0;
  while (first < n && !(s[first] >= 'a' && s[first] <= 'z')) first++;
  if (first == n) return jyt_llvm_box_retain(val);
  char sbuf[256];
  char *dst = (n <= sizeof(sbuf)) ? sbuf : (char *)jyt_xmalloc(n);
  if (first > 0) memcpy(dst, s, first);
  for (size_t i = first; i < n; i++) {
    unsigned char c = s[i];
    dst[i] = (c >= 'a' && c <= 'z') ? (char)(c & (unsigned char)~0x20u) : (char)c;
  }
  JytValue out = jyt_string_from_range(dst, n);
  if (dst != sbuf) free(dst);
  return jyt_llvm_box_value(out);
}

/* Single-pass HTML escaper for & < > " ': returns retained input zero-copy when no byte
 * needs escaping; otherwise computes exact output length in 1 scan and writes directly
 * into a single SDS backing (or inline SSO for <= 12 bytes). */
static inline size_t jyt_html_escape_extra(const unsigned char *s, size_t n, size_t *first_out) {
  size_t first = n;
  size_t extra = 0u;
  for (size_t i = 0u; i < n; i++) {
    unsigned char c = s[i];
    if (__builtin_expect(c <= '>' && (c == '&' || c == '<' || c == '>' || c == '"' || c == '\''), 0)) {
      if (first == n) first = i;
      if (c == '"') extra += 5u;
      else if (c == '&' || c == '\'') extra += 4u;
      else extra += 3u;
    }
  }
  *first_out = first;
  return extra;
}

static inline void jyt_html_escape_write(char *dst, const unsigned char *s, size_t n, size_t first) {
  if (first > 0u) memcpy(dst, s, first);
  char *out = dst + first;
  for (size_t i = first; i < n; i++) {
    unsigned char c = s[i];
    switch (c) {
      case '&':  memcpy(out, "&amp;", 5u);  out += 5u; break;
      case '<':  memcpy(out, "&lt;", 4u);   out += 4u; break;
      case '>':  memcpy(out, "&gt;", 4u);   out += 4u; break;
      case '"':  memcpy(out, "&quot;", 6u); out += 6u; break;
      case '\'': memcpy(out, "&#39;", 5u);  out += 5u; break;
      default:   *out++ = (char)c;          break;
    }
  }
}

JytStr jyt_llvm_text_escape_html_str(const JytStr *val) {
  if (!val) return jyt_str_empty();
  const unsigned char *s = (const unsigned char *)jyt_str_data(val);
  size_t n = jyt_str_length(val);
  size_t first = n;
  size_t extra = jyt_html_escape_extra(s, n, &first);
  if (extra == 0u) {
    if (jyt_str_class(val) == JYT_STR_BORROWED) return jyt_str_to_owned(val);
    jyt_str_retain(val);
    return *val;
  }
  if (extra > JYT_STRING_MAX_BYTES - n) jyt_string_cap_require(JYT_STRING_MAX_BYTES + 1u);
  size_t out_len = n + extra;
  if (out_len <= JYT_STR_INLINE_MAX) {
    char sbuf[JYT_STR_INLINE_MAX];
    jyt_html_escape_write(sbuf, s, n, first);
    return jyt_str_from_bytes(sbuf, out_len);
  }
  JytStringBacking *backing = jyt_string_backing_new_uninit(out_len);
  jyt_html_escape_write(backing->base, s, n, first);
  return jyt_str_adopt_sds(backing->base);
}

JytValue *jyt_llvm_text_escape_html_string(JytValue *val) {
  if (!val || val->kind != JYT_STRING) {
    jyt_runtime_error("Text.escape_html expects a string");
    return jyt_llvm_box_value(jyt_nil());
  }
  const unsigned char *s = (const unsigned char *)jyt_string_value_data(val);
  size_t n = jyt_string_value_length(val);
  size_t first = n;
  size_t extra = jyt_html_escape_extra(s, n, &first);
  if (extra == 0u) return jyt_llvm_box_retain(val);
  if (extra > JYT_STRING_MAX_BYTES - n) jyt_string_cap_require(JYT_STRING_MAX_BYTES + 1u);
  size_t out_len = n + extra;
  if (out_len <= JYT_STR_INLINE_MAX) {
    char sbuf[JYT_STR_INLINE_MAX];
    jyt_html_escape_write(sbuf, s, n, first);
    return jyt_llvm_box_value(jyt_string_from_range(sbuf, out_len));
  }
  JytStringBacking *backing = jyt_string_backing_new_uninit(out_len);
  jyt_html_escape_write(backing->base, s, n, first);
  JytValue out = {0};
  out.kind = JYT_STRING;
#ifdef JYT_VALUE_LAYOUT_COMPACT16
  out.as.str_sds = backing->base;
#else
  out.as.str = jyt_str_adopt_sds(backing->base);
#endif
  return jyt_llvm_box_value(out);
}

JytValue *jyt_llvm_text_parse_int_value(JytValue *text) { return jyt_llvm_box_value(jyt_int_parse_builtin(JYT_F_CLONE(text))); }
JytValue *jyt_llvm_text_parse_float_value(JytValue *text) { return jyt_llvm_box_value(jyt_float_parse_builtin(JYT_F_CLONE(text))); }

__attribute__((noinline)) static int64_t jyt_str_split_once_raw_slow(const char *tdata, size_t tlen, const char *sdata, size_t slen, JytStr *out_left, JytStr *out_right) {
  if (slen == 0) {
    *out_left = jyt_str_empty();
    *out_right = jyt_str_borrow_bytes(tdata ? tdata : "", tlen);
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
  *out_left = jyt_str_borrow_bytes(tdata, pos);
  *out_right = jyt_str_borrow_bytes(hit + slen, rlen);
  return (int64_t)pos;
}

JYT_ALWAYS_INLINE int64_t jyt_str_split_once_raw(const JytStr *text, const JytStr *separator, JytStr *out_left, JytStr *out_right) {
  if (__builtin_expect(!text || !separator, 0)) return -1;
  const char *tdata = jyt_str_data(text);
  size_t tlen = jyt_str_length(text);
  const char *sdata = jyt_str_data(separator);
  size_t slen = jyt_str_length(separator);
  if (__builtin_expect(slen != 1u, 0)) {
    return jyt_str_split_once_raw_slow(tdata, tlen, sdata, slen, out_left, out_right);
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
  *out_left = jyt_str_borrow_bytes(tdata, pos);
  *out_right = jyt_str_borrow_bytes(hit + 1u, rlen);
  return (int64_t)pos;
}

JytValue *jyt_llvm_text_split_once_str_value(const JytStr *text, const JytStr *separator) {
  static const char *const split_keys[3] = {"left", "right", "index"};
  JytStr left_s, right_s;
  int64_t pos = jyt_str_split_once_raw(text, separator, &left_s, &right_s);
  if (pos < 0) return jyt_llvm_nil_value();
  JytJsonObject *out = jyt_json_shaped_new_uninit(split_keys, 3);
  JytValue *fields = jyt_json_shaped_values(out);
  jyt_value_set_str_consume(&fields[0], jyt_str_to_owned(&left_s));
  jyt_value_set_str_consume(&fields[1], jyt_str_to_owned(&right_s));
  fields[2] = jyt_int((long)pos);
  return jyt_llvm_box_value(jyt_json_value_take(out));
}

JytValue *jyt_llvm_text_split_once_value(JytValue *text, JytValue *separator) {
  if (!text || text->kind != JYT_STRING || !separator || separator->kind != JYT_STRING) {
    jyt_runtime_error("Text.split_once expects string and string");
    return jyt_llvm_nil_value();
  }
  JytStr ts = jyt_value_to_heystr_borrowed(text);
  JytStr ss = jyt_value_to_heystr_borrowed(separator);
  return jyt_llvm_text_split_once_str_value(&ts, &ss);
}
#endif /* JYT_RT_IN_CONTAINERS */

/* ============================ [000.104] + [000.105] ============================
 * 1. Inline 63-Bit Tagged SmallInt (`managed_int` / `InlineInt`):
 *      - LSB == 1: immediate signed 63-bit integer `v` in [-2^62, 2^62 - 1],
 *        encoded as `(JytValue *)(((uintptr_t)(uint64_t)v << 1) | 1ULL)`.
 *      - LSB == 0: NULL or 8-byte aligned heap `JytValue *` holding canonical
 *        `JYT_INT` outside [-2^62, 2^62 - 1] or `JYT_BIGINT` (`L-LAN-30`).
 *      - `dynamic` (`JytValue *`) remains 100% untagged across all C boundaries.
 * 2. Unboxed `IntArray` (`JYT_ARRAY_REPR_I64`) accessors/mutators for `managed_int`,
 *    widening to `JYT_ARRAY_REPR_BOXED` only on `JYT_BIGINT` overflow.
 * 3. Single-probe `Map.update`, `Map.increment`, and `JytStr`-keyed `put` +
 *    zero-copy `Bytes.{slice_equals?,parse_int_slice,parse_fixed_slice,each_line}`.
 * ============================================================================== */

