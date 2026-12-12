// SPDX-License-Identifier: Apache-2.0
#ifndef JYT_DRIVER_COMMON_C_INCLUDED
#define JYT_DRIVER_COMMON_C_INCLUDED

#include "driver_common.h"

JYT_DRIVER_COMMON_FN char *jyt_driver_strdup(const char *value) { return jyt_os_strdup(value); }
JYT_DRIVER_COMMON_FN char *jyt_driver_join(const char *left, const char *right) { return jyt_os_join(left, right); }

JYT_DRIVER_COMMON_FN bool jyt_sha256_fd_hex(int fd, char output[65]) {
  JytSha256State state;
  jyt_sha256_state_init(&state);
  unsigned char buffer[1U << 16];
#ifdef _WIN32
  if (_lseek(fd, 0, SEEK_SET) < 0) return false;
  for (;;) {
    int got = _read(fd, buffer, (unsigned int)sizeof(buffer));
    if (got == 0) break;
    if (got < 0) { if (errno == EINTR) continue; return false; }
    jyt_sha256_state_update(&state, buffer, (size_t)got);
  }
#else
  off_t offset = 0;
  for (;;) {
    ssize_t got = pread(fd, buffer, sizeof(buffer), offset);
    if (got == 0) break;
    if (got < 0) { if (errno == EINTR) continue; return false; }
    offset += (off_t)got;
    jyt_sha256_state_update(&state, buffer, (size_t)got);
  }
#endif
  unsigned char digest[32];
  jyt_sha256_state_final(&state, digest);
  jyt_sha256_digest_to_hex(digest, output);
  return true;
}

JYT_DRIVER_COMMON_FN void jyt_sha256_text_hex(const char *text, char hex[65]) {
  jyt_sha256_data_hex(text != NULL ? text : "", text != NULL ? strlen(text) : 0U, hex);
}

JYT_DRIVER_COMMON_FN bool jyt_sha256_file_hex(const char *path, char output[65]) {
  size_t len = 0;
  char *data = jyt_os_read_file(path, &len);
  if (data == NULL) return false;
  jyt_sha256_data_hex(data, len, output);
  free(data);
  return true;
}

JYT_DRIVER_COMMON_FN const char *jyt_driver_skip_space(const char *cursor, const char *end) {
  while (cursor < end && (*cursor == ' ' || *cursor == '\t' || *cursor == '\r' || *cursor == '\n')) cursor++;
  return cursor;
}

JYT_DRIVER_COMMON_FN const char *jyt_driver_find_token(const char *start, const char *end, const char *token) {
  size_t token_size = strlen(token);
  if ((size_t)(end - start) < token_size) return NULL;
  size_t objects = 0, arrays = 0;
  bool in_string = false, escaped = false;
  for (const char *cursor = start; cursor < end; cursor++) {
    char value = *cursor;
    if (in_string) {
      if (escaped) escaped = false;
      else if (value == '\\') escaped = true;
      else if (value == '"') in_string = false;
      continue;
    }
    if (value == '"') {
      if (objects == 1 && arrays == 0 && (size_t)(end - cursor) >= token_size && memcmp(cursor, token, token_size) == 0)
        return cursor + token_size;
      in_string = true;
    } else if (value == '{') objects++;
    else if (value == '}') { if (!objects) return NULL; objects--; }
    else if (value == '[') arrays++;
    else if (value == ']') { if (!arrays) return NULL; arrays--; }
  }
  return NULL;
}

