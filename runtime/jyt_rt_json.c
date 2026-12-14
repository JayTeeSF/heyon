// SPDX-License-Identifier: Apache-2.0
/* High-throughput RFC 8259 (+ JAyoTee Json.jyt parity) single-pass C11 JSON decoder.
 * Directly constructs JytJsonObject and unboxed homogeneous JytJsonArray (I64/F64/BOOL)
 * with Clinger exact IEEE-754 decimal fast-path float parsing and zero intermediate
 * state-machine allocations. */

typedef struct {
  const unsigned char *p;
  const unsigned char *end;
  const char *error;
} JytJsonDec;

static inline int jyt_json_dec_is_ws(unsigned char c) {
  return c <= 32u && (c == ' ' || c == '\n' || c == '\r' || c == '\t' || c == '\v' || c == '\f');
}

static inline int jyt_json_dec_is_num_delim(unsigned char c) {
  return c == ',' || c == ']' || c == '}' || c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static inline int jyt_json_dec_is_ident_start(unsigned char c) {
  return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_';
}

static inline int jyt_json_dec_is_ident_cont(unsigned char c) {
  return jyt_json_dec_is_ident_start(c) || (c >= '0' && c <= '9');
}

static inline void jyt_json_dec_skip_ws(JytJsonDec *d) {
  const unsigned char *p = d->p;
  const unsigned char *end = d->end;
  while (p < end && jyt_json_dec_is_ws(*p)) p++;
  d->p = p;
}

static inline int jyt_json_dec_hex_nibble(unsigned char c) {
  if (c >= '0' && c <= '9') return (int)(c - '0');
  if (c >= 'a' && c <= 'f') return 10 + (int)(c - 'a');
  if (c >= 'A' && c <= 'F') return 10 + (int)(c - 'A');
  return -1;
}

static inline int jyt_json_dec_hex4(const unsigned char *p, const unsigned char *end) {
  if ((size_t)(end - p) < 4u) return -1;
  int d0 = jyt_json_dec_hex_nibble(p[0]);
  int d1 = jyt_json_dec_hex_nibble(p[1]);
  int d2 = jyt_json_dec_hex_nibble(p[2]);
  int d3 = jyt_json_dec_hex_nibble(p[3]);
  if ((d0 | d1 | d2 | d3) < 0) return -1;
  return (d0 << 12) | (d1 << 8) | (d2 << 4) | d3;
}

typedef struct {
  char *buf;
  size_t len;
  size_t cap;
  int heap;
  char stack[512];
} JytJsonStrBuf;

static inline void jyt_json_sb_init(JytJsonStrBuf *sb) {
  sb->buf = sb->stack;
  sb->len = 0u;
  sb->cap = sizeof(sb->stack);
  sb->heap = 0;
}

static inline void jyt_json_sb_free(JytJsonStrBuf *sb) {
  if (sb->heap && sb->buf) free(sb->buf);
  sb->buf = NULL;
  sb->len = 0u;
  sb->cap = 0u;
  sb->heap = 0;
}

static void jyt_json_sb_grow(JytJsonStrBuf *sb, size_t need) {
  size_t next = sb->cap * 2u;
  if (next < need) next = need;
  char *nb = (char *)jyt_xmalloc(next);
  if (sb->len > 0u) memcpy(nb, sb->buf, sb->len);
  if (sb->heap) free(sb->buf);
  sb->buf = nb;
  sb->cap = next;
  sb->heap = 1;
}

static inline void jyt_json_sb_append(JytJsonStrBuf *sb, const void *src, size_t n) {
  if (n == 0u) return;
  if (__builtin_expect(sb->len + n > sb->cap, 0)) jyt_json_sb_grow(sb, sb->len + n);
  memcpy(sb->buf + sb->len, src, n);
  sb->len += n;
}

static inline void jyt_json_sb_push(JytJsonStrBuf *sb, char c) {
  if (__builtin_expect(sb->len + 1u > sb->cap, 0)) jyt_json_sb_grow(sb, sb->len + 1u);
  sb->buf[sb->len++] = c;
}

static inline void jyt_json_sb_push_utf8(JytJsonStrBuf *sb, uint32_t cp) {
  char tmp[4];
  size_t n = 0u;
  if (cp <= 0x7Fu) {
    tmp[0] = (char)cp;
    n = 1u;
  } else if (cp <= 0x7FFu) {
    tmp[0] = (char)(0xC0u | (cp >> 6));
    tmp[1] = (char)(0x80u | (cp & 0x3Fu));
    n = 2u;
  } else if (cp <= 0xFFFFu) {
    tmp[0] = (char)(0xE0u | (cp >> 12));
    tmp[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    tmp[2] = (char)(0x80u | (cp & 0x3Fu));
    n = 3u;
  } else {
    tmp[0] = (char)(0xF0u | (cp >> 18));
    tmp[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
    tmp[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
    tmp[3] = (char)(0x80u | (cp & 0x3Fu));
    n = 4u;
  }
  jyt_json_sb_append(sb, tmp, n);
}

/* Parses a JSON quoted string starting at d->p (which must point to '"').
 * If no escapes are present, returns a borrowed slice directly into the input buffer
 * (*out_ptr, *out_len) with sb untouched. If escapes are present, decodes into sb and
 * sets *out_ptr = sb->buf, *out_len = sb->len. Caller always calls jyt_json_sb_free(sb). */
static int jyt_json_dec_string_raw(JytJsonDec *d, JytJsonStrBuf *sb, const char **out_ptr, size_t *out_len) {
  const unsigned char *start = d->p + 1;
  const unsigned char *p = start;
  const unsigned char *end = d->end;

  /* Fast plain-string scan (no escapes). */
  while (p < end) {
    unsigned char c = *p;
    if (c == '"') {
      *out_ptr = (const char *)start;
      *out_len = (size_t)(p - start);
      d->p = p + 1;
      return 1;
    }
    if (c == '\\') break;
    p++;
  }
  if (p >= end) {
    d->error = "unterminated JSON string";
    return 0;
  }

  /* Slow path with escape decoding. */
  jyt_json_sb_append(sb, start, (size_t)(p - start));
  while (p < end) {
    unsigned char c = *p;
    if (c == '"') {
      *out_ptr = sb->buf;
      *out_len = sb->len;
      d->p = p + 1;
      return 1;
    }
    if (c == '\\') {
      if (p + 1 >= end) {
        d->error = "bad JSON string escape";
        return 0;
      }
      unsigned char esc = p[1];
      p += 2;
      switch (esc) {
        case '"': jyt_json_sb_push(sb, '"'); break;
        case '\\': jyt_json_sb_push(sb, '\\'); break;
        case '/': jyt_json_sb_push(sb, '/'); break;
        case 'b': jyt_json_sb_push(sb, '\b'); break;
        case 'f': jyt_json_sb_push(sb, '\f'); break;
        case 'n': jyt_json_sb_push(sb, '\n'); break;
        case 'r': jyt_json_sb_push(sb, '\r'); break;
        case 't': jyt_json_sb_push(sb, '\t'); break;
        case 'u': {
          int code = jyt_json_dec_hex4(p, end);
          if (code < 0) {
            d->error = "bad JSON unicode escape";
            return 0;
          }
          p += 4;
          if (code >= 0xD800 && code <= 0xDBFF) {
            if ((size_t)(end - p) < 2u || p[0] != '\\' || p[1] != 'u') {
              d->error = "bad JSON unicode surrogate pair";
              return 0;
            }
            int low = jyt_json_dec_hex4(p + 2, end);
            if (low < 0) {
              d->error = "bad JSON unicode escape";
              return 0;
            }
            if (low < 0xDC00 || low > 0xDFFF) {
              d->error = "bad JSON unicode surrogate pair";
              return 0;
            }
            uint32_t cp = 0x10000u + ((((uint32_t)(code - 0xD800)) << 10) | (uint32_t)(low - 0xDC00));
            jyt_json_sb_push_utf8(sb, cp);
            p += 6;
          } else if (code >= 0xDC00 && code <= 0xDFFF) {
            d->error = "bad JSON unicode surrogate pair";
            return 0;
          } else {
            jyt_json_sb_push_utf8(sb, (uint32_t)code);
          }
          break;
        }
        default:
          d->error = "bad JSON string escape";
          return 0;
      }
    } else {
      const unsigned char *run = p++;
      while (p < end && *p != '"' && *p != '\\') p++;
      jyt_json_sb_append(sb, run, (size_t)(p - run));
    }
  }
  d->error = "unterminated JSON string";
  return 0;
}

typedef enum {
  JYT_JSON_NUM_ERR = 0,
  JYT_JSON_NUM_I64 = 1,
  JYT_JSON_NUM_F64 = 2,
  JYT_JSON_NUM_VAL = 3
} JytJsonNumKind;

/* High-speed RFC 8259 number parser:
 * - Fast path 1: <=18-digit integer -> direct int64_t.
 * - Fast path 2: decimal float with mantissa <= 2^53-1 and |exp10| <= 22 -> exact IEEE-754 f64 via Clinger's theorem.
 * - Fallback: stack-buffer strtod (for long/extreme floats) or jyt_bigint_parse_decimal (for >=19-digit ints). */
static JytJsonNumKind jyt_json_dec_number_raw(JytJsonDec *d, int64_t *out_i64, double *out_f64, JytValue *out_val) {
  const unsigned char *start = d->p;
  const unsigned char *p = start;
  const unsigned char *end = d->end;

  int neg = 0;
  if (p < end && *p == '-') {
    neg = 1;
    p++;
  }
  if (p >= end) {
    d->error = "bad JSON number";
    return JYT_JSON_NUM_ERR;
  }

  uint64_t mantissa = 0u;
  int sig_digits = 0;
  int truncated = 0;
  int is_big_int = 0;

  unsigned char first = *p;
  if (first == '0') {
    p++;
    if (__builtin_expect(p == end || jyt_json_dec_is_num_delim(*p), 1)) {
      d->p = p;
      *out_i64 = 0;
      return JYT_JSON_NUM_I64;
    }
  } else if (first >= '1' && first <= '9') {
    mantissa = (uint64_t)(first - '0');
    sig_digits = 1;
    p++;
    while (p < end && *p >= '0' && *p <= '9') {
      unsigned dig = (unsigned)(*p - '0');
      p++;
      if (sig_digits < 18) {
        mantissa = mantissa * 10u + dig;
        sig_digits++;
      } else {
        is_big_int = 1;
        if (sig_digits == 18) {
          mantissa = mantissa * 10u + dig;
          sig_digits = 19;
        } else {
          truncated = 1;
        }
      }
    }
    if (!is_big_int && (p == end || jyt_json_dec_is_num_delim(*p))) {
      d->p = p;
      *out_i64 = neg ? -(int64_t)mantissa : (int64_t)mantissa;
      return JYT_JSON_NUM_I64;
    }
  } else {
    d->error = "bad JSON number";
    return JYT_JSON_NUM_ERR;
  }

  int is_float = 0;
  int frac_exp = 0;
  if (p < end && *p == '.') {
    is_float = 1;
    p++;
    if (p >= end || *p < '0' || *p > '9') {
      d->error = "bad JSON number";
      return JYT_JSON_NUM_ERR;
    }
    while (p < end && *p >= '0' && *p <= '9') {
      unsigned dig = (unsigned)(*p - '0');
      p++;
      if (!truncated) {
        if (mantissa == 0u && dig == 0u) {
          if (frac_exp > -100000) frac_exp--;
        } else if (sig_digits < 19) {
          mantissa = mantissa * 10u + dig;
          sig_digits++;
          if (frac_exp > -100000) frac_exp--;
        } else {
          truncated = 1;
        }
      }
    }
  }

  int exp_val = 0;
  int exp_neg = 0;
  if (p < end && (*p == 'e' || *p == 'E')) {
    is_float = 1;
    p++;
    if (p < end && (*p == '+' || *p == '-')) {
      exp_neg = (*p == '-');
      p++;
    }
    if (p >= end || *p < '0' || *p > '9') {
      d->error = "bad JSON number";
      return JYT_JSON_NUM_ERR;
    }
    while (p < end && *p >= '0' && *p <= '9') {
      if (exp_val < 10000) exp_val = exp_val * 10 + (int)(*p - '0');
      p++;
    }
  }

  if (p < end && !jyt_json_dec_is_num_delim(*p)) {
    d->error = "bad JSON number";
    return JYT_JSON_NUM_ERR;
  }

  if (is_float) {
    if (!truncated) {
      int exp10 = frac_exp + (exp_neg ? -exp_val : exp_val);
      double v = 0.0;
      if (jyt_fast_decimal_to_f64(mantissa, exp10, neg, &v)) {
        d->p = p;
        *out_f64 = v;
        return JYT_JSON_NUM_F64;
      }
    }
    size_t tok_len = (size_t)(p - start);
    char stack_buf[128];
    char *copy = (tok_len < sizeof(stack_buf)) ? stack_buf : (char *)jyt_xmalloc(tok_len + 1u);
    memcpy(copy, start, tok_len);
    copy[tok_len] = '\0';
    double v = strtod(copy, NULL);
    if (copy != stack_buf) free(copy);
    if (!isfinite(v)) {
      d->error = "JSON float out of range";
      return JYT_JSON_NUM_ERR;
    }
    d->p = p;
    *out_f64 = v;
    return JYT_JSON_NUM_F64;
  }

  /* >= 19-digit integer (covers INT64_MIN, INT64_MAX, and arbitrary BigInt). */
  if (!jyt_bigint_parse_decimal((const char *)start, (size_t)(p - start), out_val)) {
    d->error = "bad JSON number";
    return JYT_JSON_NUM_ERR;
  }
  d->p = p;
  if (out_val->kind == JYT_INT) {
    *out_i64 = (int64_t)out_val->as.int_value;
    return JYT_JSON_NUM_I64;
  }
  return JYT_JSON_NUM_VAL;
}

static int jyt_json_dec_value(JytJsonDec *d, int depth, JytValue *out);

static int jyt_json_dec_array(JytJsonDec *d, int depth, JytValue *out) {
  if (depth > 256) {
    d->error = "JSON nesting depth exceeds maximum (256)";
    return 0;
  }
  d->p++; /* skip '[' */
  JytJsonArray *arr = jyt_json_array_new();
  jyt_json_dec_skip_ws(d);
  if (d->p < d->end && *d->p == ']') {
    d->p++;
    *out = jyt_json_array_value_take(arr);
    return 1;
  }
  for (;;) {
    if (d->p >= d->end) {
      jyt_json_array_release(arr);
      d->error = "bad JSON value";
      return 0;
    }
    unsigned char c = *d->p;
    if (c == '-' || (c >= '0' && c <= '9')) {
      int64_t iv = 0;
      double fv = 0.0;
      JytValue bv = jyt_nil();
      JytJsonNumKind nk = jyt_json_dec_number_raw(d, &iv, &fv, &bv);
      if (nk == JYT_JSON_NUM_I64) {
        jyt_json_array_append_i64(arr, iv);
      } else if (nk == JYT_JSON_NUM_F64) {
        jyt_json_array_append_f64_finite(arr, fv);
      } else if (nk == JYT_JSON_NUM_VAL) {
        jyt_json_array_append_take(arr, bv);
      } else {
        jyt_json_array_release(arr);
        return 0;
      }
    } else {
      JytValue elem = jyt_nil();
      if (!jyt_json_dec_value(d, depth + 1, &elem)) {
        jyt_json_array_release(arr);
        return 0;
      }
      jyt_json_array_append_take(arr, elem);
    }
    jyt_json_dec_skip_ws(d);
    if (d->p < d->end && *d->p == ',') {
      d->p++;
      jyt_json_dec_skip_ws(d);
      if (d->p < d->end && *d->p == ']') {
        d->p++;
        *out = jyt_json_array_value_take(arr);
        return 1;
      }
      continue;
    }
    if (d->p < d->end && *d->p == ']') {
      d->p++;
      *out = jyt_json_array_value_take(arr);
      return 1;
    }
    jyt_json_array_release(arr);
    d->error = "JSON array items must be separated by ','";
    return 0;
  }
}

static int jyt_json_dec_object(JytJsonDec *d, int depth, JytValue *out) {
  if (depth > 256) {
    d->error = "JSON nesting depth exceeds maximum (256)";
    return 0;
  }
  d->p++; /* skip '{' */
  JytJsonObject *obj = jyt_json_object_new();
  jyt_json_dec_skip_ws(d);
  if (d->p < d->end && *d->p == '}') {
    d->p++;
    *out = jyt_json_value_take(obj);
    return 1;
  }
  for (;;) {
    if (d->p >= d->end) {
      jyt_json_object_release(obj);
      d->error = "JSON object key expected";
      return 0;
    }
    JytJsonStrBuf ksb;
    jyt_json_sb_init(&ksb);
    const char *kptr = NULL;
    size_t klen = 0u;
    unsigned char kc = *d->p;
    if (kc == '"') {
      if (!jyt_json_dec_string_raw(d, &ksb, &kptr, &klen)) {
        jyt_json_sb_free(&ksb);
        jyt_json_object_release(obj);
        return 0;
      }
    } else if (jyt_json_dec_is_ident_start(kc)) {
      const unsigned char *ks = d->p++;
      while (d->p < d->end && jyt_json_dec_is_ident_cont(*d->p)) d->p++;
      kptr = (const char *)ks;
      klen = (size_t)(d->p - ks);
    } else {
      jyt_json_sb_free(&ksb);
      jyt_json_object_release(obj);
      d->error = "JSON object key expected";
      return 0;
    }
    jyt_json_dec_skip_ws(d);
    if (d->p >= d->end || *d->p != ':') {
      jyt_json_sb_free(&ksb);
      jyt_json_object_release(obj);
      d->error = "JSON object key must be followed by ':'";
      return 0;
    }
    d->p++; /* skip ':' */
    JytValue val = jyt_nil();
    if (!jyt_json_dec_value(d, depth + 1, &val)) {
      jyt_json_sb_free(&ksb);
      jyt_json_object_release(obj);
      return 0;
    }
    jyt_json_object_set_take_range(obj, kptr ? kptr : "", klen, val);
    jyt_json_sb_free(&ksb);
    jyt_json_dec_skip_ws(d);
    if (d->p < d->end && *d->p == ',') {
      d->p++;
      jyt_json_dec_skip_ws(d);
      if (d->p < d->end && *d->p == '}') {
        d->p++;
        *out = jyt_json_value_take(obj);
        return 1;
      }
      continue;
    }
    if (d->p < d->end && *d->p == '}') {
      d->p++;
      *out = jyt_json_value_take(obj);
      return 1;
    }
    jyt_json_object_release(obj);
    d->error = "JSON object entries must be separated by ','";
    return 0;
  }
}

static int jyt_json_dec_value(JytJsonDec *d, int depth, JytValue *out) {
  jyt_json_dec_skip_ws(d);
  if (d->p >= d->end) {
    d->error = "bad JSON value";
    return 0;
  }
  unsigned char c = *d->p;
  if (c == '[') return jyt_json_dec_array(d, depth, out);
  if (c == '{') return jyt_json_dec_object(d, depth, out);
  if (c == '"') {
    JytJsonStrBuf sb;
    jyt_json_sb_init(&sb);
    const char *ptr = NULL;
    size_t len = 0u;
    if (!jyt_json_dec_string_raw(d, &sb, &ptr, &len)) {
      jyt_json_sb_free(&sb);
      return 0;
    }
    *out = jyt_string_from_range(ptr ? ptr : "", len);
    jyt_json_sb_free(&sb);
    return 1;
  }
  if (c == '-' || (c >= '0' && c <= '9')) {
    int64_t iv = 0;
    double fv = 0.0;
    JytValue bv = jyt_nil();
    JytJsonNumKind nk = jyt_json_dec_number_raw(d, &iv, &fv, &bv);
    if (nk == JYT_JSON_NUM_I64) { *out = jyt_int((long)iv); return 1; }
    if (nk == JYT_JSON_NUM_F64) { *out = jyt_float(fv); return 1; }
    if (nk == JYT_JSON_NUM_VAL) { *out = bv; return 1; }
    return 0;
  }
  size_t rem = (size_t)(d->end - d->p);
  if (c == 't' && rem >= 4u && memcmp(d->p, "true", 4u) == 0) {
    d->p += 4u;
    *out = jyt_bool(1);
    return 1;
  }
  if (c == 'f' && rem >= 5u && memcmp(d->p, "false", 5u) == 0) {
    d->p += 5u;
    *out = jyt_bool(0);
    return 1;
  }
  if (c == 'n') {
    if (rem >= 4u && memcmp(d->p, "null", 4u) == 0) {
      d->p += 4u;
      *out = jyt_nil();
      return 1;
    }
    if (rem >= 3u && memcmp(d->p, "nil", 3u) == 0) {
      d->p += 3u;
      *out = jyt_nil();
      return 1;
    }
  }
  d->error = "bad JSON value";
  return 0;
}

static int jyt_json_parse_doc(const char *data, size_t len, JytValue *out_val, const char **out_err) {
  if (len > 0u && memchr(data, '\0', len) != NULL) {
    *out_err = "JSON text cannot contain NUL bytes";
    return 0;
  }
  JytJsonDec d;
  d.p = (const unsigned char *)data;
  d.end = d.p + len;
  d.error = NULL;
  JytValue root = jyt_nil();
  if (!jyt_json_dec_value(&d, 0, &root)) {
    *out_err = d.error ? d.error : "bad JSON value";
    return 0;
  }
  jyt_json_dec_skip_ws(&d);
  if (d.p != d.end) {
    jyt_value_release(root);
    *out_err = "extra data after JSON value";
    return 0;
  }
  *out_val = root;
  return 1;
}

JytValue *jyt_llvm_json_decode_value(JytValue *text) {
  if (!text || text->kind != JYT_STRING) {
    jyt_runtime_error("json expects a string");
    return jyt_llvm_box_value(jyt_nil());
  }
  const char *data = jyt_string_value_data(text);
  size_t len = jyt_string_value_length(text);
  JytValue root = jyt_nil();
  const char *err = NULL;
  if (!jyt_json_parse_doc(data ? data : "", len, &root, &err)) {
    jyt_runtime_error(err);
    return jyt_llvm_box_value(jyt_nil());
  }
  return jyt_llvm_box_value(root);
}

JytValue *jyt_llvm_json_decode_result_value(JytValue *text) {
  JytJsonObject *res = jyt_json_object_new();
  if (!text || text->kind != JYT_STRING) {
    jyt_json_object_set_take_static(res, "ok", jyt_bool(0));
    jyt_json_object_set_take_static(res, "value", jyt_nil());
    jyt_json_object_set_take_static(res, "error", jyt_string("JSON text must be a string"));
    return jyt_llvm_box_value(jyt_json_value_take(res));
  }
  const char *data = jyt_string_value_data(text);
  size_t len = jyt_string_value_length(text);
  JytValue root = jyt_nil();
  const char *err = NULL;
  if (!jyt_json_parse_doc(data ? data : "", len, &root, &err)) {
    jyt_json_object_set_take_static(res, "ok", jyt_bool(0));
    jyt_json_object_set_take_static(res, "value", jyt_nil());
    jyt_json_object_set_take_static(res, "error", jyt_string(err));
    return jyt_llvm_box_value(jyt_json_value_take(res));
  }
  jyt_json_object_set_take_static(res, "ok", jyt_bool(1));
  jyt_json_object_set_take_static(res, "value", root);
  jyt_json_object_set_take_static(res, "error", jyt_string(""));
  return jyt_llvm_box_value(jyt_json_value_take(res));
}
