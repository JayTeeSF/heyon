// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"

/* jyt_io_kind_is_actor_governed is static inline in jyt_rt_internal.h. */

int jyt_io_handle_is_governed_value(JytValue value) {
  return value.kind == JYT_IO_HANDLE && value.as.io_handle_value &&
         jyt_io_kind_is_actor_governed(value.as.io_handle_value->io_kind);
}

int jyt_io_handle_is_transfer_armed(JytValue value) {
  return value.kind == JYT_IO_HANDLE && value.as.io_handle_value &&
         value.as.io_handle_value->transfer_armed;
}

/* Clear the one-shot transfer arm on a governed handle (used when an enqueue FAILS: the atom was never taken,
   so the sender keeps a valid, usable socket -- but we disarm it so a later accidental send still rejects). */
void jyt_io_handle_disarm_transfer(JytValue value) {
  if (value.kind == JYT_IO_HANDLE && value.as.io_handle_value)
    value.as.io_handle_value->transfer_armed = 0;
}

/* STRUCTURAL TAKE of the single OS-resource atom. This is the owned/take boundary: the fd (+ SSL*, timeout,
 * mapping) is MOVED out of `source` into a fresh, sole-owned, unarmed struct for the receiver, and `source`
 * is POISONED in place (every OS-owning field dropped) so its eventual release closes/frees nothing and any
 * later Io.* on it is a clean error. Ownership is expressed by the move itself, not inferred from a refcount.
 * The caller guarantees `source` is a governed, armed, non-poisoned handle and that this is the committed
 * crossing (a failed enqueue must NOT reach here -- see jyt_actor_enqueue_take). `value`'s ref is consumed. */
JYT_RT_INTERNAL JytValue jyt_io_handle_commit_transfer(JytValue value) {
  JytIoHandle *source = value.as.io_handle_value;
  JytIoHandle *moved = (JytIoHandle *)jyt_xmalloc(sizeof(JytIoHandle));
  atomic_init(&moved->refs, 1);
  moved->io_kind = source->io_kind;
  pthread_mutex_init(&moved->mutex, NULL);
  moved->file = source->file;
  moved->fd = source->fd;
  moved->closed = source->closed;
  moved->eof = source->eof;
  moved->file_regular = source->file_regular;
  moved->rbuf = source->rbuf;
  moved->rbuf_start = source->rbuf_start;
  moved->rbuf_end = source->rbuf_end;
  moved->timeout_ms = source->timeout_ms;
  moved->path = source->path ? jyt_strdup(source->path) : NULL;
  moved->pid = source->pid;
  moved->exited = source->exited;
  moved->exit_status = source->exit_status;
  moved->mapping_backing = source->mapping_backing;
  moved->mapping_length = source->mapping_length;
  moved->tls_state = source->tls_state;
  moved->transfer_armed = 0;
  moved->poisoned = 0;
  pthread_mutex_lock(&source->mutex);
  source->poisoned = 1;
  source->transfer_armed = 0;
  source->fd = -1;
  source->file = NULL;
  source->rbuf = NULL;
  source->rbuf_start = source->rbuf_end = 0;
  source->tls_state = NULL;
  source->mapping_backing = NULL;
  source->mapping_length = 0;
  source->closed = 1;
  pthread_mutex_unlock(&source->mutex);
  jyt_alloc_stats_add(&jyt_alloc_stats.io_transfer_takes, 1);
  jyt_alloc_stats_add(&jyt_alloc_stats.io_transfer_poisons, 1);
  jyt_value_release(value); /* drop this crossing's ref to the (now-husk) source */
  JytValue out = {0};
  out.kind = JYT_IO_HANDLE;
  out.as.io_handle_value = moved;
  return out;
}

/* Actor-boundary gate for a governed io-handle at a COMMITTED crossing: reject an unarmed (accidental) or
 * already-moved handle; structurally take an armed one. Uniqueness is NOT re-derived from a refcount here --
 * it was asserted structurally by Io.into_actor via a borrow (see jyt_io_into_actor_arm_*). Ungoverned kinds
 * pass through unchanged. */
JytValue jyt_io_handle_cross_actor_boundary(JytValue value) {
  JytIoHandle *source = value.as.io_handle_value;
  if (!source) return value;
  if (!jyt_io_kind_is_actor_governed(source->io_kind)) {
    atomic_store_explicit(&source->shared_cross_thread, 1, memory_order_release);
    return value;
  }
  if (source->poisoned) {
    jyt_runtime_error("an io-handle whose ownership was already moved cannot cross an actor boundary again");
    jyt_value_release(value);
    return jyt_nil();
  }
  if (!source->transfer_armed) {
    jyt_runtime_error("a socket/io-handle cannot cross an actor boundary by send; use Io.into_actor to transfer ownership explicitly");
    jyt_value_release(value);
    return jyt_nil();
  }
  return jyt_io_handle_commit_transfer(value);
}

__attribute__((constructor))
static void jyt_rt_register_io_handle_ops(void) {
  jyt_rt_io_handle_cross_actor_fn = jyt_io_handle_cross_actor_boundary;
}

JytValue *jyt_llvm_io_into_actor_borrowed(JytValue *handle) {
  if (!handle || handle->kind != JYT_IO_HANDLE || !handle->as.io_handle_value) {
    jyt_runtime_error("Io.into_actor requires an io-handle");
    return jyt_llvm_box_value(jyt_nil());
  }
  JytIoHandle *source = handle->as.io_handle_value;
  if (!jyt_io_kind_is_actor_governed(source->io_kind)) {
    return jyt_llvm_box_value(jyt_value_clone(*handle));
  }
  if (source->poisoned) {
    jyt_runtime_error("Io.into_actor cannot move an io-handle whose ownership was already moved");
    return jyt_llvm_box_value(jyt_nil());
  }
  if (handle->box_refs > 0 || atomic_load_explicit(&source->refs, memory_order_acquire) != 1) {
    jyt_runtime_error("Io.into_actor requires sole ownership of the io-handle");
    return jyt_llvm_box_value(jyt_nil());
  }
  source->transfer_armed = 1;
  jyt_alloc_stats_add(&jyt_alloc_stats.io_transfer_arms, 1);
  return jyt_llvm_box_value(jyt_value_clone(*handle));
}


static int jyt_mkdir_p_for_file(const char *path) {
  if (!path || !*path) return 0;
  char *copy = jyt_strdup(path);
  for (char *p = copy + 1; *p; p++) {
    if (*p == '/') {
      *p = '\0';
      if (*copy && mkdir(copy, 0755) != 0 && errno != EEXIST) {
        free(copy);
        return 0;
      }
      *p = '/';
    }
  }
  free(copy);
  return 1;
}

static void jyt_write_text_to_path_mode(const char *path, const char *text, size_t length, int newline, const char *mode) {
  if (!jyt_mkdir_p_for_file(path)) {
    jyt_runtime_error("could not create parent directory for write/log");
    return;
  }
  FILE *file = fopen(path, mode && *mode ? mode : "wb");
  if (!file) {
    jyt_runtime_error("could not open file for write/log");
    return;
  }
  if (length) fwrite(text, 1, length, file);
  if (newline) fputc('\n', file);
  fclose(file);
}

/* jyt_says, jyt_print, jyt_warn live in jyt_rt_errors.c (rt_core). */

void jyt_write_mode(JytValue target, JytValue value, JytValue mode) {
  if (!jyt_io_target_require_cstr(target, "write target") || !jyt_cstr_value_require(mode, "write mode")) return;
  if (jyt_browser_capability_profile_enabled() &&
      !(target.kind == JYT_NIL || jyt_value_is_string_literal(target, "stdout") ||
        jyt_value_is_string_literal(target, "stderr"))) {
    jyt_browser_capability_require("filesystem access");
  }
  /* Inputs are borrowed. Own every acquired rendering/path buffer before a
   * later conversion or filesystem error can unwind this operation. */
  JytTextView text = {NULL, 0, NULL};
  char *mode_text = NULL, *owned_path = NULL, *owned_target_mode = NULL;
  void *temporary_slots[] = {&text.owned, &mode_text, &owned_path, &owned_target_mode};
  JytFrameCleanup temporary_frame;
  jyt_frame_cleanup_push(&temporary_frame, temporary_slots, "ffff", 4);
  text = jyt_text_view(&value);
  mode_text = jyt_io_mode_cstr(mode, "wb");
  if (target.kind == JYT_NIL || jyt_value_is_string_literal(target, "stdout")) {
    jyt_write_text_to_stream(stdout, text.data, text.length, 0, &jyt_stdout_mutex);
  } else if (jyt_value_is_string_literal(target, "stderr")) {
    jyt_write_text_to_stream(stderr, text.data, text.length, 0, &jyt_stdout_mutex);
  } else if (target.kind == JYT_STRING) {
    JytCstrLease lease;
    const char *path = jyt_cstr_lease_open(&lease, &target, "write target");
    if (path) {
      jyt_write_text_to_path_mode(path, text.data, text.length, 0, mode_text);
      jyt_cstr_lease_close(&lease);
    }
  } else if (jyt_io_target_is_kind(target, "file")) {
    owned_path = jyt_json_field_owned_cstr(target, "path");
    owned_target_mode = jyt_json_field_owned_cstr(target, "mode");
    jyt_write_text_to_path_mode(owned_path ? owned_path : "", text.data, text.length, 0,
                               (mode.kind == JYT_NIL && owned_target_mode) ? owned_target_mode : mode_text);
  } else if (jyt_io_target_is_kind(target, "pipe") || jyt_io_target_is_kind(target, "socket") || jyt_io_target_is_kind(target, "buffer")) {
    jyt_runtime_error("this I/O target is reserved but not implemented yet");
  } else {
    jyt_runtime_error("write target must be nil, stdout(), stderr(), a file path string, or an I/O target");
  }
  free(owned_target_mode); owned_target_mode = NULL;
  free(owned_path); owned_path = NULL;
  free(mode_text); mode_text = NULL;
  free(text.owned); text.owned = NULL;
  jyt_frame_cleanup_pop(&temporary_frame);
}

void jyt_log(JytValue path, JytValue value) {
  if (!jyt_io_target_require_cstr(path, "log path")) return;
  jyt_browser_capability_require("filesystem access");
  JytTextView text = jyt_text_view(&value);
if (path.kind == JYT_STRING) {
  JytCstrLease lease;
  const char *name = jyt_cstr_lease_open(&lease, &path, "log path");
  if (name) {
    jyt_write_text_to_path_mode(name, text.data, text.length, 1, "ab");
    jyt_cstr_lease_close(&lease);
  }
}
  else if (jyt_io_target_is_kind(path, "file")) {
    char *file_path = jyt_json_field_owned_cstr(path, "path");
    jyt_write_text_to_path_mode(file_path ? file_path : "", text.data, text.length, 1, "ab");
    free(file_path);
  } else jyt_runtime_error("log path must be a string or file() target");
  free(text.owned);
}

JytValue jyt_read(JytValue source) {
  return jyt_read_mode(source, jyt_nil());
}

/* Files.read_bytes(path) (C14): every byte of the file as Bytes. */
JytValue jyt_read_bytes_builtin(JytValue path) {
  JytValue text = jyt_nil();
  void *owned_slots[] = {&path, &text};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  text = jyt_read(path);
  if (text.kind != JYT_STRING) {
    JytValue returned = text; text = jyt_nil();
    jyt_owned_values_close(&owned_frame);
    return returned;
  }
  JytValue out = jyt_bytes_from_parts((const unsigned char *)jyt_string_value_data(&text), jyt_string_length(&text));
  jyt_owned_values_close(&owned_frame);
  return out;
}

/* Files.read_text(path) (L-STR-03): reads the file as validated UTF-8 text, failing fast on embedded
 * NUL bytes or invalid UTF-8 sequences instead of silently truncating or corrupting binary data. */
JytValue jyt_read_text_builtin(JytValue path) {
  JytValue text = jyt_nil();
  void *owned_slots[] = {&path, &text};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  text = jyt_read(path);
  if (text.kind == JYT_STRING) {
    const char *data = jyt_string_value_data(&text);
    size_t length = jyt_string_length(&text);
    if (length > 0 && memchr(data, 0, length)) {
      jyt_value_release(text); text = jyt_nil();
      jyt_runtime_error("Files.read_text found a NUL byte; use Files.read for every byte or Files.read_bytes for Bytes");
      jyt_owned_values_close(&owned_frame);
      return jyt_string("");
    }
    if (length > 0 && !jyt_bytes_are_utf8((const unsigned char *)data, length)) {
      jyt_value_release(text); text = jyt_nil();
      jyt_runtime_error("Files.read_text found invalid UTF-8 bytes; use Files.read for every byte or Files.read_bytes for Bytes");
      jyt_owned_values_close(&owned_frame);
      return jyt_string("");
    }
  }
  JytValue returned = text; text = jyt_nil();
  jyt_owned_values_close(&owned_frame);
  return returned;
}

JytValue jyt_read_mode(JytValue source, JytValue mode) {
  if (!jyt_io_target_require_cstr(source, "read source") || !jyt_cstr_value_require(mode, "read mode")) return jyt_string("");
  if (jyt_browser_capability_profile_enabled() &&
      !(source.kind == JYT_NIL || jyt_value_is_string_literal(source, "stdin"))) {
    jyt_browser_capability_require("filesystem access");
  }
  FILE *file = NULL;
  int close_file = 0;
  char *mode_text = jyt_io_mode_cstr(mode, "rb");
  if (source.kind == JYT_NIL || jyt_value_is_string_literal(source, "stdin")) {
    file = stdin;
  } else if (source.kind == JYT_STRING) {
    JytCstrLease lease;
    const char *path = jyt_cstr_lease_open(&lease, &source, "read source");
    if (path) {
      if (getenv("JYT_INTERNAL_COMPILER_INPUT_TRACE")) fprintf(stderr, "compiler-input-read process=%ld path=%s\n", (long)getpid(), path);
      file = fopen(path, mode_text);
      jyt_cstr_lease_close(&lease);
    }
    close_file = 1;
  } else if (jyt_io_target_is_kind(source, "file")) {
    char *path = jyt_json_field_owned_cstr(source, "path");
    char *target_mode = jyt_json_field_owned_cstr(source, "mode");
    file = fopen(path ? path : "", (mode.kind == JYT_NIL && target_mode) ? target_mode : mode_text);
    close_file = 1;
    free(path);
    free(target_mode);
  } else {
    jyt_runtime_error("read source must be nil, stdin(), a file path string, or file() target");
    free(mode_text);
    return jyt_string("");
  }
  free(mode_text);
  if (!file) {
    jyt_runtime_error("could not open read file");
    return jyt_string("");
  }
  size_t cap = 4096;
  size_t len = 0;
  char *buf = (char *)malloc(cap);
  if (!buf) { if (close_file) fclose(file); abort(); }
  for (;;) {
    if (len + 1 >= cap) {
      cap *= 2;
      char *next = (char *)realloc(buf, cap);
      if (!next) { free(buf); if (close_file) fclose(file); abort(); }
      buf = next;
    }
    size_t avail = cap - 1 - len;
    size_t got = fread(buf + len, 1, avail, file);
    len += got;
    if (got < avail) break;
  }
  if (close_file) fclose(file);
  buf[len] = '\0';
  /* Transfer the buffer with the actual read count; the terminator is storage,
   * not the length authority for String data. */
  return jyt_string_take(buf, len);
}

/* jyt_array_append_cstr_range lives in jyt_rt_strings.c (containers member) so container/string
 * callers do not pull io_fs_proc into compute-only binaries. */

JytValue jyt_lines_builtin(JytValue source) {
  JytValue text = jyt_read(source);
  JytJsonArray *array = jyt_json_array_new();
  if (text.kind != JYT_STRING) {
    jyt_value_release(text);
    return jyt_json_array_value_take(array);
  }
  const char *cursor = jyt_string_value_data(&text);
  const char *end = cursor + jyt_string_length(&text);
  const char *line_start = cursor;
  while (cursor != end) {
    if (*cursor == '\n') {
      size_t len = (size_t)(cursor - line_start);
      if (len > 0 && line_start[len - 1] == '\r') len--;
      jyt_array_append_cstr_range(array, line_start, len);
      cursor++;
      line_start = cursor;
    } else {
      cursor++;
    }
  }
  if (cursor != line_start) jyt_array_append_cstr_range(array, line_start, (size_t)(cursor - line_start));
  jyt_value_release(text);
  return jyt_json_array_value_take(array);
}