JYT_DRIVER_COMMON_FN bool jyt_driver_append_utf8(char **output, size_t *length, size_t *capacity, unsigned int cp) {
  unsigned char bytes[4];
  size_t count = 0;
  if (cp <= 0x7fU) { bytes[count++] = (unsigned char)cp; }
  else if (cp <= 0x7ffU) { bytes[count++] = (unsigned char)(0xc0U | (cp >> 6U)); bytes[count++] = (unsigned char)(0x80U | (cp & 0x3fU)); }
  else if (cp <= 0xffffU) { bytes[count++] = (unsigned char)(0xe0U | (cp >> 12U)); bytes[count++] = (unsigned char)(0x80U | ((cp >> 6U) & 0x3fU)); bytes[count++] = (unsigned char)(0x80U | (cp & 0x3fU)); }
  else if (cp <= 0x10ffffU) { bytes[count++] = (unsigned char)(0xf0U | (cp >> 18U)); bytes[count++] = (unsigned char)(0x80U | ((cp >> 12U) & 0x3fU)); bytes[count++] = (unsigned char)(0x80U | ((cp >> 6U) & 0x3fU)); bytes[count++] = (unsigned char)(0x80U | (cp & 0x3fU)); }
  else return false;
  if (*length + count + 1U > *capacity) {
    size_t next = *capacity == 0 ? 64U : *capacity * 2U;
    while (next < *length + count + 1U) next *= 2U;
    char *resized = realloc(*output, next);
    if (resized == NULL) return false;
    *output = resized; *capacity = next;
  }
  memcpy(*output + *length, bytes, count);
  *length += count;
  (*output)[*length] = '\0';
  return true;
}

JYT_DRIVER_COMMON_FN bool jyt_driver_hex_quad(const char *cursor, const char *end, unsigned int *value_out) {
  if ((size_t)(end - cursor) < 4U) return false;
  unsigned int value = 0;
  for (int i = 0; i < 4; i++) {
    char ch = cursor[i]; value <<= 4U;
    if (ch >= '0' && ch <= '9') value |= (unsigned int)(ch - '0');
    else if (ch >= 'a' && ch <= 'f') value |= (unsigned int)(ch - 'a' + 10);
    else if (ch >= 'A' && ch <= 'F') value |= (unsigned int)(ch - 'A' + 10);
    else return false;
  }
  *value_out = value;
  return true;
}

JYT_DRIVER_COMMON_FN char *jyt_driver_parse_json_string(const char *cursor, const char *end, const char **after_out) {
  cursor = jyt_driver_skip_space(cursor, end);
  if (cursor >= end || *cursor != '"') return NULL;
  cursor++;
  char *output = malloc(64U);
  if (output == NULL) return NULL;
  output[0] = '\0';
  size_t length = 0, capacity = 64U;
  while (cursor < end) {
    unsigned char ch = (unsigned char)*cursor++;
    if (ch == '"') { if (after_out != NULL) *after_out = cursor; return output; }
    if (ch != '\\') {
      if (!jyt_driver_append_utf8(&output, &length, &capacity, ch)) { free(output); return NULL; }
      continue;
    }
    if (cursor >= end) { free(output); return NULL; }
    char escaped = *cursor++;
    unsigned int cp = 0;
    switch (escaped) {
      case '"': cp = '"'; break; case '\\': cp = '\\'; break; case '/': cp = '/'; break;
      case 'b': cp = '\b'; break; case 'f': cp = '\f'; break; case 'n': cp = '\n'; break;
      case 'r': cp = '\r'; break; case 't': cp = '\t'; break;
      case 'u':
        if (!jyt_driver_hex_quad(cursor, end, &cp)) { free(output); return NULL; }
        cursor += 4;
        if (cp >= 0xd800U && cp <= 0xdbffU) {
          unsigned int low = 0;
          if ((size_t)(end - cursor) < 6U || cursor[0] != '\\' || cursor[1] != 'u' ||
              !jyt_driver_hex_quad(cursor + 2, end, &low) || low < 0xdc00U || low > 0xdfffU) {
            free(output); return NULL;
          }
          cursor += 6;
          cp = 0x10000U + (((cp - 0xd800U) << 10U) | (low - 0xdc00U));
        } else if (cp >= 0xdc00U && cp <= 0xdfffU) { free(output); return NULL; }
        break;
      default: free(output); return NULL;
    }
    if (!jyt_driver_append_utf8(&output, &length, &capacity, cp)) { free(output); return NULL; }
  }
  free(output);
  return NULL;
}

JYT_DRIVER_COMMON_FN const char *jyt_driver_json_field_val(const char *start, const char *end, const char *name) {
  char token[128];
  int n = snprintf(token, sizeof(token), "\"%s\":", name);
  if (n < 0 || (size_t)n >= sizeof(token)) return NULL;
  const char *c = jyt_driver_find_token(start, end, token);
  return c != NULL ? jyt_driver_skip_space(c, end) : NULL;
}

JYT_DRIVER_COMMON_FN char *jyt_driver_json_string_field(const char *start, const char *end, const char *name) {
  const char *c = jyt_driver_json_field_val(start, end, name);
  return c != NULL ? jyt_driver_parse_json_string(c, end, NULL) : NULL;
}

JYT_DRIVER_COMMON_FN bool jyt_driver_json_boolean_field(const char *start, const char *end, const char *name, bool *value_out) {
  const char *c = jyt_driver_json_field_val(start, end, name);
  if (c == NULL) return false;
  if ((size_t)(end - c) >= 4U && memcmp(c, "true", 4U) == 0) { *value_out = true; return true; }
  if ((size_t)(end - c) >= 5U && memcmp(c, "false", 5U) == 0) { *value_out = false; return true; }
  return false;
}

JYT_DRIVER_COMMON_FN bool jyt_driver_json_integer_field(const char *start, const char *end, const char *name, long long *value_out) {
  const char *c = jyt_driver_json_field_val(start, end, name);
  if (c == NULL || c >= end) return false;
  char buf[64];
  size_t len = 0;
  if (*c == '-') buf[len++] = *c++;
  while (c < end && *c >= '0' && *c <= '9') {
    if (len + 1U >= sizeof(buf)) return false;
    buf[len++] = *c++;
  }
  if (len == 0 || (len == 1 && buf[0] == '-')) return false;
  buf[len] = '\0';
  char *pe = NULL;
  errno = 0;
  long long parsed = strtoll(buf, &pe, 10);
  if (errno != 0 || pe == NULL || *pe != '\0') return false;
  *value_out = parsed;
  return true;
}

JYT_DRIVER_COMMON_FN const char *jyt_driver_json_scan_balanced(const char *start, const char *end, char open_ch, char close_ch) {
  if (start >= end || *start != open_ch) return NULL;
  int depth = 1;
  bool in_str = false, esc = false;
  for (const char *c = start + 1; c < end; c++) {
    char v = *c;
    if (in_str) { if (esc) esc = false; else if (v == '\\') esc = true; else if (v == '"') in_str = false; continue; }
    if (v == '"') in_str = true;
    else if (v == open_ch) depth++;
    else if (v == close_ch && --depth == 0) return c;
  }
  return NULL;
}

JYT_DRIVER_COMMON_FN const char *jyt_driver_json_array(const char *start, const char *end, const char *name, const char **array_end) {
  const char *c = jyt_driver_json_field_val(start, end, name);
  if (c == NULL || c >= end || *c != '[') return NULL;
  const char *cl = jyt_driver_json_scan_balanced(c, end, '[', ']');
  if (cl == NULL) return NULL;
  *array_end = cl;
  return c + 1;
}

JYT_DRIVER_COMMON_FN const char *jyt_driver_json_object_end(const char *start, const char *end) {
  const char *cl = jyt_driver_json_scan_balanced(start, end, '{', '}');
  return cl != NULL ? cl + 1 : NULL;
}

JYT_DRIVER_COMMON_FN const char *jyt_driver_json_object_field(const char *start, const char *end, const char *name, const char **object_end) {
  const char *c = jyt_driver_json_field_val(start, end, name);
  if (c == NULL) return NULL;
  *object_end = jyt_driver_json_object_end(c, end);
  return *object_end ? c : NULL;
}

JYT_DRIVER_COMMON_FN bool jyt_driver_json_has_object(const char *json, const char *end, const char *name) {
  const char *c = jyt_driver_json_field_val(json, end, name);
  return c != NULL && c < end && *c == '{';
}

#endif /* JYT_DRIVER_COMMON_C_INCLUDED */