JytValue jyt_read_range_builtin(JytValue path_value, JytValue offset_value, JytValue count_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value, &offset_value, &count_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
  if (!jyt_cstr_value_require(path_value, "read_range path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil(); jyt_value_release(offset_value); offset_value = jyt_nil(); jyt_value_release(count_value); count_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  JytCstrLease lease;
  const char *path = path_value.kind == JYT_STRING ? jyt_cstr_lease_take(&lease, &path_value, "file path") : NULL;
  long offset = offset_value.kind == JYT_INT ? offset_value.as.int_value : -1;
  long count = count_value.kind == JYT_INT ? count_value.as.int_value : -1;
  JytValue out = jyt_string("");
  if (!path || offset < 0 || count < 0) {
    jyt_runtime_error("read_range expects a path string, non-negative offset, and non-negative count");
  } else if (count > 0) {
    FILE *file = fopen(path, "rb");
    if (!file) {
      jyt_runtime_error("read_range could not open file");
    } else {
      if (fseek(file, offset, SEEK_SET) != 0) {
        jyt_runtime_error("read_range could not seek file");
      } else {
        char *buffer = (char *)jyt_xmalloc((size_t)count + 1);
        size_t read_count = fread(buffer, 1, (size_t)count, file);
        buffer[read_count] = '\0';
        jyt_value_release(out);
        out = jyt_string_from_range(buffer, read_count);
        free(buffer);
      }
      fclose(file);
    }
  }
  if (path) jyt_cstr_lease_close(&lease);
  jyt_value_release(path_value); path_value = jyt_nil();
  jyt_value_release(offset_value); offset_value = jyt_nil();
  jyt_value_release(count_value); count_value = jyt_nil();
  { JytValue returned = out; jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_read_bytes_range_builtin(JytValue path_value, JytValue offset_value, JytValue count_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value, &offset_value, &count_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
  if (!jyt_cstr_value_require(path_value, "read_bytes_range path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil(); jyt_value_release(offset_value); offset_value = jyt_nil(); jyt_value_release(count_value); count_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  JytCstrLease lease;
  const char *path = path_value.kind == JYT_STRING ? jyt_cstr_lease_take(&lease, &path_value, "file path") : NULL;
  long offset = offset_value.kind == JYT_INT ? offset_value.as.int_value : -1;
  long count = count_value.kind == JYT_INT ? count_value.as.int_value : -1;
  JytValue out = jyt_nil();
  if (!path || offset < 0 || count < 0) {
    out = jyt_bytes_from_parts(NULL, 0);
    jyt_runtime_error("read_bytes_at expects a path string, non-negative offset, and non-negative count");
  } else if (count == 0) {
    out = jyt_bytes_from_parts(NULL, 0);
  } else {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
      out = jyt_bytes_from_parts(NULL, 0);
      jyt_runtime_error("read_bytes_at could not open file");
    } else {
      JytBytesBacking *backing = jyt_bytes_backing_new_uninit((size_t)count);
      size_t total = 0;
      int read_failed = 0;
      while (total < (size_t)count) {
        ssize_t n = pread(fd, backing->base + total, (size_t)count - total, (off_t)(offset + (long)total));
        if (n > 0) {
          total += (size_t)n;
          continue;
        }
        if (n < 0 && errno == EINTR) continue;
        if (n < 0) read_failed = 1;
        break;
      }
      close(fd);
      backing->length = total;
      if (total == 0 && backing->base) {
        free(backing->base);
        backing->base = NULL;
      }
      out = jyt_bytes_from_backing(backing, 0, total, 0);
      /* Raise after the descriptor and backing are retired. */
      if (read_failed) jyt_runtime_error("read_bytes_at failed");
    }
  }
  if (path) jyt_cstr_lease_close(&lease);
  jyt_value_release(path_value); path_value = jyt_nil();
  jyt_value_release(offset_value); offset_value = jyt_nil();
  jyt_value_release(count_value); count_value = jyt_nil();
  { JytValue returned = out; jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_map_readonly_builtin(JytValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "map_readonly path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  JytCstrLease lease;
  const char *path = path_value.kind == JYT_STRING ? jyt_cstr_lease_take(&lease, &path_value, "file path") : NULL;
  if (!path) {
    if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_result_error_cstr("invalid_path", "map_readonly expects a path string"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    size_t n = strlen(path) + 64;
    char *message = (char *)jyt_xmalloc(n);
    snprintf(message, n, "map_readonly could not open file: %s", path);
    JytValue out = jyt_result_error_cstr("file_open_failed", message);
    free(message);
    if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = out; jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 0) {
    close(fd);
    if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_result_error_cstr("file_stat_failed", "map_readonly could not stat file"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  size_t length = (size_t)st.st_size;
  if (length == 0) {
    close(fd);
    if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_result_ok_take(jyt_bytes_from_parts(NULL, 0)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  void *mapped = mmap(NULL, length, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (mapped == MAP_FAILED) {
    if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_result_error_cstr("mmap_failed", "map_readonly could not map file"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  JytBytesBacking *backing = jyt_bytes_backing_new_mapped((unsigned char *)mapped, length);
  JytValue bytes = jyt_bytes_from_backing(backing, 0, length, 0);
  if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
  { JytValue returned = jyt_result_ok_take(bytes); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JYT_RT_INTERNAL JytValue jyt_io_handle_value_take(JytIoHandle *handle) {
  JytValue value = {0};
  value.kind = JYT_IO_HANDLE;
  value.as.io_handle_value = handle;
  return value;
}

JYT_RT_INTERNAL JytIoHandle *jyt_io_handle_new(JytIoKind kind, int fd, FILE *file, const char *label) {
  JytIoHandle *handle = (JytIoHandle *)jyt_xmalloc(sizeof(JytIoHandle));
  atomic_init(&handle->refs, 1);
  handle->io_kind = kind;
  pthread_mutex_init(&handle->mutex, NULL);
  handle->file = file;
  handle->fd = file ? fileno(file) : fd;
  handle->closed = 0;
  handle->eof = 0;
  struct stat file_stat;
  handle->file_regular = file && fstat(handle->fd, &file_stat) == 0 && S_ISREG(file_stat.st_mode);
  handle->rbuf = NULL;
  handle->rbuf_start = 0;
  handle->rbuf_end = 0;
  handle->timeout_ms = -1;
  handle->path = jyt_strdup(label ? label : "");
  handle->pid = -1;
  handle->exited = 0;
  handle->exit_status = 0;
  handle->mapping_backing = NULL;
  handle->mapping_length = 0;
  handle->tls_state = NULL;
  handle->transfer_armed = 0;
  handle->poisoned = 0;
  atomic_init(&handle->shared_cross_thread, 0);
  return handle;
}

JYT_RT_INTERNAL JytValue jyt_io_error(const char *code, const char *message) {
  return jyt_result_error_cstr(code, message);
}

static pthread_once_t jyt_stdin_handle_once = PTHREAD_ONCE_INIT;
static JytIoHandle *jyt_stdin_handle_singleton = NULL;

static void jyt_init_stdin_handle(void) {
  jyt_stdin_handle_singleton = jyt_io_handle_new(JYT_IO_PIPE_READ, STDIN_FILENO, NULL, "stdin");
  atomic_store_explicit(&jyt_stdin_handle_singleton->shared_cross_thread, 1, memory_order_release);
}

static JytIoHandle *jyt_io_stdin_handle(void) {
  pthread_once(&jyt_stdin_handle_once, jyt_init_stdin_handle);
  return jyt_stdin_handle_singleton;
}

static JytIoHandle *jyt_io_stream_handle(JytValue value, const char *operation) {
  if (jyt_value_is_string_literal(value, "stdin")) {
    return jyt_io_stdin_handle();
  }
  if (value.kind != JYT_IO_HANDLE || !value.as.io_handle_value) {
    char message[160];
    snprintf(message, sizeof(message), "%s expects an I/O handle", operation);
    jyt_runtime_error(message);
    return NULL;
  }
  JytIoHandle *handle = value.as.io_handle_value;
  if (handle->poisoned) {
    char message[192];
    snprintf(message, sizeof(message), "%s on an io-handle whose ownership was moved to another actor via Io.into_actor; this reference is poisoned", operation);
    jyt_runtime_error(message);
    return NULL;
  }
  if (handle->io_kind == JYT_IO_PROCESS || handle->io_kind == JYT_IO_LISTENER || handle->io_kind == JYT_IO_UDP || handle->io_kind == JYT_IO_CANCEL || handle->io_kind == JYT_IO_MAPPING) {
    char message[160];
    snprintf(message, sizeof(message), "%s expects a readable/writable stream handle", operation);
    jyt_runtime_error(message);
    return NULL;
  }
  return handle;
}

static JytIoHandle *jyt_io_file_handle(JytValue value, const char *operation) {
  if (value.kind != JYT_IO_HANDLE || !value.as.io_handle_value || value.as.io_handle_value->io_kind != JYT_IO_FILE) {
    char message[160];
    snprintf(message, sizeof(message), "%s expects a file handle", operation);
    jyt_runtime_error(message);
    return NULL;
  }
  return value.as.io_handle_value;
}

static int jyt_io_origin_value(JytValue origin, int *whence) {
  if (origin.kind == JYT_STRING) {
    if (jyt_string_value_compare_cstr(&origin, "start") == 0) { *whence = SEEK_SET; return 1; }
    if (jyt_string_value_compare_cstr(&origin, "current") == 0) { *whence = SEEK_CUR; return 1; }
    if (jyt_string_value_compare_cstr(&origin, "end") == 0) { *whence = SEEK_END; return 1; }
  }
  return 0;
}

JytValue jyt_file_open_builtin(JytValue path_value, JytValue mode_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value, &mode_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!jyt_cstr_value_require(path_value, "file_open path_value") || !jyt_cstr_value_require(mode_value, "file_open mode_value")) {
    jyt_value_release(path_value); path_value = jyt_nil(); jyt_value_release(mode_value); mode_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  const char *c_mode = NULL;
  if (mode_value.kind == JYT_STRING) {
    if (jyt_string_value_compare_cstr(&mode_value, "read") == 0) c_mode = "rb";
    else if (jyt_string_value_compare_cstr(&mode_value, "write") == 0) c_mode = "wb";
    else if (jyt_string_value_compare_cstr(&mode_value, "append") == 0) c_mode = "ab+";
    else if (jyt_string_value_compare_cstr(&mode_value, "read_write") == 0) c_mode = "rb+";
    else if (jyt_string_value_compare_cstr(&mode_value, "create_read_write") == 0) c_mode = "wb+";
  }
  if (path_value.kind != JYT_STRING || !c_mode) {
    jyt_value_release(path_value); path_value = jyt_nil(); jyt_value_release(mode_value); mode_value = jyt_nil();
    { JytValue returned = jyt_io_error("invalid_file_mode", "Files.open expects a path and read/write/append/read_write/create_read_write mode"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  JytCstrLease lease;
  const char *path = jyt_cstr_lease_take(&lease, &path_value, "file_open path");
  if (!path) { jyt_value_release(path_value); path_value = jyt_nil(); jyt_value_release(mode_value); mode_value = jyt_nil(); { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; } }
  FILE *file = fopen(path, c_mode);
  if (!file) {
    char message[512];
    snprintf(message, sizeof(message), "could not open %s: %s", path, strerror(errno));
    jyt_cstr_lease_close(&lease); jyt_value_release(path_value); path_value = jyt_nil(); jyt_value_release(mode_value); mode_value = jyt_nil();
    { JytValue returned = jyt_io_error("file_open_failed", message); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  JytIoHandle *handle = jyt_io_handle_new(JYT_IO_FILE, fileno(file), file, path);
  jyt_cstr_lease_close(&lease); jyt_value_release(path_value); path_value = jyt_nil(); jyt_value_release(mode_value); mode_value = jyt_nil();
  { JytValue returned = jyt_result_ok_take(jyt_io_handle_value_take(handle)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_file_lock_exclusive_builtin(JytValue handle_value) {
  jyt_browser_capability_require("filesystem access");
  JytIoHandle *handle = jyt_io_file_handle(handle_value, "Files.lock_exclusive");
  if (!handle) { jyt_value_release(handle_value); return jyt_io_error("invalid_handle", "Files.lock_exclusive expects a file handle"); }
  pthread_mutex_lock(&handle->mutex);
  if (handle->closed || handle->fd < 0) {
    pthread_mutex_unlock(&handle->mutex);
    jyt_value_release(handle_value);
    return jyt_io_error("handle_closed", "Files.lock_exclusive cannot lock a closed handle");
  }
  int rc = flock(handle->fd, LOCK_EX | LOCK_NB);
  int saved = errno;
  pthread_mutex_unlock(&handle->mutex);
  jyt_value_release(handle_value);
  if (rc == 0) return jyt_result_ok_take(jyt_bool(1));
  if (saved == EWOULDBLOCK || saved == EAGAIN) return jyt_io_error("file_lock_busy", "exclusive file lock is already held");
  return jyt_io_error("file_lock_failed", strerror(saved));
}

JytValue jyt_io_open_mapping_builtin(JytValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "io_open_mapping path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  JytCstrLease lease;
  const char *path = path_value.kind == JYT_STRING ? jyt_cstr_lease_take(&lease, &path_value, "file path") : NULL;
  if (!path) {
    if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_io_error("invalid_path", "Files.open_mapping expects a path string"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    char message[512];
    snprintf(message, sizeof(message), "could not open %s: %s", path, strerror(errno));
    if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_io_error("file_open_failed", message); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 0) {
    close(fd);
    if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_io_error("file_stat_failed", "open_mapping could not stat file"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  size_t length = (size_t)st.st_size;
  JytBytesBacking *backing = NULL;
  if (length == 0) {
    backing = jyt_bytes_backing_new_owned(NULL, 0);
  } else {
    void *mapped = mmap(NULL, length, PROT_READ, MAP_PRIVATE, fd, 0);
    if (mapped == MAP_FAILED) {
      close(fd);
      if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
      { JytValue returned = jyt_io_error("mmap_failed", "open_mapping could not map file"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
    }
    backing = jyt_bytes_backing_new_mapped((unsigned char *)mapped, length);
  }
  close(fd);
  JytIoHandle *handle = jyt_io_handle_new(JYT_IO_MAPPING, -1, NULL, path);
  handle->mapping_backing = backing;
  handle->mapping_length = length;
  if (path) { jyt_cstr_lease_close(&lease); } jyt_value_release(path_value); path_value = jyt_nil();
  { JytValue returned = jyt_result_ok_take(jyt_io_handle_value_take(handle)); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

static JytIoHandle *jyt_io_mapping_handle(JytValue value, const char *operation) {
  if (value.kind != JYT_IO_HANDLE || !value.as.io_handle_value || value.as.io_handle_value->io_kind != JYT_IO_MAPPING) {
    char message[160];
    snprintf(message, sizeof(message), "%s expects a mapping handle", operation);
    jyt_runtime_error(message);
    return NULL;
  }
  return value.as.io_handle_value;
}

JytValue jyt_io_mapping_bytes_builtin(JytValue handle_value) {
  JytIoHandle *handle = jyt_io_mapping_handle(handle_value, "mapping_bytes");
  if (!handle) { jyt_value_release(handle_value); return jyt_io_error("invalid_handle", "invalid mapping handle"); }
  pthread_mutex_lock(&handle->mutex);
  if (handle->closed || !handle->mapping_backing) {
    pthread_mutex_unlock(&handle->mutex);
    jyt_value_release(handle_value);
    return jyt_io_error("handle_closed", "mapping is closed");
  }
  JytValue bytes = jyt_bytes_from_backing(handle->mapping_backing, 0, handle->mapping_length, 1);
  pthread_mutex_unlock(&handle->mutex);
  jyt_value_release(handle_value);
  return jyt_result_ok_take(bytes);
}

JytValue jyt_io_mapping_slice_builtin(JytValue handle_value, JytValue start_value, JytValue finish_value) {
  long start = start_value.kind == JYT_INT ? start_value.as.int_value : -1;
  long finish = finish_value.kind == JYT_INT ? finish_value.as.int_value : -1;
  JytIoHandle *handle = jyt_io_mapping_handle(handle_value, "mapping_slice");
  if (!handle || start < 0 || finish < start) {
    jyt_value_release(handle_value); jyt_value_release(start_value); jyt_value_release(finish_value);
    return jyt_io_error("invalid_range", "mapping_slice requires 0 <= start <= finish");
  }
  pthread_mutex_lock(&handle->mutex);
  if (handle->closed || !handle->mapping_backing) {
    pthread_mutex_unlock(&handle->mutex);
    jyt_value_release(handle_value); jyt_value_release(start_value); jyt_value_release(finish_value);
    return jyt_io_error("handle_closed", "mapping is closed");
  }
  size_t from = (size_t)start > handle->mapping_length ? handle->mapping_length : (size_t)start;
  size_t to = (size_t)finish > handle->mapping_length ? handle->mapping_length : (size_t)finish;
  JytValue bytes = jyt_bytes_from_backing(handle->mapping_backing, from, to - from, 1);
  pthread_mutex_unlock(&handle->mutex);
  jyt_value_release(handle_value); jyt_value_release(start_value); jyt_value_release(finish_value);
  return jyt_result_ok_take(bytes);
}

JytValue jyt_io_capabilities_builtin(JytValue handle_value) {
  JytIoHandle *handle = handle_value.kind == JYT_IO_HANDLE ? handle_value.as.io_handle_value : NULL;
  if (!handle) { jyt_value_release(handle_value); return jyt_io_error("invalid_handle", "capabilities expects an I/O handle"); }
  int readable = 0, writable = 0, seekable = 0, pollable = 0;
  const char *kind = "io";
  switch (handle->io_kind) {
  case JYT_IO_FILE: kind = "file"; readable = 1; writable = 1; seekable = 1; break;
  case JYT_IO_MAPPING: kind = "mapping"; readable = 1; seekable = 1; break;
  case JYT_IO_PIPE_READ: kind = "pipe_read"; readable = 1; pollable = 1; break;
  case JYT_IO_PIPE_WRITE: kind = "pipe_write"; writable = 1; pollable = 1; break;
  case JYT_IO_SOCKET: kind = "tcp"; readable = 1; writable = 1; pollable = 1; break;
  case JYT_IO_TLS: kind = "tls"; readable = 1; writable = 1; pollable = 1; break;
  case JYT_IO_LISTENER: kind = "listener"; pollable = 1; break;
  case JYT_IO_UDP: kind = "udp"; readable = 1; writable = 1; pollable = 1; break;
  case JYT_IO_CANCEL: kind = "cancel"; readable = 1; pollable = 1; break;
  case JYT_IO_PROCESS: kind = "process"; break;
  }
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string(kind));
  jyt_json_object_set_take(out, "readable", jyt_bool(readable));
  jyt_json_object_set_take(out, "writable", jyt_bool(writable));
  jyt_json_object_set_take(out, "seekable", jyt_bool(seekable));
  jyt_json_object_set_take(out, "closable", jyt_bool(handle->io_kind != JYT_IO_PROCESS));
  jyt_json_object_set_take(out, "pollable", jyt_bool(pollable));
  jyt_json_object_set_take(out, "deadline_aware", jyt_bool(pollable));
  jyt_json_object_set_take(out, "closed", jyt_bool(handle->closed));
  jyt_value_release(handle_value);
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JYT_RT_INTERNAL ssize_t jyt_io_read_once(JytIoHandle *handle, unsigned char *buffer, size_t length) {
  jyt_turn_flush_sends();
  /* fread waits for `length` bytes or end of file; on a pipe that blocks a line protocol until the writer closes. */
  if (handle->file && handle->file_regular) return (ssize_t)fread(buffer, 1, length, handle->file);
#if !defined(JYT_RUNTIME_NO_TLS_HANDLE)
  if (handle->io_kind == JYT_IO_TLS && handle->tls_state) return handle->tls_state->ops->read(handle->tls_state, buffer, length);
#endif
  if (handle->io_kind == JYT_IO_SOCKET && !handle->file && handle->fd >= 0) {
    long tmo = handle->timeout_ms > 0 ? handle->timeout_ms : -1;
    int ready = jyt_wait_fd_readable(handle->fd, tmo);
    if (ready == 0) { errno = EAGAIN; return -1; }
    if (ready < 0) return -1;
  }
  ssize_t got;
  do { got = read(handle->fd, buffer, length); } while (got < 0 && errno == EINTR);
  return got;
}

/* File handles read through a read-ahead buffer (the shape of Go's bufio.Scanner, Rust's BufReader and glibc's
 * getdelim): one fread fills up to JYT_IO_READ_AHEAD bytes, delimiter scans use memchr over the buffer, and every
 * reader drains it before reading again. A FILE on a pipe or terminal fills with one short read(2), so a line
 * arrives as soon as it is written. Sockets read directly, because readiness polling cannot see buffered bytes. */
#define JYT_IO_READ_AHEAD 65536

JYT_RT_INTERNAL size_t jyt_io_unread(const JytIoHandle *handle) {
  return handle->rbuf ? handle->rbuf_end - handle->rbuf_start : 0;
}

/* Refill an empty read-ahead buffer: the byte count, 0 at end of file, -1 on a read error. */
static ssize_t jyt_io_fill(JytIoHandle *handle) {
  if (!handle->rbuf) handle->rbuf = (unsigned char *)jyt_xmalloc(JYT_IO_READ_AHEAD);
  handle->rbuf_start = handle->rbuf_end = 0;
  ssize_t got = jyt_io_read_once(handle, handle->rbuf, JYT_IO_READ_AHEAD);
  if (got == 0 && handle->file_regular && ferror(handle->file)) { clearerr(handle->file); return -1; }
  if (got > 0) handle->rbuf_end = (size_t)got;
  return got;
}

/* Up to `length` bytes for a reader: buffered bytes first; a large read of an empty buffer goes straight to the file. */
static ssize_t jyt_io_take(JytIoHandle *handle, unsigned char *buffer, size_t length) {
  if (!handle->file) return jyt_io_read_once(handle, buffer, length);
  if (jyt_io_unread(handle) == 0) {
    if (length >= JYT_IO_READ_AHEAD) return jyt_io_read_once(handle, buffer, length);
    ssize_t got = jyt_io_fill(handle);
    if (got <= 0) return got;
  }
  size_t count = jyt_io_unread(handle) < length ? jyt_io_unread(handle) : length;
  memcpy(buffer, handle->rbuf + handle->rbuf_start, count);
  handle->rbuf_start += count;
  return (ssize_t)count;
}

/* Drop read-ahead bytes before the file position is used for anything else (seek, tell, write). */
static void jyt_io_discard_read_ahead(JytIoHandle *handle) {
  size_t unread = jyt_io_unread(handle);
  if (unread && handle->file) fseek(handle->file, -(long)unread, SEEK_CUR);
  handle->rbuf_start = handle->rbuf_end = 0;
}

static void jyt_io_line_append(JytBuffer *out, size_t limit, const unsigned char *bytes, size_t length) {
  if (out->prefix) {
    jyt_buffer_append_slice(out, (const char *)bytes, length);
    return;
  }
  if (out->length + length + 1 > out->capacity) {
    size_t grown = out->capacity ? out->capacity : 128;
    while (grown < out->length + length + 1) grown *= 2;
    if (grown > limit + 1) grown = limit + 1;
    out->data = (char *)realloc(out->data, grown);
    if (!out->data) abort();
    out->capacity = grown;
  }
  memcpy(out->data + out->length, bytes, length);
  out->length += length;
}

/* Read up to `delimiter`, with at most `limit` bytes of content. keep_delimiter stores the delimiter and counts it
 * toward the limit (read_until); otherwise it is consumed but neither stored nor counted (read_line). out->data is
 * NUL-terminated. String output reserves an SDS header; Bytes output remains raw malloc storage.
 * Answers 1 when the delimiter was found, 0 at end of file or the limit, -1 on error. */
static int jyt_io_read_delimited(JytIoHandle *handle, unsigned char delimiter, size_t limit, int keep_delimiter, int string_output, JytBuffer *out) {
  if (string_output) jyt_buffer_init_sds(out);
  else {
    memset(out, 0, sizeof(*out));
    jyt_io_line_append(out, limit, (const unsigned char *)"", 0);
  }
  while (out->length < limit) {
    if (!handle->file) {
      unsigned char ch = 0;
      ssize_t got = jyt_io_read_once(handle, &ch, 1);
      if (got < 0) { (out->data)[out->length] = '\0'; return -1; }
      if (got == 0) { handle->eof = 1; break; }
      if (ch == delimiter && !keep_delimiter) { (out->data)[out->length] = '\0'; return 1; }
      jyt_io_line_append(out, limit, &ch, 1);
      if (ch == delimiter) { (out->data)[out->length] = '\0'; return 1; }
      continue;
    }
    if (jyt_io_unread(handle) == 0) {
      ssize_t got = jyt_io_fill(handle);
      if (got < 0) { (out->data)[out->length] = '\0'; return -1; }
      if (got == 0) { handle->eof = 1; break; }
    }
    const unsigned char *start = handle->rbuf + handle->rbuf_start;
    size_t window = jyt_io_unread(handle);
    if (window > limit - out->length) window = limit - out->length;
    const unsigned char *hit = (const unsigned char *)memchr(start, delimiter, window);
    if (hit) {
      size_t content = (size_t)(hit - start);
      jyt_io_line_append(out, limit, start, content + (keep_delimiter ? 1 : 0));
      handle->rbuf_start += content + 1;
      (out->data)[out->length] = '\0';
      return 1;
    }
    jyt_io_line_append(out, limit, start, window);
    handle->rbuf_start += window;
  }
  (out->data)[out->length] = '\0';
  return 0;
}

#if !defined(JYT_RUNTIME_NO_TLS_HANDLE)
JYT_RT_INTERNAL int jyt_io_tls_pending(JytIoHandle *handle) {
  if (!handle || handle->io_kind != JYT_IO_TLS || !handle->tls_state || !handle->tls_state->ops) return 0;
  int pending = 0;
  pthread_mutex_lock(&handle->mutex);
  if (!handle->closed) pending = handle->tls_state->ops->pending(handle->tls_state);
  pthread_mutex_unlock(&handle->mutex);
  return pending > 0;
}
#else
/* No handle can be JYT_IO_TLS here, so buffered-TLS readiness is constantly false. Keeping the
 * predicate (rather than editing its three call sites) keeps the reactor identical on every target. */
JYT_RT_INTERNAL int jyt_io_tls_pending(JytIoHandle *handle) { (void)handle; return 0; }
#endif

JYT_RT_INTERNAL ssize_t jyt_io_write_once(JytIoHandle *handle, const unsigned char *buffer, size_t length) {
  if (handle->file) {
    /* A write goes where the reader is, not where the read-ahead stopped. */
    if (handle->rbuf && handle->rbuf_end > handle->rbuf_start) fseek(handle->file, -(long)(handle->rbuf_end - handle->rbuf_start), SEEK_CUR);
    if (handle->rbuf) handle->rbuf_start = handle->rbuf_end = 0;
    return (ssize_t)fwrite(buffer, 1, length, handle->file);
  }
#if !defined(JYT_RUNTIME_NO_TLS_HANDLE)
  if (handle->io_kind == JYT_IO_TLS && handle->tls_state) return handle->tls_state->ops->write(handle->tls_state, buffer, length);
#endif
  ssize_t wrote;
  do { wrote = write(handle->fd, buffer, length); } while (wrote < 0 && errno == EINTR);
  return wrote;
}

static inline int jyt_io_stream_is_open(const JytIoHandle *handle) {
  if (!handle || handle->closed) return 0;
  if (handle->file || handle->fd >= 0) return 1;
#if !defined(JYT_RUNTIME_NO_TLS_HANDLE)
  if (handle->io_kind == JYT_IO_TLS && handle->tls_state) return 1;
#endif
  return 0;
}

static JytValue jyt_stream_read_common(JytValue handle_value, JytValue count_value, int exact) {
  JytIoHandle *handle = jyt_io_stream_handle(handle_value, exact ? "read_exact" : "read");
  long requested = count_value.kind == JYT_INT ? count_value.as.int_value : -1;
  if (!handle || requested < 0) {
    jyt_value_release(handle_value); jyt_value_release(count_value);
    return jyt_io_error("invalid_read", "read expects a non-negative byte count");
  }
  pthread_mutex_lock(&handle->mutex);
  if (!jyt_io_stream_is_open(handle)) {
    pthread_mutex_unlock(&handle->mutex);
    jyt_value_release(handle_value); jyt_value_release(count_value);
    return jyt_io_error("stream_closed", "read on closed stream");
  }
  size_t req_size = (size_t)requested;
  size_t cap = req_size < JYT_IO_READ_AHEAD ? req_size : (size_t)JYT_IO_READ_AHEAD;
  JytBytesBacking *backing = jyt_bytes_backing_new_uninit(cap);
  size_t total = 0;
  int failed = 0;
  while (total < req_size) {
    if (total == cap) {
      size_t next_cap = cap <= req_size / 4 ? cap * 4 : req_size;
      backing->base = (unsigned char *)jyt_xrealloc(backing->base, next_cap);
      cap = next_cap;
      backing->length = cap;
    }
    size_t want = req_size - total;
    if (want > cap - total) want = cap - total;
    ssize_t got = jyt_io_take(handle, backing->base + total, want);
    if (got < 0) { failed = 1; break; }
    total += (size_t)got;
    if (got == 0) { handle->eof = 1; break; }
    if (!exact && (!handle->file || !handle->file_regular || (size_t)got < want)) break;
  }
  if (handle->file) {
    handle->eof = feof(handle->file) && jyt_io_unread(handle) == 0 ? 1 : handle->eof;
    if (ferror(handle->file)) { failed = 1; clearerr(handle->file); }
  }
  int eof = handle->eof;
  pthread_mutex_unlock(&handle->mutex);
  jyt_value_release(handle_value); jyt_value_release(count_value);
  if (failed) {
    jyt_bytes_backing_release(backing);
    return jyt_io_error("stream_read_failed", "stream read failed");
  }
  if (total == 0 && backing->base) {
    free(backing->base);
    backing->base = NULL;
  } else if (total > 0 && total < cap / 2) {
    unsigned char *shrunk = (unsigned char *)realloc(backing->base, total);
    if (shrunk) backing->base = shrunk;
  }
  backing->length = total;
  JytValue bytes = jyt_bytes_from_backing(backing, 0, total, 0);
  if (exact && total != req_size) {
    JytJsonObject *partial = jyt_json_object_new();
    jyt_json_object_set_take(partial, "data", bytes);
    jyt_json_object_set_take(partial, "count", jyt_int((long)total));
    jyt_json_object_set_take(partial, "eof", jyt_bool(1));
    return jyt_result_error_with_value_take("unexpected_eof", "read_exact reached EOF", jyt_json_value_take(partial));
  }
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "data", bytes);
  jyt_json_object_set_take(out, "count", jyt_int((long)total));
  jyt_json_object_set_take(out, "eof", jyt_bool(eof));
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JytValue jyt_stream_read_builtin(JytValue handle, JytValue max_bytes) { return jyt_stream_read_common(handle, max_bytes, 0); }
JytValue jyt_stream_read_exact_builtin(JytValue handle, JytValue count) { return jyt_stream_read_common(handle, count, 1); }

JytValue jyt_stream_read_until_builtin(JytValue handle_value, JytValue delimiter_value, JytValue limit_value) {
  JytIoHandle *handle = jyt_io_stream_handle(handle_value, "read_until");
  long delimiter = delimiter_value.kind == JYT_INT ? delimiter_value.as.int_value : -1;
  long limit = limit_value.kind == JYT_INT ? limit_value.as.int_value : -1;
  if (!handle || delimiter < 0 || delimiter > 255 || limit <= 0) {
    jyt_value_release(handle_value); jyt_value_release(delimiter_value); jyt_value_release(limit_value);
    return jyt_io_error("invalid_read_until", "read_until expects a byte delimiter and positive limit");
  }
  pthread_mutex_lock(&handle->mutex);
  if (!jyt_io_stream_is_open(handle)) {
    pthread_mutex_unlock(&handle->mutex);
    jyt_value_release(handle_value); jyt_value_release(delimiter_value); jyt_value_release(limit_value);
    return jyt_io_error("stream_closed", "read_until on closed stream");
  }
  JytBuffer buffer;
  int status = jyt_io_read_delimited(handle, (unsigned char)delimiter, (size_t)limit, 1, 0, &buffer);
  size_t count = buffer.length;
  int found = status == 1;
  int failed = status < 0;
  int eof = handle->eof;
  int too_long = count == (size_t)limit && !found && !eof;
  pthread_mutex_unlock(&handle->mutex);
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "data", jyt_bytes_from_parts((unsigned char *)buffer.data, count));
  jyt_json_object_set_take(out, "count", jyt_int((long)count));
  jyt_json_object_set_take(out, "eof", jyt_bool(eof));
  jyt_json_object_set_take(out, "delimiter_found", jyt_bool(found));
  free(buffer.data);
  jyt_value_release(handle_value); jyt_value_release(delimiter_value); jyt_value_release(limit_value);
  if (failed) return jyt_result_error_with_value_take("stream_read_failed", "read_until failed", jyt_json_value_take(out));
  if (too_long) return jyt_result_error_with_value_take("frame_too_large", "read_until exceeded its limit", jyt_json_value_take(out));
  return jyt_result_ok_take(jyt_json_value_take(out));
}

static JytValue jyt_stream_read_line_borrowed(JytValue handle_value, JytValue limit_value) {
  static const char *const line_keys[3] = {"data", "eof", "count"};
  JytIoHandle *handle = jyt_io_stream_handle(handle_value, "read_line");
  long limit = limit_value.kind == JYT_INT ? limit_value.as.int_value : -1;
  if (!handle || limit <= 0) return jyt_io_error("invalid_line_limit", "read_line expects a positive limit");
  int need_lock = __builtin_expect(atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) != 0, 0);
  if (need_lock) pthread_mutex_lock(&handle->mutex);
  if (!jyt_io_stream_is_open(handle)) { if (need_lock) pthread_mutex_unlock(&handle->mutex); return jyt_io_error("stream_closed", "read_line on closed stream"); }
  if (handle->file) {
    if (jyt_io_unread(handle) == 0) {
      ssize_t got = jyt_io_fill(handle);
      if (got <= 0) {
        if (got == 0) handle->eof = 1;
        int eof = handle->eof;
        if (need_lock) pthread_mutex_unlock(&handle->mutex);
        JytJsonObject *out = jyt_json_shaped_new_uninit(line_keys, 3);
        JytValue *fields = jyt_json_shaped_values(out);
        fields[0] = jyt_string_from_str_owned(jyt_str_empty());
        fields[1] = jyt_bool(eof);
        fields[2] = jyt_int(0);
        if (got < 0) return jyt_result_error_with_value_take("stream_read_failed", "stream read failed", jyt_json_value_take(out));
        return jyt_result_ok_take(jyt_json_value_take(out));
      }
    }
    const unsigned char *start = handle->rbuf + handle->rbuf_start;
    size_t window = jyt_io_unread(handle);
    if (window > (size_t)limit) window = (size_t)limit;
    const unsigned char *hit = (const unsigned char *)memchr(start, '\n', window);
    if (hit) {
      size_t count = (size_t)(hit - start);
      jyt_string_cap_require(count);
      JytStr line_str;
      int eof;
      if (count <= JYT_STR_INLINE_MAX) {
        line_str = jyt_str_empty();
        line_str.length = (uint32_t)count;
        if (count) memcpy(line_str.bytes, start, count);
        handle->rbuf_start += count + 1;
        eof = handle->eof;
        if (need_lock) pthread_mutex_unlock(&handle->mutex);
      } else {
        size_t align = sizeof(void *) * 2;
        size_t bytes = (sizeof(JytStringBacking) + count + 1 + (align - 1)) & ~(align - 1);
        JytStringBacking *backing = (JytStringBacking *)jyt_small_take(bytes);
        if (!backing) { fprintf(stderr, "hey: out of memory\n"); abort(); }
        char *dst = (char *)(backing + 1);
        memcpy(dst, start, count);
        dst[count] = '\0';
        handle->rbuf_start += count + 1;
        eof = handle->eof;
        if (need_lock) pthread_mutex_unlock(&handle->mutex);
        jyt_alloc_note_strdup(count + 1);
        if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_STRING_BACKINGS_MADE, 1);
        atomic_init(&backing->refs, 1);
        backing->cap_origin = 0;
        backing->base = dst;
        backing->length = count;
        jyt_string_backing_set(backing, bytes - sizeof(JytStringBacking) - 1, JYT_STRING_ORIGIN_INLINE);
        line_str = jyt_str_adopt_sds(dst);
      }
      JytJsonObject *out = jyt_json_shaped_new_uninit(line_keys, 3);
      JytValue *fields = jyt_json_shaped_values(out);
      fields[0] = jyt_string_from_str_owned(line_str);
      fields[1] = jyt_bool(eof);
      fields[2] = jyt_int((long)count);
      return jyt_result_ok_take(jyt_json_value_take(out));
    }
  }
  if (!need_lock) pthread_mutex_lock(&handle->mutex);
  JytBuffer buffer;
  int status = jyt_io_read_delimited(handle, '\n', (size_t)limit, 0, 1, &buffer);
  size_t count = buffer.length;
  int saw_newline = status == 1;
  int failed = status < 0;
  int too_long = count == (size_t)limit && !saw_newline && !handle->eof;
  int eof = handle->eof;
  pthread_mutex_unlock(&handle->mutex);
  /* The heap-prefix producer becomes the canonical SDS directly. Short Strings copy
   * inline and release it; longer Strings take its single owned backing. */
  JytJsonObject *out = jyt_json_shaped_new(line_keys, 3);
  JytValue *fields = jyt_json_shaped_values(out);
  jyt_string_cap_require(count);
  fields[0] = jyt_string_from_str_owned(jyt_str_adopt_sds(jyt_buffer_finish_sds(&buffer)));
  fields[1] = jyt_bool(eof);
  fields[2] = jyt_int((long)count);
  if (failed) { JytValue value = jyt_json_value_take(out); return jyt_result_error_with_value_take("stream_read_failed", "stream read failed", value); }
  if (too_long) return jyt_result_error_with_value_take("line_too_long", "read_line exceeded its limit", jyt_json_value_take(out));
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JYT_RT_INTERNAL int jyt_io_bytes_view(const JytValue *value, const unsigned char **data, size_t *length, char **owned) {
  *owned = NULL;
  if (value->kind == JYT_BYTES) { *data = jyt_bytes_value_data(value); *length = jyt_bytes_value_length(value); return 1; }
  if (value->kind == JYT_STRING) { *data = (const unsigned char *)jyt_string_value_data(value); *length = jyt_string_length(value); return 1; }
  return 0;
}

/* A checked write to stdout() or stderr(): the bytes go through the same locked stream `says` and `warn` use, then
 * the stream is flushed, so a closed or full stream answers an error Result instead of a written count. */
static JytValue jyt_stream_write_standard(FILE *stream, JytValue handle_value, JytValue data_value, int all) {
  const unsigned char *data = NULL; size_t length = 0; char *owned = NULL;
  jyt_value_release(handle_value);
  if (!jyt_io_bytes_view(&data_value, &data, &length, &owned)) {
    jyt_value_release(data_value); free(owned);
    return jyt_io_error("invalid_write", "write expects bytes or text");
  }
  pthread_mutex_lock(&jyt_stdout_mutex);
  size_t total = length > 0 ? fwrite(data, 1, length, stream) : 0;
  int failed = fflush(stream) != 0 || ferror(stream);
  if (failed) clearerr(stream);
  pthread_mutex_unlock(&jyt_stdout_mutex);
  jyt_value_release(data_value); free(owned);
  if (failed || (all && total != length)) return jyt_io_error("stream_write_failed", "stream write failed");
  return jyt_result_ok_take(jyt_int((long)total));
}

static JytValue jyt_stream_write_common(JytValue handle_value, JytValue data_value, int all) {
  if (jyt_value_is_string_literal(handle_value, "stdout")) return jyt_stream_write_standard(stdout, handle_value, data_value, all);
  if (jyt_value_is_string_literal(handle_value, "stderr")) return jyt_stream_write_standard(stderr, handle_value, data_value, all);
  JytIoHandle *handle = jyt_io_stream_handle(handle_value, all ? "write_all" : "write");
  const unsigned char *data = NULL; size_t length = 0; char *owned = NULL;
  if (!handle || !jyt_io_bytes_view(&data_value, &data, &length, &owned)) {
    jyt_value_release(handle_value); jyt_value_release(data_value); free(owned);
    return jyt_io_error("invalid_write", "write expects bytes or text");
  }
  pthread_mutex_lock(&handle->mutex);
  if (!jyt_io_stream_is_open(handle)) { pthread_mutex_unlock(&handle->mutex); jyt_value_release(handle_value); jyt_value_release(data_value); free(owned); return jyt_io_error("stream_closed", "write on closed stream"); }
  size_t total = 0;
  int failed = 0;
  while (total < length) {
    ssize_t wrote = jyt_io_write_once(handle, data + total, length - total);
    if (wrote < 0) { failed = 1; break; }
    total += (size_t)wrote;
    if (!all || wrote == 0) break;
  }
  if (handle->file && ferror(handle->file)) failed = 1;
  pthread_mutex_unlock(&handle->mutex);
  jyt_value_release(handle_value); jyt_value_release(data_value); free(owned);
  if (failed || (all && total != length)) return jyt_io_error("stream_write_failed", "stream write failed");
  return jyt_result_ok_take(jyt_int((long)total));
}

JytValue jyt_stream_write_builtin(JytValue handle, JytValue value) { return jyt_stream_write_common(handle, value, 0); }
JytValue jyt_stream_write_all_builtin(JytValue handle, JytValue value) { return jyt_stream_write_common(handle, value, 1); }

JytValue jyt_stream_flush_builtin(JytValue handle_value) {
  if (jyt_value_is_string_literal(handle_value, "stdout")) {
    jyt_value_release(handle_value);
    pthread_mutex_lock(&jyt_stdout_mutex);
    int ok = fflush(stdout) == 0 && !ferror(stdout);
    if (!ok) clearerr(stdout);
    pthread_mutex_unlock(&jyt_stdout_mutex);
    return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("flush_failed", "stream flush failed");
  }
  if (jyt_value_is_string_literal(handle_value, "stderr")) {
    jyt_value_release(handle_value);
    pthread_mutex_lock(&jyt_stdout_mutex);
    int ok = fflush(stderr) == 0 && !ferror(stderr);
    if (!ok) clearerr(stderr);
    pthread_mutex_unlock(&jyt_stdout_mutex);
    return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("flush_failed", "stream flush failed");
  }
  JytIoHandle *handle = jyt_io_stream_handle(handle_value, "flush");
  if (!handle) { jyt_value_release(handle_value); return jyt_io_error("invalid_handle", "flush expects a stream handle"); }
  pthread_mutex_lock(&handle->mutex);
  int ok = jyt_io_stream_is_open(handle) && (handle->file ? fflush(handle->file) == 0 : 1);
  pthread_mutex_unlock(&handle->mutex);
  jyt_value_release(handle_value);
  return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("flush_failed", "stream flush failed");
}

JytValue jyt_stream_close_builtin(JytValue handle_value) {
  JytIoHandle *handle = handle_value.kind == JYT_IO_HANDLE ? handle_value.as.io_handle_value : NULL;
  if (!handle || handle->io_kind == JYT_IO_PROCESS) { jyt_value_release(handle_value); return jyt_io_error("invalid_handle", "close expects a live I/O handle"); }
  pthread_mutex_lock(&handle->mutex);
  int ok = 1;
  if (!handle->closed) {
    if (handle->tls_state) { /* client/server TLS connections and TLS listeners all carry ctx/ssl here */
      jyt_tls_state_release(handle->tls_state);
      handle->tls_state = NULL;
    }
    if (handle->file) { ok = fclose(handle->file) == 0; handle->file = NULL; handle->fd = -1; }
    else if (handle->fd >= 0) {
      if (jyt_rt_actor_ops && jyt_rt_actor_ops->netpoller_cancel_fd) {
        jyt_rt_actor_ops->netpoller_cancel_fd(handle->fd);
      }
      ok = close(handle->fd) == 0;
      handle->fd = -1;
    }
    free(handle->rbuf);
    handle->rbuf = NULL;
    handle->rbuf_start = handle->rbuf_end = 0;
    if (handle->io_kind == JYT_IO_CANCEL && handle->pid >= 0) { if (close((int)handle->pid) != 0) ok = 0; handle->pid = -1; }
    if (handle->io_kind == JYT_IO_MAPPING && handle->mapping_backing) {
      jyt_bytes_backing_release(handle->mapping_backing);
      handle->mapping_backing = NULL;
      handle->mapping_length = 0;
    }
    handle->closed = 1;
  }
  pthread_mutex_unlock(&handle->mutex);
  jyt_value_release(handle_value);
  return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("close_failed", "I/O handle close failed");
}

JytValue jyt_stream_eof_builtin(JytValue handle_value) {
  JytIoHandle *handle = jyt_io_stream_handle(handle_value, "eof?");
  int eof = handle ? handle->eof : 0;
  jyt_value_release(handle_value);
  return jyt_bool(eof);
}

JytValue jyt_stream_closed_builtin(JytValue handle_value) {
  JytIoHandle *handle = handle_value.kind == JYT_IO_HANDLE ? handle_value.as.io_handle_value : NULL;
  if (!handle) jyt_runtime_error("closed? expects an I/O handle");
  int closed = handle ? handle->closed : 1;
  jyt_value_release(handle_value);
  return jyt_bool(closed);
}

/* Io.terminal?(stream): whether stdin(), stdout() or stderr() is attached to an interactive terminal. The operating
 * system is the only source of this fact: POSIX answers through isatty, Win32 through the console mode of the standard
 * handle, and a profile with no console (browser) answers false. */
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
static int jyt_stdin_termios_saved = 0;
static struct termios jyt_stdin_termios_original;
#endif

JytValue jyt_io_terminal_builtin(JytValue stream_value) {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
  if (jyt_value_is_string_literal(stream_value, "stdin_raw")) {
    jyt_value_release(stream_value);
    if (!jyt_stdin_termios_saved) {
      if (tcgetattr(STDIN_FILENO, &jyt_stdin_termios_original) != 0) return jyt_bool(0);
      jyt_stdin_termios_saved = 1;
    }
    struct termios raw = jyt_stdin_termios_original;
    raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    return jyt_bool(tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0);
  }
  if (jyt_value_is_string_literal(stream_value, "stdin_cooked")) {
    jyt_value_release(stream_value);
    if (!jyt_stdin_termios_saved) return jyt_bool(0);
    return jyt_bool(tcsetattr(STDIN_FILENO, TCSANOW, &jyt_stdin_termios_original) == 0);
  }
#endif
  int stream = jyt_value_is_string_literal(stream_value, "stdin") ? 0 : jyt_value_is_string_literal(stream_value, "stdout") ? 1 : jyt_value_is_string_literal(stream_value, "stderr") ? 2 : -1;
  jyt_value_release(stream_value);
  if (stream < 0) {
    jyt_runtime_error("Io.terminal? expects stdin(), stdout() or stderr()");
    return jyt_bool(0);
  }
  if (jyt_browser_capability_profile_enabled()) return jyt_bool(0);
#if defined(_WIN32)
  return jyt_bool(jyt_win_standard_stream_is_console(stream));
#else
  return jyt_bool(isatty(stream) == 1);
#endif
}

JytValue jyt_stream_set_timeout_builtin(JytValue handle_value, JytValue timeout_value) {
  JytIoHandle *handle = jyt_io_stream_handle(handle_value, "set_timeout");
  long timeout = timeout_value.kind == JYT_INT ? timeout_value.as.int_value : -1;
  if (!handle || timeout < 0) { jyt_value_release(handle_value); jyt_value_release(timeout_value); return jyt_io_error("invalid_timeout", "set_timeout expects non-negative milliseconds"); }
  handle->timeout_ms = timeout;
  jyt_value_release(handle_value); jyt_value_release(timeout_value);
  return jyt_result_ok_take(jyt_int(timeout));
}

JytValue jyt_file_seek_builtin(JytValue handle_value, JytValue offset_value, JytValue origin_value) {
  if (!jyt_cstr_value_require(origin_value, "file_seek origin_value")) {
    jyt_value_release(handle_value); jyt_value_release(offset_value); jyt_value_release(origin_value);
    return jyt_nil();
  }

  JytIoHandle *handle = jyt_io_file_handle(handle_value, "seek");
  long offset = offset_value.kind == JYT_INT ? offset_value.as.int_value : 0;
  int whence = SEEK_SET;
  if (!handle || !jyt_io_origin_value(origin_value, &whence)) { jyt_value_release(handle_value); jyt_value_release(offset_value); jyt_value_release(origin_value); return jyt_io_error("invalid_seek", "seek expects start/current/end origin"); }
  pthread_mutex_lock(&handle->mutex);
  if (!handle->closed && handle->file) jyt_io_discard_read_ahead(handle);
  int ok = !handle->closed && handle->file && fseek(handle->file, offset, whence) == 0;
  if (ok) handle->eof = 0;
  pthread_mutex_unlock(&handle->mutex);
  jyt_value_release(handle_value); jyt_value_release(offset_value); jyt_value_release(origin_value);
  return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("seek_failed", "file seek failed");
}

JytValue jyt_file_tell_builtin(JytValue handle_value) {
  JytIoHandle *handle = jyt_io_file_handle(handle_value, "tell");
  long position = -1;
  if (handle) { pthread_mutex_lock(&handle->mutex); if (!handle->closed && handle->file) position = ftell(handle->file) - (long)jyt_io_unread(handle); pthread_mutex_unlock(&handle->mutex); }
  jyt_value_release(handle_value);
  return position >= 0 ? jyt_result_ok_take(jyt_int(position)) : jyt_io_error("tell_failed", "file tell failed");
}

JytValue jyt_file_read_at_builtin(JytValue handle_value, JytValue offset_value, JytValue count_value) {
  JytIoHandle *handle = jyt_io_file_handle(handle_value, "read_at");
  long offset = offset_value.kind == JYT_INT ? offset_value.as.int_value : -1;
  long count = count_value.kind == JYT_INT ? count_value.as.int_value : -1;
  if (!handle || offset < 0 || count < 0 || handle->closed || handle->fd < 0) { jyt_value_release(handle_value); jyt_value_release(offset_value); jyt_value_release(count_value); return jyt_io_error("invalid_read_at", "read_at expects open file and non-negative offset/count"); }
  size_t requested = (size_t)count;
  size_t cap = requested < JYT_IO_READ_AHEAD ? requested : (size_t)JYT_IO_READ_AHEAD;
  JytBytesBacking *backing = jyt_bytes_backing_new_uninit(cap);
  size_t total = 0;
  while (total < requested) {
    if (total == cap) {
      size_t next_cap = cap <= requested / 4 ? cap * 4 : requested;
      backing->base = (unsigned char *)jyt_xrealloc(backing->base, next_cap);
      cap = next_cap;
      backing->length = cap;
    }
    size_t want = requested - total;
    if (want > cap - total) want = cap - total;
    ssize_t n = pread(handle->fd, backing->base + total, want, (off_t)(offset + (long)total));
    if (n > 0) total += (size_t)n;
    else if (n < 0 && errno == EINTR) continue;
    else break;
  }
  if (total == 0 && backing->base) {
    free(backing->base);
    backing->base = NULL;
  } else if (total > 0 && total < cap / 2) {
    unsigned char *shrunk = (unsigned char *)realloc(backing->base, total);
    if (shrunk) backing->base = shrunk;
  }
  backing->length = total;
  JytValue data = jyt_bytes_from_backing(backing, 0, total, 0);
  jyt_value_release(handle_value); jyt_value_release(offset_value); jyt_value_release(count_value);
  JytJsonObject *out = jyt_json_object_new(); jyt_json_object_set_take(out, "data", data); jyt_json_object_set_take(out, "count", jyt_int((long)total)); jyt_json_object_set_take(out, "eof", jyt_bool(total < requested));
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JytValue jyt_file_write_at_builtin(JytValue handle_value, JytValue offset_value, JytValue data_value) {
  JytIoHandle *handle = jyt_io_file_handle(handle_value, "write_at");
  long offset = offset_value.kind == JYT_INT ? offset_value.as.int_value : -1;
  const unsigned char *data = NULL; size_t length = 0; char *owned = NULL;
  if (!handle || offset < 0 || handle->closed || handle->fd < 0 || !jyt_io_bytes_view(&data_value, &data, &length, &owned)) { jyt_value_release(handle_value); jyt_value_release(offset_value); jyt_value_release(data_value); free(owned); return jyt_io_error("invalid_write_at", "write_at expects open file, offset, and bytes/text"); }
  size_t total = 0; while (total < length) { ssize_t n = pwrite(handle->fd, data + total, length - total, (off_t)(offset + (long)total)); if (n > 0) total += (size_t)n; else if (n < 0 && errno == EINTR) continue; else break; }
  jyt_value_release(handle_value); jyt_value_release(offset_value); jyt_value_release(data_value); free(owned);
  return total == length ? jyt_result_ok_take(jyt_int((long)total)) : jyt_io_error("write_at_failed", "positioned file write failed");
}

JytValue jyt_file_truncate_builtin(JytValue handle_value, JytValue size_value) {
  JytIoHandle *handle = jyt_io_file_handle(handle_value, "truncate"); long size = size_value.kind == JYT_INT ? size_value.as.int_value : -1;
  int ok = handle && !handle->closed && handle->fd >= 0 && size >= 0 && ftruncate(handle->fd, (off_t)size) == 0;
  jyt_value_release(handle_value); jyt_value_release(size_value);
  return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("truncate_failed", "file truncate failed");
}

JytValue jyt_file_sync_builtin(JytValue handle_value) {
  JytIoHandle *handle = jyt_io_file_handle(handle_value, "sync"); int ok = 0;
  if (handle && !handle->closed && handle->fd >= 0) { pthread_mutex_lock(&handle->mutex); ok = (!handle->file || fflush(handle->file) == 0) && fsync(handle->fd) == 0; pthread_mutex_unlock(&handle->mutex); }
  jyt_value_release(handle_value);
  return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("sync_failed", "file sync failed");
}

/* File-staging primitives: durable publication without Python or shell. */

static int hpkg_fsync_parent(const char *path){char *copy=jyt_strdup(path);char *slash=strrchr(copy,'/');const char *dir=".";if(slash){if(slash==copy)slash[1]=0;else *slash=0;dir=copy;}int fd=open(dir,O_RDONLY);int ok=fd>=0&&fsync(fd)==0;if(fd>=0)close(fd);free(copy);return ok;}
static int hpkg_atomic_range(const char *path,const char *text,size_t len,char *error,size_t error_len){
  if(!jyt_mkdir_p_for_file(path)){snprintf(error,error_len,"atomic_parent_failed");return 0;}char *copy=jyt_strdup(path),*slash=strrchr(copy,'/');const char *dir=".";const char *base=copy;if(slash){*slash=0;dir=*copy?copy:"/";base=slash+1;}size_t n=strlen(dir)+strlen(base)+32;char *tmpl=(char*)jyt_xmalloc(n);snprintf(tmpl,n,"%s/.%s.XXXXXX",dir,base);int fd=mkstemp(tmpl);if(fd<0){snprintf(error,error_len,"atomic_temp_failed");free(copy);free(tmpl);return 0;}size_t off=0;int ok=1;while(off<len){ssize_t w=write(fd,text+off,len-off);if(w<0&&errno==EINTR)continue;if(w<=0){ok=0;break;}off+=(size_t)w;}if(ok)ok=fsync(fd)==0;if(close(fd)!=0)ok=0;if(ok)ok=rename(tmpl,path)==0;if(ok)ok=hpkg_fsync_parent(path);if(!ok){snprintf(error,error_len,"atomic_publish_failed: %s",path);unlink(tmpl);}free(copy);free(tmpl);return ok;
}

JytValue jyt_path_ensure_dir_builtin(JytValue path_value) {
  /* The consumed input is owned before the first managed guard. The result
   * keeps its own credit until it transfers to the caller on normal return. */
  JytValue result = jyt_nil();
  void *owned_slots[] = {&path_value, &result};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  JytCstrLease path_lease;
  int path_open = 0;
  if (!jyt_cstr_value_require(path_value, "path_ensure_dir path_value")) goto done;

  jyt_browser_capability_require("filesystem access");
  if (path_value.kind != JYT_STRING) {
    result = jyt_result_error_cstr("files_invalid_path", "Files.ensure_dir expects a path string");
    goto done;
  }
  /* The existing consuming String lease owns terminated storage across both
   * filesystem work and fallible result materialization; no raw buffer gap. */
  const char *path = jyt_cstr_lease_take(&path_lease, &path_value, "path_ensure_dir path_value");
  if (!path) goto done;
  path_open = 1;
  int ok = jyt_mkdir_p_cstr(path);
  result = ok ? jyt_result_ok_take(jyt_string(path)) : jyt_result_error_cstr("files_mkdir_failed", path);

done:
  if (path_open) jyt_cstr_lease_close(&path_lease);
  jyt_value_release(path_value); path_value = jyt_nil();
  jyt_frame_cleanup_pop(&owned_frame);
  return result;
}

JytValue jyt_path_temp_dir_builtin(JytValue parent_value, JytValue prefix_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&parent_value, &prefix_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!jyt_cstr_value_require(parent_value, "path_temp_dir parent_value") || !jyt_cstr_value_require(prefix_value, "path_temp_dir prefix_value")) {
    jyt_value_release(parent_value); parent_value = jyt_nil(); jyt_value_release(prefix_value); prefix_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  if (parent_value.kind != JYT_STRING || prefix_value.kind != JYT_STRING) {
    jyt_value_release(parent_value); parent_value = jyt_nil(); jyt_value_release(prefix_value); prefix_value = jyt_nil();
    { JytValue returned = jyt_result_error_cstr("files_invalid_temp_dir", "Files.temp_dir expects parent and prefix strings"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  JytCstrLease parent_lease, prefix_lease;
  const char *parent = jyt_cstr_lease_open(&parent_lease, &parent_value, "temporary directory parent");
  if (!parent) { jyt_value_release(parent_value); parent_value = jyt_nil(); jyt_value_release(prefix_value); prefix_value = jyt_nil(); { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; } }
  const char *prefix = jyt_cstr_lease_open(&prefix_lease, &prefix_value, "temporary directory prefix");
  if (!prefix) { jyt_cstr_lease_close(&parent_lease); jyt_value_release(parent_value); parent_value = jyt_nil(); jyt_value_release(prefix_value); prefix_value = jyt_nil(); { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; } }
  if (!*prefix || strchr(prefix, '/') || strchr(prefix, '\\')) {
    jyt_cstr_lease_close(&prefix_lease); jyt_cstr_lease_close(&parent_lease); jyt_value_release(parent_value); parent_value = jyt_nil(); jyt_value_release(prefix_value); prefix_value = jyt_nil();
    { JytValue returned = jyt_result_error_cstr("files_invalid_temp_prefix", "temporary directory prefix must be a simple name"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  if (!jyt_mkdir_p_cstr(parent)) {
    jyt_cstr_lease_close(&prefix_lease); jyt_cstr_lease_close(&parent_lease); jyt_value_release(parent_value); parent_value = jyt_nil(); jyt_value_release(prefix_value); prefix_value = jyt_nil();
    { JytValue returned = jyt_result_error_cstr("files_mkdir_failed", "could not create temporary directory parent"); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }
  size_t n = strlen(parent) + strlen(prefix) + 16;
  char *tmpl = (char *)jyt_xmalloc(n);
  snprintf(tmpl, n, "%s/.%s.XXXXXX", parent, prefix);
  char *created = mkdtemp(tmpl);
  JytValue result = created ? jyt_result_ok_take(jyt_string(created)) : jyt_result_error_cstr("files_temp_dir_failed", strerror(errno));
  free(tmpl);
  jyt_cstr_lease_close(&prefix_lease); jyt_cstr_lease_close(&parent_lease); jyt_value_release(parent_value); parent_value = jyt_nil(); jyt_value_release(prefix_value); prefix_value = jyt_nil();
  { JytValue returned = result; jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_path_move_builtin(JytValue source_value, JytValue dest_value) {
  if (!jyt_cstr_value_require(source_value, "path_move source_value") || !jyt_cstr_value_require(dest_value, "path_move dest_value")) {
    jyt_value_release(source_value); jyt_value_release(dest_value);
    return jyt_nil();
  }

  jyt_browser_capability_require("filesystem access");
  if (source_value.kind != JYT_STRING || dest_value.kind != JYT_STRING) {
    jyt_value_release(source_value); jyt_value_release(dest_value);
    return jyt_result_error_cstr("files_invalid_move", "Files.move expects source and destination strings");
  }
  char *source = jyt_value_to_owned_cstr(source_value), *dest = jyt_value_to_owned_cstr(dest_value);
  jyt_value_release(source_value); jyt_value_release(dest_value);
  int ok = jyt_mkdir_p_for_file(dest) && rename(source, dest) == 0;
  if (ok) ok = hpkg_fsync_parent(dest);
  JytValue result = ok ? jyt_result_ok_take(jyt_string(dest)) : jyt_result_error_cstr("files_move_failed", strerror(errno));
  free(source); free(dest); return result;
}

JytValue jyt_path_make_executable_builtin(JytValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until retired. */
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "path_make_executable path_value")) {
    jyt_owned_values_close(&owned_frame);
    return jyt_nil();
  }
  jyt_browser_capability_require("filesystem access");
  if (path_value.kind != JYT_STRING) {
    jyt_owned_values_close(&owned_frame);
    return jyt_result_error_cstr("files_invalid_mode", "Files.make_executable expects a path string");
  }
  char *path = jyt_value_to_owned_cstr(path_value); struct stat st;
  jyt_owned_values_close(&owned_frame);
  int ok = lstat(path, &st) == 0 && S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode) && chmod(path, (st.st_mode & 0777) | 0111) == 0;
  JytValue result = ok ? jyt_result_ok_take(jyt_string(path)) : jyt_result_error_cstr("files_chmod_failed", path);
  free(path); return result;
}

JytValue jyt_path_mkdir_mode_builtin(JytValue path_value, JytValue mode_value) {
  void *owned_slots[] = {&path_value, &mode_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!jyt_cstr_value_require(path_value, "path_mkdir_mode path_value")) {
    jyt_owned_values_close(&owned_frame);
    return jyt_nil();
  }
  jyt_browser_capability_require("filesystem access");
  if (path_value.kind != JYT_STRING || jyt_string_length(&path_value) == 0) {
    jyt_owned_values_close(&owned_frame);
    return jyt_result_error_cstr("files_mkdir_failed", "Files.mkdir_mode expects a non-empty path string");
  }
  if (mode_value.kind != JYT_INT || mode_value.as.int_value < 0 || mode_value.as.int_value > 07777) {
    jyt_owned_values_close(&owned_frame);
    return jyt_result_error_cstr("files_invalid_mode", "Files.mkdir_mode expects a permission mode in 0..07777");
  }
  char *path = jyt_value_to_owned_cstr(path_value);
  long mode = mode_value.as.int_value;
  jyt_owned_values_close(&owned_frame);
  errno = 0;
#if defined(_WIN32)
  int ok = 0;
  int units = jyt_win_utf8_to_utf16(path, NULL, 0);
  if (units > 0) {
    JytWinUtf16 *wpath = (JytWinUtf16 *)jyt_xmalloc((size_t)units * sizeof(JytWinUtf16));
    if (jyt_win_utf8_to_utf16(path, wpath, units) == units) {
      int win_mode = (mode & 0200) ? (_S_IREAD | _S_IWRITE) : _S_IREAD;
      ok = _wmkdir((const wchar_t *)wpath) == 0 && _wchmod((const wchar_t *)wpath, win_mode) == 0;
    }
    free(wpath);
  }
#else
  struct stat st;
  int ok = mkdir(path, (mode_t)(mode & 07777)) == 0 &&
           lstat(path, &st) == 0 && S_ISDIR(st.st_mode) && !S_ISLNK(st.st_mode) &&
           chmod(path, (mode_t)(mode & 07777)) == 0;
  if (!ok && errno == 0) errno = ELOOP;
#endif
  int saved_errno = errno;
  JytValue result = ok ? jyt_result_ok_take(jyt_string(path)) : jyt_result_error_cstr("files_mkdir_failed", saved_errno ? strerror(saved_errno) : path);
  free(path);
  return result;
}

JytValue jyt_path_chmod_builtin(JytValue path_value, JytValue mode_value) {
  void *owned_slots[] = {&path_value, &mode_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!jyt_cstr_value_require(path_value, "path_chmod path_value")) {
    jyt_owned_values_close(&owned_frame);
    return jyt_nil();
  }
  jyt_browser_capability_require("filesystem access");
  if (path_value.kind != JYT_STRING || jyt_string_length(&path_value) == 0) {
    jyt_owned_values_close(&owned_frame);
    return jyt_result_error_cstr("files_chmod_failed", "Files.chmod expects a non-empty path string");
  }
  if (mode_value.kind != JYT_INT || mode_value.as.int_value < 0 || mode_value.as.int_value > 07777) {
    jyt_owned_values_close(&owned_frame);
    return jyt_result_error_cstr("files_invalid_mode", "Files.chmod expects a permission mode in 0..07777");
  }
  char *path = jyt_value_to_owned_cstr(path_value);
  long mode = mode_value.as.int_value;
  jyt_owned_values_close(&owned_frame);
  errno = 0;
#if defined(_WIN32)
  int ok = 0;
  int units = jyt_win_utf8_to_utf16(path, NULL, 0);
  if (units > 0) {
    JytWinUtf16 *wpath = (JytWinUtf16 *)jyt_xmalloc((size_t)units * sizeof(JytWinUtf16));
    if (jyt_win_utf8_to_utf16(path, wpath, units) == units) {
      int win_mode = (mode & 0200) ? (_S_IREAD | _S_IWRITE) : _S_IREAD;
      ok = _wchmod((const wchar_t *)wpath, win_mode) == 0;
    }
    free(wpath);
  }
#else
  struct stat st;
  int ok = lstat(path, &st) == 0 && !S_ISLNK(st.st_mode) && chmod(path, (mode_t)(mode & 07777)) == 0;
  if (!ok && errno == 0) errno = ELOOP;
#endif
  int saved_errno = errno;
  JytValue result = ok ? jyt_result_ok_take(jyt_string(path)) : jyt_result_error_cstr("files_chmod_failed", saved_errno ? strerror(saved_errno) : path);
  free(path);
  return result;
}

JytValue jyt_path_symlink_builtin(JytValue target_value, JytValue path_value) {
  void *owned_slots[] = {&target_value, &path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!jyt_cstr_value_require(target_value, "path_symlink target_value") || !jyt_cstr_value_require(path_value, "path_symlink path_value")) {
    jyt_owned_values_close(&owned_frame);
    return jyt_nil();
  }
  jyt_browser_capability_require("filesystem access");
  if (target_value.kind != JYT_STRING || jyt_string_length(&target_value) == 0 || path_value.kind != JYT_STRING || jyt_string_length(&path_value) == 0) {
    jyt_owned_values_close(&owned_frame);
    return jyt_result_error_cstr("files_symlink_failed", "Files.symlink expects non-empty target and path strings");
  }
  char *target = jyt_value_to_owned_cstr(target_value);
  char *path = jyt_value_to_owned_cstr(path_value);
  jyt_owned_values_close(&owned_frame);
  errno = 0;
#if defined(_WIN32)
  int ok = 0;
#else
  (void)unlink(path);
  int ok = symlink(target, path) == 0;
#endif
  int saved_errno = errno;
  JytValue result = ok ? jyt_result_ok_take(jyt_string(path)) : jyt_result_error_cstr("files_symlink_failed", saved_errno ? strerror(saved_errno) : path);
  free(target);
  free(path);
  return result;
}

#if defined(_WIN32)
__declspec(dllimport) JytWinDword JYT_WIN_CALL GetFileAttributesW(const JytWinUtf16 *lpFileName);
__declspec(dllimport) JytWinDword JYT_WIN_CALL GetLastError(void);
__declspec(dllimport) int JYT_WIN_CALL WideCharToMultiByte(JytWinDword code_page, JytWinDword flags, const JytWinUtf16 *source, int source_units, char *destination, int destination_bytes, const char *default_char, int *used_default);
#endif

JytValue jyt_path_unlink_builtin(JytValue path_value) {
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "path_unlink path_value")) {
    jyt_owned_values_close(&owned_frame);
    return jyt_nil();
  }
  jyt_browser_capability_require("filesystem access");
  if (path_value.kind != JYT_STRING || jyt_string_length(&path_value) == 0) {
    jyt_owned_values_close(&owned_frame);
    return jyt_result_error_cstr("files_unlink_failed", "Files.unlink expects a non-empty path string");
  }
  char *path = jyt_value_to_owned_cstr(path_value);
  jyt_owned_values_close(&owned_frame);
  errno = 0;
  int ok = 1;
#if defined(_WIN32)
  int units = jyt_win_utf8_to_utf16(path, NULL, 0);
  if (units <= 0) {
    ok = 0;
  } else {
    JytWinUtf16 *wpath = (JytWinUtf16 *)jyt_xmalloc((size_t)units * sizeof(JytWinUtf16));
    if (jyt_win_utf8_to_utf16(path, wpath, units) == units) {
      JytWinDword attrs = GetFileAttributesW(wpath);
      if (attrs == (JytWinDword)0xffffffffUL) {
        JytWinDword werr = GetLastError();
        ok = (werr == 2UL || werr == 3UL) ? 1 : 0;
      } else if (attrs & 0x10UL) {
        ok = _wrmdir((const wchar_t *)wpath) == 0;
      } else {
        ok = _wunlink((const wchar_t *)wpath) == 0;
      }
    } else {
      ok = 0;
    }
    free(wpath);
  }
#else
  struct stat st;
  if (lstat(path, &st) == 0) {
    ok = S_ISDIR(st.st_mode) ? (rmdir(path) == 0) : (unlink(path) == 0);
  } else if (errno == ENOENT) {
    errno = 0;
    ok = 1;
  } else {
    ok = 0;
  }
#endif
  int saved_errno = errno;
  JytValue result = ok ? jyt_result_ok_take(jyt_string(path)) : jyt_result_error_cstr("files_unlink_failed", saved_errno ? strerror(saved_errno) : path);
  free(path);
  return result;
}

JytValue jyt_path_realpath_builtin(JytValue path_value) {
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "path_realpath path_value")) {
    jyt_owned_values_close(&owned_frame);
    return jyt_nil();
  }
  jyt_browser_capability_require("filesystem access");
  if (path_value.kind != JYT_STRING || jyt_string_length(&path_value) == 0) {
    jyt_owned_values_close(&owned_frame);
    return jyt_result_error_cstr("files_realpath_failed", "Files.realpath expects a non-empty path string");
  }
  char *cpath = jyt_value_to_owned_cstr(path_value);
  jyt_owned_values_close(&owned_frame);
#if defined(_WIN32)
  errno = 0;
  char *resolved = NULL;
  int units = jyt_win_utf8_to_utf16(cpath, NULL, 0);
  if (units > 0) {
    JytWinUtf16 *wpath = (JytWinUtf16 *)jyt_xmalloc((size_t)units * sizeof(JytWinUtf16));
    if (jyt_win_utf8_to_utf16(cpath, wpath, units) == units) {
      wchar_t *wfull = _wfullpath(NULL, (const wchar_t *)wpath, 0);
      if (wfull) {
        JytWinDword attrs = GetFileAttributesW((const JytWinUtf16 *)wfull);
        if (attrs != (JytWinDword)0xffffffffUL) {
          int u8_len = WideCharToMultiByte(65001UL, 0, (const JytWinUtf16 *)wfull, -1, NULL, 0, NULL, NULL);
          if (u8_len > 0) {
            resolved = (char *)jyt_xmalloc((size_t)u8_len);
            if (WideCharToMultiByte(65001UL, 0, (const JytWinUtf16 *)wfull, -1, resolved, u8_len, NULL, NULL) <= 0) {
              free(resolved);
              resolved = NULL;
            }
          }
        } else {
          errno = ENOENT;
        }
        free(wfull);
      }
    }
    free(wpath);
  }
  int saved = errno;
  free(cpath);
  if (!resolved) {
    return jyt_result_error_cstr(saved == ENOENT ? "file_missing" : "files_realpath_failed",
                                 saved ? strerror(saved) : "realpath failed");
  }
  JytValue result = jyt_result_ok_take(jyt_string(resolved));
  free(resolved);
  return result;
#else
  errno = 0;
  char *resolved = realpath(cpath, NULL);
  int saved = errno;
  free(cpath);
  if (!resolved) {
    return jyt_result_error_cstr(saved == ENOENT ? "file_missing" : "files_realpath_failed",
                                 saved ? strerror(saved) : "realpath failed");
  }
  JytValue result = jyt_result_ok_take(jyt_string(resolved));
  free(resolved);
  return result;
#endif
}

JytValue jyt_path_write_atomic_builtin(JytValue path_value, JytValue text_value) {
  if (!jyt_cstr_value_require(path_value, "path_write_atomic path_value")) {
    jyt_value_release(path_value); jyt_value_release(text_value);
    return jyt_nil();
  }

  jyt_browser_capability_require("filesystem access");
  if (path_value.kind != JYT_STRING || (text_value.kind != JYT_STRING && text_value.kind != JYT_BYTES)) {
    jyt_value_release(path_value); jyt_value_release(text_value);
    return jyt_result_error_cstr("files_invalid_atomic_write", "Files.write_atomic expects path and text or bytes");
  }
  char *path = jyt_value_to_owned_cstr(path_value);
  JytValue text = text_value;
  jyt_value_release(path_value);
  char error[512] = {0};
  const char *raw_data = text.kind == JYT_BYTES ? (const char *)jyt_bytes_value_data(&text) : jyt_string_value_data(&text);
  size_t raw_len = text.kind == JYT_BYTES ? jyt_bytes_value_length(&text) : jyt_string_length(&text);
  int ok = hpkg_atomic_range(path, raw_data ? raw_data : "", raw_len, error, sizeof(error));
  JytValue result = ok ? jyt_result_ok_take(jyt_string(path)) : jyt_result_error_cstr("files_atomic_write_failed", error[0] ? error : path);
  free(path); jyt_value_release(text);
  return result;
}

JYT_RT_INTERNAL JytIoHandle *jyt_io_kind_handle(JytValue value, JytIoKind kind, const char *operation) {
  if (value.kind != JYT_IO_HANDLE || !value.as.io_handle_value || value.as.io_handle_value->io_kind != kind) {
    char message[192];
    snprintf(message, sizeof(message), "%s expects the required live I/O handle", operation);
    jyt_runtime_error(message);
    return NULL;
  }
  if (value.as.io_handle_value->poisoned) {
    char message[192];
    snprintf(message, sizeof(message), "%s on an io-handle whose ownership was moved to another actor via Io.into_actor; this reference is poisoned", operation);
    jyt_runtime_error(message);
    return NULL;
  }
  return value.as.io_handle_value;
}

JYT_RT_INTERNAL int jyt_socket_address(const char *host, long port, int socktype, int passive, struct sockaddr_storage *storage, socklen_t *length) {
  char port_text[32];
  snprintf(port_text, sizeof(port_text), "%ld", port);
  struct addrinfo hints;
  memset(&hints, 0, sizeof(hints));
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = socktype;
  hints.ai_flags = passive ? AI_PASSIVE : 0;
  struct addrinfo *results = NULL;
  int rc = getaddrinfo((host && *host) ? host : NULL, port_text, &hints, &results);
  if (rc != 0 || !results) return 0;
  int ok = 0;
  for (struct addrinfo *it = results; it; it = it->ai_next) {
    if (it->ai_addrlen <= sizeof(*storage)) {
      memcpy(storage, it->ai_addr, it->ai_addrlen);
      *length = (socklen_t)it->ai_addrlen;
      ok = 1;
      break;
    }
  }
  freeaddrinfo(results);
  return ok;
}


void jyt_llvm_says_bool(long value) {
  pthread_mutex_lock(&jyt_stdout_mutex); printf("%s\n", value ? "true" : "false"); fflush(stdout); pthread_mutex_unlock(&jyt_stdout_mutex);
}

/* say/print over an UNBOXED f64: route through jyt_says(jyt_float(v)) so the rendering is the
   shortest-round-trip float format IDENTICAL to a boxed float's -- never printf %g, which prints
   "1" for 1.0 and would diverge from the interpreter oracle. `raw` omits the trailing newline. */
void jyt_llvm_says_f64(double value) {
  jyt_says(jyt_float(value));
}

void jyt_llvm_print_f64(double value) {
  jyt_print(jyt_float(value));
}

/* Declared statement effect ABIs borrow every tagged operand. jyt_write_mode
 * owns content rendering, target validation and default-mode semantics. */
void jyt_llvm_write_value(JytValue *value) {
  jyt_write_mode(jyt_nil(), value ? *value : jyt_nil(), jyt_nil());
}
void jyt_llvm_write_target_value(JytValue *target, JytValue *value) {
  jyt_write_mode(target ? *target : jyt_nil(), value ? *value : jyt_nil(), jyt_nil());
}
void jyt_llvm_write_mode_value(JytValue *target, JytValue *value, JytValue *mode) {
  jyt_write_mode(target ? *target : jyt_nil(), value ? *value : jyt_nil(), mode ? *mode : jyt_nil());
}

/* Statement operands are borrowed for the operation, just as jyt_log requires.
 * Preserve arbitrary values, file() targets and length-bearing String data. */
void jyt_llvm_log_value(JytValue *path, JytValue *value) {
  jyt_log(path ? *path : jyt_nil(), value ? *value : jyt_nil());
}


/* Worker box cells are cache-line isolated: neighboring workers must not invalidate each other's
   free-list/slot writes (see docs/actor-throughput-receipt.md). That isolation is a worker-only
   policy, NOT the allocation ABI of every application. On the main thread and ordinary non-worker
   threads there is no competing worker updating an adjacent cell, and reserving JYT_RUNQ_LINE
   bytes for each 32-byte JytValue amplified a self-host compiler's millions of live boxes to
   twice the 598a peak footprint. Both kinds are individually freeable by the same free() path;
   neither collection ownership nor box_refs semantics depends on the allocation's alignment. */
/* jyt_box_cell_alloc, jyt_llvm_box_value, jyt_runtime_box_value live in jyt_rt_alloc.c (rt_core);
 * jyt_llvm_argv_value lives in jyt_rt_containers.c (rt_containers). */

/* LLVM docs/introspection metadata shims mirroring the API catalog in stdlib/Docs.hey. */
typedef struct { const char *symbol; const char *json; } JytDocsCatalogEntry;

/* The standard streams on the compiled route: each is its own value (the text stdin, stdout or stderr), boxed. */
JytValue *jyt_llvm_stdin_value(void) { return jyt_llvm_box_value(jyt_stdin_value()); }
JytValue *jyt_llvm_stdout_value(void) { return jyt_llvm_box_value(jyt_stdout_value()); }
JytValue *jyt_llvm_stderr_value(void) { return jyt_llvm_box_value(jyt_stderr_value()); }

JytValue *jyt_llvm_read_range_value(const char *path, long offset, long count) {
  if (!path) return jyt_llvm_box_value(jyt_nil());

  return jyt_llvm_box_value(jyt_read_range_builtin(jyt_sds_value(path), jyt_int(offset), jyt_int(count)));
}

JytValue *jyt_llvm_read_bytes_at_value(const char *path, long offset, long count) {
  if (!path) return jyt_llvm_box_value(jyt_nil());

  return jyt_llvm_box_value(jyt_read_bytes_range_builtin(jyt_sds_value(path), jyt_int(offset), jyt_int(count)));
}

JytValue *jyt_llvm_map_readonly_value(const char *path) {
  if (!path) return jyt_llvm_box_value(jyt_nil());

  return jyt_llvm_box_value(jyt_map_readonly_builtin(jyt_sds_value(path)));
}

JytValue *jyt_llvm_io_open_mapping_value(JytValue *path) { return jyt_llvm_box_value(jyt_io_open_mapping_builtin(path ? jyt_value_clone(*path) : jyt_nil())); }
JytValue *jyt_llvm_io_mapping_bytes_value(JytValue *handle) { return jyt_llvm_box_value(jyt_io_mapping_bytes_builtin(handle ? jyt_value_clone(*handle) : jyt_nil())); }
JytValue *jyt_llvm_io_mapping_slice_value(JytValue *handle, JytValue *start, JytValue *finish) { return jyt_llvm_box_value(jyt_io_mapping_slice_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), start ? jyt_value_clone(*start) : jyt_nil(), finish ? jyt_value_clone(*finish) : jyt_nil())); }
JytValue *jyt_llvm_io_capabilities_value(JytValue *handle) { return jyt_llvm_box_value(jyt_io_capabilities_builtin(handle ? jyt_value_clone(*handle) : jyt_nil())); }

JytValue *jyt_llvm_file_open_value(JytValue *path, JytValue *mode) { return jyt_llvm_box_value(jyt_file_open_builtin(path ? jyt_value_clone(*path) : jyt_nil(), mode ? jyt_value_clone(*mode) : jyt_nil())); }
JytValue *jyt_llvm_file_lock_exclusive_value(JytValue *handle) { return jyt_llvm_box_value(jyt_file_lock_exclusive_builtin(handle ? jyt_value_clone(*handle) : jyt_nil())); }
JytValue *jyt_llvm_stream_read_value(JytValue *handle, JytValue *count) { return jyt_llvm_box_value(jyt_stream_read_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), count ? jyt_value_clone(*count) : jyt_nil())); }
JytValue *jyt_llvm_stream_read_exact_value(JytValue *handle, JytValue *count) { return jyt_llvm_box_value(jyt_stream_read_exact_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), count ? jyt_value_clone(*count) : jyt_nil())); }
JytValue *jyt_llvm_stream_read_until_value(JytValue *handle, JytValue *delimiter, JytValue *limit) { return jyt_llvm_box_value(jyt_stream_read_until_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), delimiter ? jyt_value_clone(*delimiter) : jyt_nil(), limit ? jyt_value_clone(*limit) : jyt_nil())); }
JytValue *jyt_llvm_stream_read_line_value(JytValue *handle, JytValue *limit) {
  JytValue hv = handle ? *handle : jyt_nil();
  JytValue lv = limit ? *limit : jyt_nil();
  return jyt_llvm_box_value(jyt_stream_read_line_borrowed(hv, lv));
}
JytValue *jyt_llvm_stream_read_line_i64_value(JytValue *handle, int64_t limit) {
  JytValue hv = handle ? *handle : jyt_nil();
  JytValue lv = jyt_int((long)limit);
  return jyt_llvm_box_value(jyt_stream_read_line_borrowed(hv, lv));
}

static JytValue *jyt_stream_each_line_fold_impl(JytValue *init, JytValue *handle_val, int64_t limit,
                                                int64_t max_rows, JytValue *cb_val,
                                                JytValue *(*direct_cb)(JytValue *, const JytStr *),
                                                int yield_fold) {
  static const char *const fold_keys[2] = {"rows", "value"};
  JytValue *acc = init;
  JytValue hv = handle_val ? *handle_val : jyt_nil();
  JytIoHandle *handle = jyt_io_stream_handle(hv, "each_line");
  if (!handle || limit <= 0) {
    if (yield_fold) jyt_llvm_release_value_ptr(acc);
    return jyt_llvm_box_value(jyt_io_error("invalid_line_limit", "each_line expects a positive limit"));
  }
  JytCallable *def = NULL;
  int fast_direct_callable = 0;
  if (!direct_cb) {
    if (!cb_val || cb_val->kind != JYT_CALLABLE || !cb_val->as.callable_value) {
      if (yield_fold) jyt_llvm_release_value_ptr(acc);
      jyt_rt_non_callable_error(cb_val);
      return jyt_llvm_nil_value();
    }
    def = cb_val->as.callable_value;
    long bound = jyt_callable_bound_count(*cb_val);
    long want_arity = yield_fold ? 2 : 1;
    fast_direct_callable = (def->entry != NULL && def->binding == JYT_CALLABLE_BINDS_BY_POSITION &&
                            def->arity == want_arity && bound == 0);
  }
  int need_lock = __builtin_expect(atomic_load_explicit(&jyt_concurrent_user_threads, memory_order_relaxed) != 0, 0);
  if (need_lock) pthread_mutex_lock(&handle->mutex);
  int closed = handle->closed || (!handle->file && handle->fd < 0);
  if (need_lock) pthread_mutex_unlock(&handle->mutex);
  if (closed) {
    if (yield_fold) jyt_llvm_release_value_ptr(acc);
    return jyt_llvm_box_value(jyt_io_error("stream_closed", "each_line on closed stream"));
  }

  JytStr tmp_owned_line = jyt_str_empty();
  JytValue *tmp_line_box = NULL;
  void *slots[3] = {&acc, &tmp_owned_line, &tmp_line_box};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "vSv", 3);
  if (!yield_fold) acc = NULL;

  int64_t rows = 0;
  int failed = 0;
  int too_long = 0;
  while (max_rows <= 0 || rows < max_rows) {
    if (__builtin_expect((rows & 4095) == 0, 0) &&
        (uintptr_t)__builtin_frame_address(0) < jyt_unit_guard) {
      jyt_safepoint_slow(0);
    }
    if (__builtin_expect(handle->file != NULL && !need_lock, 1)) {
      if (__builtin_expect(jyt_io_unread(handle) == 0, 0)) {
        ssize_t got = jyt_io_fill(handle);
        if (got <= 0) {
          if (got == 0) handle->eof = 1;
          else failed = 1;
          break;
        }
      }
      const unsigned char *start = handle->rbuf + handle->rbuf_start;
      size_t window = jyt_io_unread(handle);
      if (window > (size_t)limit) window = (size_t)limit;
      const unsigned char *hit = (const unsigned char *)memchr(start, '\n', window);
      if (__builtin_expect(hit != NULL, 1)) {
        size_t count = (size_t)(hit - start);
        handle->rbuf_start += count + 1u;
        JytStr line_str = jyt_str_borrow_bytes((const char *)start, count);
        if (direct_cb) {
          JytValue *cur_acc = acc;
          acc = NULL;
          acc = direct_cb(cur_acc, &line_str);
        } else {
          tmp_line_box = jyt_llvm_box_value(jyt_string_from_str_owned(jyt_str_from_bytes((const char *)start, count)));
          if (yield_fold) {
            JytValue *argv[2] = {acc, tmp_line_box};
            JytValue *next = fast_direct_callable ? def->entry(argv, 2) : jyt_llvm_callable_invoke(cb_val, argv, 2);
            JytValue *old = acc;
            acc = next;
            jyt_llvm_release_value_ptr(old);
          } else {
            JytValue *argv[1] = {tmp_line_box};
            JytValue *ignored = fast_direct_callable ? def->entry(argv, 1) : jyt_llvm_callable_invoke(cb_val, argv, 1);
            jyt_llvm_release_value_ptr(ignored);
          }
          JytValue *old_lb = tmp_line_box;
          tmp_line_box = NULL;
          jyt_llvm_release_value_ptr(old_lb);
        }
        rows++;
        continue;
      }
    }
    pthread_mutex_lock(&handle->mutex);
    JytBuffer buffer;
    int status = jyt_io_read_delimited(handle, '\n', (size_t)limit, 0, 1, &buffer);
    size_t count = buffer.length;
    int saw_newline = status == 1;
    int rd_failed = status < 0;
    int rd_too_long = count == (size_t)limit && !saw_newline && !handle->eof;
    int eof = handle->eof;
    pthread_mutex_unlock(&handle->mutex);
    if (rd_failed) {
      jyt_buffer_dispose(&buffer);
      failed = 1;
      break;
    }
    if (rd_too_long) {
      jyt_buffer_dispose(&buffer);
      too_long = 1;
      break;
    }
    if (count == 0 && !saw_newline && eof) {
      jyt_buffer_dispose(&buffer);
      break;
    }
    jyt_string_cap_require(count);
    tmp_owned_line = jyt_str_adopt_sds(jyt_buffer_finish_sds(&buffer));
    if (direct_cb) {
      JytValue *cur_acc = acc;
      acc = NULL;
      acc = direct_cb(cur_acc, &tmp_owned_line);
    } else {
      tmp_line_box = jyt_llvm_box_value(jyt_string_from_str_owned(jyt_str_to_owned(&tmp_owned_line)));
      if (yield_fold) {
        JytValue *argv[2] = {acc, tmp_line_box};
        JytValue *next = fast_direct_callable ? def->entry(argv, 2) : jyt_llvm_callable_invoke(cb_val, argv, 2);
        JytValue *old = acc;
        acc = next;
        jyt_llvm_release_value_ptr(old);
      } else {
        JytValue *argv[1] = {tmp_line_box};
        JytValue *ignored = fast_direct_callable ? def->entry(argv, 1) : jyt_llvm_callable_invoke(cb_val, argv, 1);
        jyt_llvm_release_value_ptr(ignored);
      }
      JytValue *old_lb = tmp_line_box;
      tmp_line_box = NULL;
      jyt_llvm_release_value_ptr(old_lb);
    }
    jyt_str_release(&tmp_owned_line);
    tmp_owned_line = jyt_str_empty();
    rows++;
    if (eof) break;
  }

  JytValue *final_acc = acc;
  acc = NULL;
  jyt_frame_cleanup_pop(&frame);

  if (failed) {
    if (yield_fold) jyt_llvm_release_value_ptr(final_acc);
    return jyt_llvm_box_value(jyt_io_error("stream_read_failed", "stream read failed"));
  }
  if (too_long) {
    if (yield_fold) jyt_llvm_release_value_ptr(final_acc);
    return jyt_llvm_box_value(jyt_io_error("line_too_long", "each_line exceeded its limit"));
  }
  if (!yield_fold) {
    return jyt_llvm_box_value(jyt_result_ok_take(jyt_int((long)rows)));
  }
  JytJsonObject *out = jyt_json_shaped_new_uninit(fold_keys, 2);
  JytValue *fields = jyt_json_shaped_values(out);
  fields[0] = jyt_int((long)rows);
  if (final_acc && final_acc->box_refs == 0u) {
    fields[1] = *final_acc;
    jyt_box_cell_retire(final_acc);
  } else {
    fields[1] = final_acc ? jyt_value_clone(*final_acc) : jyt_nil();
    jyt_llvm_release_value_ptr(final_acc);
  }
  return jyt_llvm_box_value(jyt_result_ok_take(jyt_json_value_take(out)));
}

JytValue *jyt_llvm_stream_each_line_value(JytValue *handle, int64_t limit, JytValue *cb) {
  return jyt_stream_each_line_fold_impl(NULL, handle, limit, 0, cb, NULL, 0);
}

JytValue *jyt_llvm_stream_each_line_fold_take_value(JytValue *init, JytValue *handle, int64_t limit, int64_t max_rows, JytValue *cb) {
  return jyt_stream_each_line_fold_impl(init, handle, limit, max_rows, cb, NULL, 1);
}

JytValue *jyt_llvm_stream_each_line_fold_value(JytValue *init, JytValue *handle, int64_t limit, int64_t max_rows, JytValue *cb) {
  /* `init` is a borrowed extern argument (may point into an object/array slot or immortal sentinel);
   * materialize a fresh owned box (O(1) refcount clone of the payload) before entering the fold loop. */
  JytValue *owned_init = jyt_llvm_box_value(init ? jyt_value_clone(*init) : jyt_nil());
  return jyt_stream_each_line_fold_impl(owned_init, handle, limit, max_rows, cb, NULL, 1);
}

__attribute__((noinline)) static int jyt_stream_fold_direct_slow_line(
    JytIoHandle *handle, int64_t limit, JytValue **acc_io, JytStr *tmp_owned_io,
    JytValue *(*direct_cb)(JytValue *, const JytStr *), int *failed_out, int *too_long_out) {
  pthread_mutex_lock(&handle->mutex);
  JytBuffer buffer;
  int status = jyt_io_read_delimited(handle, '\n', (size_t)limit, 0, 1, &buffer);
  size_t count = buffer.length;
  int saw_newline = status == 1;
  int rd_failed = status < 0;
  int rd_too_long = count == (size_t)limit && !saw_newline && !handle->eof;
  int eof = handle->eof;
  pthread_mutex_unlock(&handle->mutex);
  if (rd_failed) {
    jyt_buffer_dispose(&buffer);
    *failed_out = 1;
    return 0;
  }
  if (rd_too_long) {
    jyt_buffer_dispose(&buffer);
    *too_long_out = 1;
    return 0;
  }
  if (count == 0 && !saw_newline && eof) {
    jyt_buffer_dispose(&buffer);
    return 0;
  }
  jyt_string_cap_require(count);
  *tmp_owned_io = jyt_str_adopt_sds(jyt_buffer_finish_sds(&buffer));
  JytValue *cur_acc = *acc_io;
  *acc_io = NULL;
  *acc_io = direct_cb(cur_acc, tmp_owned_io);
  jyt_str_release(tmp_owned_io);
  *tmp_owned_io = jyt_str_empty();
  return eof ? 2 : 1;
}

__attribute__((noinline)) static JytValue *jyt_stream_fold_finish(JytValue *final_acc, int64_t rows, int failed, int too_long) {
  static const char *const fold_keys[2] = {"rows", "value"};
  if (failed) {
    jyt_llvm_release_value_ptr(final_acc);
    return jyt_llvm_box_value(jyt_io_error("stream_read_failed", "stream read failed"));
  }
  if (too_long) {
    jyt_llvm_release_value_ptr(final_acc);
    return jyt_llvm_box_value(jyt_io_error("line_too_long", "each_line exceeded its limit"));
  }
  JytJsonObject *out = jyt_json_shaped_new_uninit(fold_keys, 2);
  JytValue *fields = jyt_json_shaped_values(out);
  fields[0] = jyt_int((long)rows);
  if (final_acc && final_acc->box_refs == 0u) {
    fields[1] = *final_acc;
    jyt_box_cell_retire(final_acc);
  } else {
    fields[1] = final_acc ? jyt_value_clone(*final_acc) : jyt_nil();
    jyt_llvm_release_value_ptr(final_acc);
  }
  return jyt_llvm_box_value(jyt_result_ok_take(jyt_json_value_take(out)));
}

JYT_ALWAYS_INLINE JytValue *jyt_llvm_stream_each_line_fold_direct_take(JytValue *init, JytValue *handle_val, int64_t limit, int64_t max_rows,
                                                     JytValue *(*direct_cb)(JytValue *, const JytStr *)) {
  if (__builtin_expect(limit <= 0 || !direct_cb || !handle_val || handle_val->kind != JYT_IO_HANDLE || !handle_val->as.io_handle_value, 0)) {
    return jyt_stream_each_line_fold_impl(init, handle_val, limit, max_rows, NULL, direct_cb, 1);
  }
  JytIoHandle *handle = handle_val->as.io_handle_value;
  int need_lock = __builtin_expect(
      atomic_load_explicit(&handle->shared_cross_thread, memory_order_acquire) != 0, 0);
  if (__builtin_expect(need_lock || !handle->file || handle->closed, 0)) {
    return jyt_stream_each_line_fold_impl(init, handle_val, limit, max_rows, NULL, direct_cb, 1);
  }
  JytValue *acc = init;
  JytStr tmp_owned_line = jyt_str_empty();
  void *slots[2] = {&acc, &tmp_owned_line};
  JytFrameCleanup frame;
  jyt_frame_cleanup_push(&frame, slots, "vS", 2);
  int64_t rows = 0;
  int failed = 0;
  int too_long = 0;
  while (max_rows <= 0 || rows < max_rows) {
    if (__builtin_expect((rows & 4095) == 0, 0) &&
        (uintptr_t)__builtin_frame_address(0) < jyt_unit_guard) {
      jyt_safepoint_slow(0);
    }
    int mid_shared = __builtin_expect(
        atomic_load_explicit(&handle->shared_cross_thread, memory_order_acquire) != 0, 0);
    if (__builtin_expect(mid_shared, 0)) pthread_mutex_lock(&handle->mutex);
    if (__builtin_expect(handle->closed || !handle->file, 0)) {
      if (mid_shared) pthread_mutex_unlock(&handle->mutex);
      failed = 1;
      break;
    }
    size_t unread = handle->rbuf_end - handle->rbuf_start;
    if (__builtin_expect(unread == 0, 0)) {
      ssize_t got = jyt_io_fill(handle);
      if (got <= 0) {
        if (got == 0) handle->eof = 1;
        else failed = 1;
        if (mid_shared) pthread_mutex_unlock(&handle->mutex);
        break;
      }
      unread = handle->rbuf_end - handle->rbuf_start;
    }
    const unsigned char *start = handle->rbuf + handle->rbuf_start;
    size_t window = unread > (size_t)limit ? (size_t)limit : unread;
    const unsigned char *hit = NULL;
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
    {
      size_t fast_n = window < 64u ? window : 64u;
      const uint64_t nl_mask = 0x0a0a0a0a0a0a0a0aULL;
      size_t i = 0;
      while (i + 8u <= fast_n) {
        uint64_t word = 0;
        memcpy(&word, start + i, 8u);
        uint64_t x = word ^ nl_mask;
        uint64_t has = (x - 0x0101010101010101ULL) & ~x & 0x8080808080808080ULL;
        if (has) {
          hit = start + i + ((unsigned)__builtin_ctzll(has) >> 3);
          break;
        }
        i += 8u;
      }
      if (!hit) {
        for (; i < fast_n; i++) {
          if (start[i] == '\n') {
            hit = start + i;
            break;
          }
        }
      }
      if (__builtin_expect(!hit && window > 64u, 0)) {
        hit = (const unsigned char *)memchr(start + 64u, '\n', window - 64u);
      }
    }
#else
    hit = (const unsigned char *)memchr(start, '\n', window);
#endif
    if (__builtin_expect(hit != NULL, 1)) {
      size_t count = (size_t)(hit - start);
      handle->rbuf_start += count + 1u;
      if (__builtin_expect(mid_shared, 0)) {
        JytStr copied = jyt_str_from_bytes((const char *)start, count);
        pthread_mutex_unlock(&handle->mutex);
        jyt_str_release(&tmp_owned_line);
        tmp_owned_line = copied;
        JytValue *cur_acc = acc;
        acc = NULL;
        acc = direct_cb(cur_acc, &tmp_owned_line);
        rows++;
        continue;
      }
      JytStr line_str = jyt_str_borrow_bytes((const char *)start, count);
      JytValue *cur_acc = acc;
      acc = NULL;
      acc = direct_cb(cur_acc, &line_str);
      rows++;
      continue;
    }
    if (__builtin_expect(mid_shared, 0)) pthread_mutex_unlock(&handle->mutex);
    int step = jyt_stream_fold_direct_slow_line(handle, limit, &acc, &tmp_owned_line, direct_cb, &failed, &too_long);
    if (step == 0) break;
    rows++;
    if (step == 2) break;
  }
  JytValue *final_acc = acc;
  acc = NULL;
  jyt_frame_cleanup_pop(&frame);
  return jyt_stream_fold_finish(final_acc, rows, failed, too_long);
}
JytValue *jyt_llvm_stream_write_value(JytValue *handle, JytValue *value) { return jyt_llvm_box_value(jyt_stream_write_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), value ? jyt_value_clone(*value) : jyt_nil())); }
JytValue *jyt_llvm_stream_write_all_value(JytValue *handle, JytValue *value) { return jyt_llvm_box_value(jyt_stream_write_all_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), value ? jyt_value_clone(*value) : jyt_nil())); }
JytValue *jyt_llvm_stream_flush_value(JytValue *handle) { return jyt_llvm_box_value(jyt_stream_flush_builtin(handle ? jyt_value_clone(*handle) : jyt_nil())); }
JytValue *jyt_llvm_stream_close_value(JytValue *handle) { return jyt_llvm_box_value(jyt_stream_close_builtin(handle ? jyt_value_clone(*handle) : jyt_nil())); }
long jyt_llvm_stream_eof_i64(JytValue *handle) { JytValue result = jyt_stream_eof_builtin(handle ? jyt_value_clone(*handle) : jyt_nil()); long value = result.kind == JYT_BOOL ? result.as.bool_value : 0; jyt_value_release(result); return value; }
long jyt_llvm_stream_closed_i64(JytValue *handle) { JytValue result = jyt_stream_closed_builtin(handle ? jyt_value_clone(*handle) : jyt_nil()); long value = result.kind == JYT_BOOL ? result.as.bool_value : 0; jyt_value_release(result); return value; }
long jyt_llvm_io_terminal_i64(JytValue *stream) { JytValue result = jyt_io_terminal_builtin(stream ? jyt_value_clone(*stream) : jyt_nil()); long value = result.kind == JYT_BOOL ? result.as.bool_value : 0; jyt_value_release(result); return value; }
JytValue *jyt_llvm_stream_set_timeout_value(JytValue *handle, JytValue *timeout) { return jyt_llvm_box_value(jyt_stream_set_timeout_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), timeout ? jyt_value_clone(*timeout) : jyt_nil())); }
JytValue *jyt_llvm_file_seek_value(JytValue *handle, JytValue *offset, JytValue *origin) { return jyt_llvm_box_value(jyt_file_seek_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), offset ? jyt_value_clone(*offset) : jyt_nil(), origin ? jyt_value_clone(*origin) : jyt_nil())); }
JytValue *jyt_llvm_file_tell_value(JytValue *handle) { return jyt_llvm_box_value(jyt_file_tell_builtin(handle ? jyt_value_clone(*handle) : jyt_nil())); }
JytValue *jyt_llvm_file_read_at_value(JytValue *handle, JytValue *offset, JytValue *count) { return jyt_llvm_box_value(jyt_file_read_at_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), offset ? jyt_value_clone(*offset) : jyt_nil(), count ? jyt_value_clone(*count) : jyt_nil())); }
JytValue *jyt_llvm_file_write_at_value(JytValue *handle, JytValue *offset, JytValue *value) { return jyt_llvm_box_value(jyt_file_write_at_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), offset ? jyt_value_clone(*offset) : jyt_nil(), value ? jyt_value_clone(*value) : jyt_nil())); }
JytValue *jyt_llvm_file_truncate_value(JytValue *handle, JytValue *size) { return jyt_llvm_box_value(jyt_file_truncate_builtin(handle ? jyt_value_clone(*handle) : jyt_nil(), size ? jyt_value_clone(*size) : jyt_nil())); }
JytValue *jyt_llvm_file_sync_value(JytValue *handle) { return jyt_llvm_box_value(jyt_file_sync_builtin(handle ? jyt_value_clone(*handle) : jyt_nil())); }
JytValue *jyt_llvm_pipes_create_value(JytValue *capacity) { return jyt_llvm_box_value(jyt_pipes_create_builtin(capacity ? jyt_value_clone(*capacity) : jyt_int(0))); }
JytValue *jyt_llvm_process_spawn_value(JytValue *args, JytValue *options) { return jyt_llvm_box_value(jyt_process_spawn_builtin(args ? jyt_value_clone(*args) : jyt_json_empty_array(), options ? jyt_value_clone(*options) : jyt_json_empty_object())); }
/* jyt_llvm_net_*, jyt_llvm_listener_*, jyt_llvm_connection_*, jyt_llvm_udp_*, jyt_llvm_cancel*,
 * jyt_llvm_io_select*, jyt_llvm_io_reactor_*, jyt_llvm_tls_* live in pal_net_tls.c (rt_tls_crypto). */
JytValue *jyt_llvm_child_wait_value(JytValue *child, JytValue *timeout) { return jyt_llvm_box_value(jyt_child_wait_builtin(child ? jyt_value_clone(*child) : jyt_nil(), timeout ? jyt_value_clone(*timeout) : jyt_int(-1))); }
JytValue *jyt_llvm_child_poll_value(JytValue *child) { return jyt_llvm_box_value(jyt_child_poll_builtin(child ? jyt_value_clone(*child) : jyt_nil())); }
JytValue *jyt_llvm_child_terminate_value(JytValue *child) { return jyt_llvm_box_value(jyt_child_terminate_builtin(child ? jyt_value_clone(*child) : jyt_nil())); }
JytValue *jyt_llvm_child_kill_value(JytValue *child) { return jyt_llvm_box_value(jyt_child_kill_builtin(child ? jyt_value_clone(*child) : jyt_nil())); }
long jyt_llvm_child_pid_i64(JytValue *child) { JytValue out = jyt_child_pid_builtin(child ? jyt_value_clone(*child) : jyt_nil()); long value = out.kind == JYT_INT ? out.as.int_value : -1; jyt_value_release(out); return value; }

long jyt_llvm_cpu_count_i64(void) {
  return jyt_cpu_count_builtin();
}

long jyt_llvm_memory_total_bytes_i64(void) { return jyt_memory_total_bytes_builtin(); }
long jyt_llvm_memory_available_bytes_i64(void) { return jyt_memory_available_bytes_builtin(); }
long jyt_llvm_memory_rss_bytes_i64(void) { return jyt_memory_rss_bytes_builtin(); }

/* jyt_runtime_take_boxed_value lives in jyt_rt_alloc.c (rt_core). */

/* file(path, mode) and pipe(command, mode) with boxed operands, for the prelude functions file and pipe (a nil mode
 * is the one-argument form, mode "r"). The operands are borrowed: the io target copies what it keeps. */
JytValue *jyt_llvm_io_file_value(JytValue *path, JytValue *mode) {
  return jyt_llvm_box_value(jyt_file_value(path ? *path : jyt_nil(), mode ? *mode : jyt_nil()));
}

JytValue *jyt_llvm_io_pipe_value(JytValue *command, JytValue *mode) {
  return jyt_llvm_box_value(jyt_pipe_value(command ? *command : jyt_nil(), mode ? *mode : jyt_nil()));
}

/* read(source): the language form. jyt_read borrows its source, so a path String and a file value read alike. */
JytValue *jyt_llvm_read_value(JytValue *source) {
  return jyt_llvm_box_value(jyt_read(source ? *source : jyt_nil()));
}

JytValue *jyt_llvm_read_lines_value(JytValue *source) {
  return jyt_llvm_box_value(jyt_lines_builtin(source ? jyt_value_clone(*source) : jyt_nil()));
}



JytValue jyt_file_value(JytValue path, JytValue mode) { return jyt_io_target_value("file", path, mode); }
JytValue jyt_pipe_value(JytValue command, JytValue mode) { return jyt_io_target_value("pipe", command, mode); }




JytValue jyt_stdin_value(void) { return jyt_string("stdin"); }
JytValue jyt_stdout_value(void) { return jyt_string("stdout"); }
JytValue jyt_stderr_value(void) { return jyt_string("stderr"); }


JytValue *jyt_llvm_read_bytes_value(JytValue *path) { return jyt_llvm_box_value(jyt_read_bytes_builtin(JYT_F_CLONE(path))); }
JytValue *jyt_llvm_read_text_value(JytValue *path) { return jyt_llvm_box_value(jyt_read_text_builtin(JYT_F_CLONE(path))); }
JytStr jyt_llvm_read_text_str(JytValue *path) {
  JytValue res = jyt_read_text_builtin(JYT_F_CLONE(path));
  if (res.kind == JYT_STRING) {
    JytStr out = jyt_value_to_heystr_owned(&res);
    jyt_value_release(res);
    return out;
  }
  jyt_value_release(res);
  return jyt_str_from_bytes("", 0);
}
JytValue *jyt_llvm_env_pid_value(void) { return jyt_llvm_box_value(jyt_env_pid_builtin()); }
int64_t jyt_llvm_env_pid_i64(void) { return (int64_t)jyt_env_pid_builtin().as.int_value; }
JytValue *jyt_llvm_path_mkdir_mode_value(JytValue *path, JytValue *mode) { return jyt_llvm_box_value(jyt_path_mkdir_mode_builtin(JYT_F_CLONE(path), JYT_F_CLONE(mode))); }
JytValue *jyt_llvm_path_chmod_value(JytValue *path, JytValue *mode) { return jyt_llvm_box_value(jyt_path_chmod_builtin(JYT_F_CLONE(path), JYT_F_CLONE(mode))); }
JytValue *jyt_llvm_path_symlink_value(JytValue *target, JytValue *path) { return jyt_llvm_box_value(jyt_path_symlink_builtin(JYT_F_CLONE(target), JYT_F_CLONE(path))); }
JytValue *jyt_llvm_path_unlink_value(JytValue *path) { return jyt_llvm_box_value(jyt_path_unlink_builtin(JYT_F_CLONE(path))); }
JytValue *jyt_llvm_path_realpath_value(JytValue *path) { return jyt_llvm_box_value(jyt_path_realpath_builtin(JYT_F_CLONE(path))); }



static long jyt_io_read_step(JytValue *wake) {
  jyt_llvm_release_value_ptr(wake);
  JytValue source = jyt_current_actor_arg_clone(0);
  JytValue watcher = jyt_current_actor_arg_clone(1);
  JytValue data = jyt_read(source);
  JytJsonObject *object = jyt_json_object_new();
  jyt_json_object_set_take(object, "event", jyt_string("read"));
  jyt_json_object_set_take(object, "data", jyt_value_clone(data));
  JytValue message = jyt_json_value_take(object);
  jyt_actor_send_value(watcher, message);
  jyt_value_release(message);
  jyt_value_release(data);
  jyt_value_release(source);
  jyt_value_release(watcher);
  return 0;
}

JYT_RT_INTERNAL JytValue jyt_read_async(JytValue source, JytValue watcher) {
  JytValue args[2] = {jyt_value_clone(source), jyt_value_clone(watcher)};
  JytValue actor = jyt_actor_spawn_record_owned("io_read", jyt_io_read_step, 0, 2, args);
  jyt_actor_send_move_value(actor, jyt_bool(1));
  return actor;
}

JytValue *jyt_llvm_path_exists_value(JytValue *arg0) {
  JytValue v0 = arg0 ? jyt_value_clone(*arg0) : jyt_nil();
  return jyt_llvm_box_value(jyt_path_exists_builtin(v0));
}

JytValue *jyt_llvm_read_async_value(JytValue *source, JytValue *watcher) {
  JytValue source_value = source ? jyt_value_clone(*source) : jyt_nil();
  JytValue watcher_value = watcher ? jyt_value_clone(*watcher) : jyt_nil();
  JytValue task = jyt_read_async(source_value, watcher_value);
  jyt_value_release(source_value);
  jyt_value_release(watcher_value);
  return jyt_llvm_box_value(task);
}

/* Result semantics, including validation/rename/directory fsync, stay in the
 * language builtin. The resolved ABI borrows its two tagged input carriers. */
JytValue *jyt_llvm_path_write_atomic_value(JytValue *path, JytValue *text) {
  return jyt_llvm_box_value(jyt_path_write_atomic_builtin(
      path ? jyt_value_clone(*path) : jyt_nil(),
      text ? jyt_value_clone(*text) : jyt_nil()));
}

JytValue *jyt_llvm_path_move_value(JytValue *source, JytValue *destination) {
  return jyt_llvm_box_value(jyt_path_move_builtin(
      source ? jyt_value_clone(*source) : jyt_nil(),
      destination ? jyt_value_clone(*destination) : jyt_nil()));
}

JytValue *jyt_llvm_path_ensure_dir_value(const char *path) {
  if (!path) return jyt_llvm_box_value(jyt_nil());

  return jyt_llvm_box_value(jyt_path_ensure_dir_builtin(jyt_sds_value(path)));
}

JytValue *jyt_llvm_path_temp_dir_value(const char *parent, const char *prefix) {
  if (!parent || !prefix) return jyt_llvm_box_value(jyt_nil());

  return jyt_llvm_box_value(jyt_path_temp_dir_builtin(
      jyt_string(parent ? parent : ""), jyt_string(prefix ? prefix : "")));
}

JytValue *jyt_llvm_path_make_executable_value(const char *path) {
  if (!path) return jyt_llvm_box_value(jyt_nil());

  return jyt_llvm_box_value(jyt_path_make_executable_builtin(jyt_string(path ? path : "")));
}

JYT_RT_INTERNAL int jyt_wait_fd_readable(int fd, long timeout_ms) {
  jyt_turn_flush_sends();
  struct pollfd pfd;
  pfd.fd = fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  int ready;
  do { ready = poll(&pfd, 1, 0); } while (ready < 0 && errno == EINTR);
  if (ready != 0 || timeout_ms == 0) return ready;
  int parked = jyt_fiber_wait_fd(fd, 0, timeout_ms);
  if (parked >= -1) return parked;
  jyt_worker_before_blocking();
  do { ready = poll(&pfd, 1, (int)timeout_ms); } while (ready < 0 && errno == EINTR);
  return ready;
}

JytValue jyt_path_is_dir_builtin(JytValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "path_is_dir path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  int is_dir = 0;
  if (path_value.kind == JYT_STRING) {
    JytCstrLease lease;
    const char *path = jyt_cstr_lease_take(&lease, &path_value, "jyt_path_is_dir_builtin");
    struct stat st;
    is_dir = path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
    if (path) jyt_cstr_lease_close(&lease);
  } else {
    jyt_runtime_error("is_dir expects a path string");
  }
  jyt_value_release(path_value); path_value = jyt_nil();
  { JytValue returned = jyt_bool(is_dir); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

JytValue jyt_path_is_file_builtin(JytValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "path_is_file path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  int is_file = 0;
  if (path_value.kind == JYT_STRING) {
    JytCstrLease lease;
    const char *path = jyt_cstr_lease_take(&lease, &path_value, "jyt_path_is_file_builtin");
    struct stat st;
    is_file = path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
    if (path) jyt_cstr_lease_close(&lease);
  } else {
    jyt_runtime_error("is_file expects a path string");
  }
  jyt_value_release(path_value); path_value = jyt_nil();
  { JytValue returned = jyt_bool(is_file); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}
