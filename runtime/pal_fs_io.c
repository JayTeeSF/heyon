// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"

/* hey_io_kind_is_actor_governed is static inline in hey_rt_internal.h. */

int hey_io_handle_is_governed_value(HeyValue value) {
  return value.kind == HEY_IO_HANDLE && value.as.io_handle_value &&
         hey_io_kind_is_actor_governed(value.as.io_handle_value->io_kind);
}

int hey_io_handle_is_transfer_armed(HeyValue value) {
  return value.kind == HEY_IO_HANDLE && value.as.io_handle_value &&
         value.as.io_handle_value->transfer_armed;
}

/* Clear the one-shot transfer arm on a governed handle (used when an enqueue FAILS: the atom was never taken,
   so the sender keeps a valid, usable socket -- but we disarm it so a later accidental send still rejects). */
void hey_io_handle_disarm_transfer(HeyValue value) {
  if (value.kind == HEY_IO_HANDLE && value.as.io_handle_value)
    value.as.io_handle_value->transfer_armed = 0;
}

/* STRUCTURAL TAKE of the single OS-resource atom. This is the owned/take boundary: the fd (+ SSL*, timeout,
 * mapping) is MOVED out of `source` into a fresh, sole-owned, unarmed struct for the receiver, and `source`
 * is POISONED in place (every OS-owning field dropped) so its eventual release closes/frees nothing and any
 * later Io.* on it is a clean error. Ownership is expressed by the move itself, not inferred from a refcount.
 * The caller guarantees `source` is a governed, armed, non-poisoned handle and that this is the committed
 * crossing (a failed enqueue must NOT reach here -- see hey_actor_enqueue_take). `value`'s ref is consumed. */
HEY_RT_INTERNAL HeyValue hey_io_handle_commit_transfer(HeyValue value) {
  HeyIoHandle *source = value.as.io_handle_value;
  HeyIoHandle *moved = (HeyIoHandle *)hey_xmalloc(sizeof(HeyIoHandle));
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
  moved->path = source->path ? hey_strdup(source->path) : NULL;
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
  hey_alloc_stats_add(&hey_alloc_stats.io_transfer_takes, 1);
  hey_alloc_stats_add(&hey_alloc_stats.io_transfer_poisons, 1);
  hey_value_release(value); /* drop this crossing's ref to the (now-husk) source */
  HeyValue out = {0};
  out.kind = HEY_IO_HANDLE;
  out.as.io_handle_value = moved;
  return out;
}

/* Actor-boundary gate for a governed io-handle at a COMMITTED crossing: reject an unarmed (accidental) or
 * already-moved handle; structurally take an armed one. Uniqueness is NOT re-derived from a refcount here --
 * it was asserted structurally by Io.into_actor via a borrow (see hey_io_into_actor_arm_*). Ungoverned kinds
 * pass through unchanged. */
HeyValue hey_io_handle_cross_actor_boundary(HeyValue value) {
  HeyIoHandle *source = value.as.io_handle_value;
  if (!source) return value;
  if (!hey_io_kind_is_actor_governed(source->io_kind)) {
    atomic_store_explicit(&source->shared_cross_thread, 1, memory_order_release);
    return value;
  }
  if (source->poisoned) {
    hey_runtime_error("an io-handle whose ownership was already moved cannot cross an actor boundary again");
    hey_value_release(value);
    return hey_nil();
  }
  if (!source->transfer_armed) {
    hey_runtime_error("a socket/io-handle cannot cross an actor boundary by send; use Io.into_actor to transfer ownership explicitly");
    hey_value_release(value);
    return hey_nil();
  }
  return hey_io_handle_commit_transfer(value);
}

__attribute__((constructor))
static void hey_rt_register_io_handle_ops(void) {
  hey_rt_io_handle_cross_actor_fn = hey_io_handle_cross_actor_boundary;
}

HeyValue *hey_llvm_io_into_actor_borrowed(HeyValue *handle) {
  if (!handle || handle->kind != HEY_IO_HANDLE || !handle->as.io_handle_value) {
    hey_runtime_error("Io.into_actor requires an io-handle");
    return hey_llvm_box_value(hey_nil());
  }
  HeyIoHandle *source = handle->as.io_handle_value;
  if (!hey_io_kind_is_actor_governed(source->io_kind)) {
    return hey_llvm_box_value(hey_value_clone(*handle));
  }
  if (source->poisoned) {
    hey_runtime_error("Io.into_actor cannot move an io-handle whose ownership was already moved");
    return hey_llvm_box_value(hey_nil());
  }
  if (handle->box_refs > 0 || atomic_load_explicit(&source->refs, memory_order_acquire) != 1) {
    hey_runtime_error("Io.into_actor requires sole ownership of the io-handle");
    return hey_llvm_box_value(hey_nil());
  }
  source->transfer_armed = 1;
  hey_alloc_stats_add(&hey_alloc_stats.io_transfer_arms, 1);
  return hey_llvm_box_value(hey_value_clone(*handle));
}


static int hey_mkdir_p_for_file(const char *path) {
  if (!path || !*path) return 0;
  char *copy = hey_strdup(path);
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

static void hey_write_text_to_path_mode(const char *path, const char *text, size_t length, int newline, const char *mode) {
  if (!hey_mkdir_p_for_file(path)) {
    hey_runtime_error("could not create parent directory for write/log");
    return;
  }
  FILE *file = fopen(path, mode && *mode ? mode : "wb");
  if (!file) {
    hey_runtime_error("could not open file for write/log");
    return;
  }
  if (length) fwrite(text, 1, length, file);
  if (newline) fputc('\n', file);
  fclose(file);
}

/* hey_says, hey_print, hey_warn live in hey_rt_errors.c (rt_core). */

void hey_write_mode(HeyValue target, HeyValue value, HeyValue mode) {
  if (!hey_io_target_require_cstr(target, "write target") || !hey_cstr_value_require(mode, "write mode")) return;
  if (hey_browser_capability_profile_enabled() &&
      !(target.kind == HEY_NIL || hey_value_is_string_literal(target, "stdout") ||
        hey_value_is_string_literal(target, "stderr"))) {
    hey_browser_capability_require("filesystem access");
  }
  /* Inputs are borrowed. Own every acquired rendering/path buffer before a
   * later conversion or filesystem error can unwind this operation. */
  HeyTextView text = {NULL, 0, NULL};
  char *mode_text = NULL, *owned_path = NULL, *owned_target_mode = NULL;
  void *temporary_slots[] = {&text.owned, &mode_text, &owned_path, &owned_target_mode};
  HeyFrameCleanup temporary_frame;
  hey_frame_cleanup_push(&temporary_frame, temporary_slots, "ffff", 4);
  text = hey_text_view(&value);
  mode_text = hey_io_mode_cstr(mode, "wb");
  if (target.kind == HEY_NIL || hey_value_is_string_literal(target, "stdout")) {
    hey_write_text_to_stream(stdout, text.data, text.length, 0, &hey_stdout_mutex);
  } else if (hey_value_is_string_literal(target, "stderr")) {
    hey_write_text_to_stream(stderr, text.data, text.length, 0, &hey_stdout_mutex);
  } else if (target.kind == HEY_STRING) {
    HeyCstrLease lease;
    const char *path = hey_cstr_lease_open(&lease, &target, "write target");
    if (path) {
      hey_write_text_to_path_mode(path, text.data, text.length, 0, mode_text);
      hey_cstr_lease_close(&lease);
    }
  } else if (hey_io_target_is_kind(target, "file")) {
    owned_path = hey_json_field_owned_cstr(target, "path");
    owned_target_mode = hey_json_field_owned_cstr(target, "mode");
    hey_write_text_to_path_mode(owned_path ? owned_path : "", text.data, text.length, 0,
                               (mode.kind == HEY_NIL && owned_target_mode) ? owned_target_mode : mode_text);
  } else if (hey_io_target_is_kind(target, "pipe") || hey_io_target_is_kind(target, "socket") || hey_io_target_is_kind(target, "buffer")) {
    hey_runtime_error("this I/O target is reserved but not implemented yet");
  } else {
    hey_runtime_error("write target must be nil, stdout(), stderr(), a file path string, or an I/O target");
  }
  free(owned_target_mode); owned_target_mode = NULL;
  free(owned_path); owned_path = NULL;
  free(mode_text); mode_text = NULL;
  free(text.owned); text.owned = NULL;
  hey_frame_cleanup_pop(&temporary_frame);
}

void hey_log(HeyValue path, HeyValue value) {
  if (!hey_io_target_require_cstr(path, "log path")) return;
  hey_browser_capability_require("filesystem access");
  HeyTextView text = hey_text_view(&value);
if (path.kind == HEY_STRING) {
  HeyCstrLease lease;
  const char *name = hey_cstr_lease_open(&lease, &path, "log path");
  if (name) {
    hey_write_text_to_path_mode(name, text.data, text.length, 1, "ab");
    hey_cstr_lease_close(&lease);
  }
}
  else if (hey_io_target_is_kind(path, "file")) {
    char *file_path = hey_json_field_owned_cstr(path, "path");
    hey_write_text_to_path_mode(file_path ? file_path : "", text.data, text.length, 1, "ab");
    free(file_path);
  } else hey_runtime_error("log path must be a string or file() target");
  free(text.owned);
}

HeyValue hey_read(HeyValue source) {
  return hey_read_mode(source, hey_nil());
}

/* Files.read_bytes(path) (C14): every byte of the file as Bytes. */
HeyValue hey_read_bytes_builtin(HeyValue path) {
  HeyValue text = hey_nil();
  void *owned_slots[] = {&path, &text};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  text = hey_read(path);
  if (text.kind != HEY_STRING) {
    HeyValue returned = text; text = hey_nil();
    hey_owned_values_close(&owned_frame);
    return returned;
  }
  HeyValue out = hey_bytes_from_parts((const unsigned char *)hey_string_value_data(&text), hey_string_length(&text));
  hey_owned_values_close(&owned_frame);
  return out;
}

/* Files.read_text(path) (L-STR-03): reads the file as validated UTF-8 text, failing fast on embedded
 * NUL bytes or invalid UTF-8 sequences instead of silently truncating or corrupting binary data. */
HeyValue hey_read_text_builtin(HeyValue path) {
  HeyValue text = hey_nil();
  void *owned_slots[] = {&path, &text};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  text = hey_read(path);
  if (text.kind == HEY_STRING) {
    const char *data = hey_string_value_data(&text);
    size_t length = hey_string_length(&text);
    if (length > 0 && memchr(data, 0, length)) {
      hey_value_release(text); text = hey_nil();
      hey_runtime_error("Files.read_text found a NUL byte; use Files.read for every byte or Files.read_bytes for Bytes");
      hey_owned_values_close(&owned_frame);
      return hey_string("");
    }
    if (length > 0 && !hey_bytes_are_utf8((const unsigned char *)data, length)) {
      hey_value_release(text); text = hey_nil();
      hey_runtime_error("Files.read_text found invalid UTF-8 bytes; use Files.read for every byte or Files.read_bytes for Bytes");
      hey_owned_values_close(&owned_frame);
      return hey_string("");
    }
  }
  HeyValue returned = text; text = hey_nil();
  hey_owned_values_close(&owned_frame);
  return returned;
}

HeyValue hey_read_mode(HeyValue source, HeyValue mode) {
  if (!hey_io_target_require_cstr(source, "read source") || !hey_cstr_value_require(mode, "read mode")) return hey_string("");
  if (hey_browser_capability_profile_enabled() &&
      !(source.kind == HEY_NIL || hey_value_is_string_literal(source, "stdin"))) {
    hey_browser_capability_require("filesystem access");
  }
  FILE *file = NULL;
  int close_file = 0;
  char *mode_text = hey_io_mode_cstr(mode, "rb");
  if (source.kind == HEY_NIL || hey_value_is_string_literal(source, "stdin")) {
    file = stdin;
  } else if (source.kind == HEY_STRING) {
    HeyCstrLease lease;
    const char *path = hey_cstr_lease_open(&lease, &source, "read source");
    if (path) {
      if (getenv("HEY_INTERNAL_COMPILER_INPUT_TRACE")) fprintf(stderr, "compiler-input-read process=%ld path=%s\n", (long)getpid(), path);
      file = fopen(path, mode_text);
      hey_cstr_lease_close(&lease);
    }
    close_file = 1;
  } else if (hey_io_target_is_kind(source, "file")) {
    char *path = hey_json_field_owned_cstr(source, "path");
    char *target_mode = hey_json_field_owned_cstr(source, "mode");
    file = fopen(path ? path : "", (mode.kind == HEY_NIL && target_mode) ? target_mode : mode_text);
    close_file = 1;
    free(path);
    free(target_mode);
  } else {
    hey_runtime_error("read source must be nil, stdin(), a file path string, or file() target");
    free(mode_text);
    return hey_string("");
  }
  free(mode_text);
  if (!file) {
    hey_runtime_error("could not open read file");
    return hey_string("");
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
  return hey_string_take(buf, len);
}

/* hey_array_append_cstr_range lives in hey_rt_strings.c (containers member) so container/string
 * callers do not pull io_fs_proc into compute-only binaries. */

HeyValue hey_lines_builtin(HeyValue source) {
  HeyValue text = hey_read(source);
  HeyJsonArray *array = hey_json_array_new();
  if (text.kind != HEY_STRING) {
    hey_value_release(text);
    return hey_json_array_value_take(array);
  }
  const char *cursor = hey_string_value_data(&text);
  const char *end = cursor + hey_string_length(&text);
  const char *line_start = cursor;
  while (cursor != end) {
    if (*cursor == '\n') {
      size_t len = (size_t)(cursor - line_start);
      if (len > 0 && line_start[len - 1] == '\r') len--;
      hey_array_append_cstr_range(array, line_start, len);
      cursor++;
      line_start = cursor;
    } else {
      cursor++;
    }
  }
  if (cursor != line_start) hey_array_append_cstr_range(array, line_start, (size_t)(cursor - line_start));
  hey_value_release(text);
  return hey_json_array_value_take(array);
}

HeyValue hey_read_range_builtin(HeyValue path_value, HeyValue offset_value, HeyValue count_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value, &offset_value, &count_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
  if (!hey_cstr_value_require(path_value, "read_range path_value")) {
    hey_value_release(path_value); path_value = hey_nil(); hey_value_release(offset_value); offset_value = hey_nil(); hey_value_release(count_value); count_value = hey_nil();
    { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }

  hey_browser_capability_require("filesystem access");
  HeyCstrLease lease;
  const char *path = path_value.kind == HEY_STRING ? hey_cstr_lease_take(&lease, &path_value, "file path") : NULL;
  long offset = offset_value.kind == HEY_INT ? offset_value.as.int_value : -1;
  long count = count_value.kind == HEY_INT ? count_value.as.int_value : -1;
  HeyValue out = hey_string("");
  if (!path || offset < 0 || count < 0) {
    hey_runtime_error("read_range expects a path string, non-negative offset, and non-negative count");
  } else if (count > 0) {
    FILE *file = fopen(path, "rb");
    if (!file) {
      hey_runtime_error("read_range could not open file");
    } else {
      if (fseek(file, offset, SEEK_SET) != 0) {
        hey_runtime_error("read_range could not seek file");
      } else {
        char *buffer = (char *)hey_xmalloc((size_t)count + 1);
        size_t read_count = fread(buffer, 1, (size_t)count, file);
        buffer[read_count] = '\0';
        hey_value_release(out);
        out = hey_string_from_range(buffer, read_count);
        free(buffer);
      }
      fclose(file);
    }
  }
  if (path) hey_cstr_lease_close(&lease);
  hey_value_release(path_value); path_value = hey_nil();
  hey_value_release(offset_value); offset_value = hey_nil();
  hey_value_release(count_value); count_value = hey_nil();
  { HeyValue returned = out; hey_frame_cleanup_pop(&owned_frame); return returned; }
}

HeyValue hey_read_bytes_range_builtin(HeyValue path_value, HeyValue offset_value, HeyValue count_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value, &offset_value, &count_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VVV", 3);
  if (!hey_cstr_value_require(path_value, "read_bytes_range path_value")) {
    hey_value_release(path_value); path_value = hey_nil(); hey_value_release(offset_value); offset_value = hey_nil(); hey_value_release(count_value); count_value = hey_nil();
    { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }

  hey_browser_capability_require("filesystem access");
  HeyCstrLease lease;
  const char *path = path_value.kind == HEY_STRING ? hey_cstr_lease_take(&lease, &path_value, "file path") : NULL;
  long offset = offset_value.kind == HEY_INT ? offset_value.as.int_value : -1;
  long count = count_value.kind == HEY_INT ? count_value.as.int_value : -1;
  HeyValue out = hey_nil();
  if (!path || offset < 0 || count < 0) {
    out = hey_bytes_from_parts(NULL, 0);
    hey_runtime_error("read_bytes_at expects a path string, non-negative offset, and non-negative count");
  } else if (count == 0) {
    out = hey_bytes_from_parts(NULL, 0);
  } else {
    int fd = open(path, O_RDONLY);
    if (fd < 0) {
      out = hey_bytes_from_parts(NULL, 0);
      hey_runtime_error("read_bytes_at could not open file");
    } else {
      HeyBytesBacking *backing = hey_bytes_backing_new_uninit((size_t)count);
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
      out = hey_bytes_from_backing(backing, 0, total, 0);
      /* Raise after the descriptor and backing are retired. */
      if (read_failed) hey_runtime_error("read_bytes_at failed");
    }
  }
  if (path) hey_cstr_lease_close(&lease);
  hey_value_release(path_value); path_value = hey_nil();
  hey_value_release(offset_value); offset_value = hey_nil();
  hey_value_release(count_value); count_value = hey_nil();
  { HeyValue returned = out; hey_frame_cleanup_pop(&owned_frame); return returned; }
}

HeyValue hey_map_readonly_builtin(HeyValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!hey_cstr_value_require(path_value, "map_readonly path_value")) {
    hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }

  hey_browser_capability_require("filesystem access");
  HeyCstrLease lease;
  const char *path = path_value.kind == HEY_STRING ? hey_cstr_lease_take(&lease, &path_value, "file path") : NULL;
  if (!path) {
    if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_result_error_cstr("invalid_path", "map_readonly expects a path string"); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    size_t n = strlen(path) + 64;
    char *message = (char *)hey_xmalloc(n);
    snprintf(message, n, "map_readonly could not open file: %s", path);
    HeyValue out = hey_result_error_cstr("file_open_failed", message);
    free(message);
    if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = out; hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 0) {
    close(fd);
    if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_result_error_cstr("file_stat_failed", "map_readonly could not stat file"); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  size_t length = (size_t)st.st_size;
  if (length == 0) {
    close(fd);
    if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_result_ok_take(hey_bytes_from_parts(NULL, 0)); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  void *mapped = mmap(NULL, length, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (mapped == MAP_FAILED) {
    if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_result_error_cstr("mmap_failed", "map_readonly could not map file"); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  HeyBytesBacking *backing = hey_bytes_backing_new_mapped((unsigned char *)mapped, length);
  HeyValue bytes = hey_bytes_from_backing(backing, 0, length, 0);
  if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
  { HeyValue returned = hey_result_ok_take(bytes); hey_frame_cleanup_pop(&owned_frame); return returned; }
}

HEY_RT_INTERNAL HeyValue hey_io_handle_value_take(HeyIoHandle *handle) {
  HeyValue value = {0};
  value.kind = HEY_IO_HANDLE;
  value.as.io_handle_value = handle;
  return value;
}

HEY_RT_INTERNAL HeyIoHandle *hey_io_handle_new(HeyIoKind kind, int fd, FILE *file, const char *label) {
  HeyIoHandle *handle = (HeyIoHandle *)hey_xmalloc(sizeof(HeyIoHandle));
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
  handle->path = hey_strdup(label ? label : "");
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

HEY_RT_INTERNAL HeyValue hey_io_error(const char *code, const char *message) {
  return hey_result_error_cstr(code, message);
}

static pthread_once_t hey_stdin_handle_once = PTHREAD_ONCE_INIT;
static HeyIoHandle *hey_stdin_handle_singleton = NULL;

static void hey_init_stdin_handle(void) {
  hey_stdin_handle_singleton = hey_io_handle_new(HEY_IO_PIPE_READ, STDIN_FILENO, NULL, "stdin");
  atomic_store_explicit(&hey_stdin_handle_singleton->shared_cross_thread, 1, memory_order_release);
}

static HeyIoHandle *hey_io_stdin_handle(void) {
  pthread_once(&hey_stdin_handle_once, hey_init_stdin_handle);
  return hey_stdin_handle_singleton;
}

static HeyIoHandle *hey_io_stream_handle(HeyValue value, const char *operation) {
  if (hey_value_is_string_literal(value, "stdin")) {
    return hey_io_stdin_handle();
  }
  if (value.kind != HEY_IO_HANDLE || !value.as.io_handle_value) {
    char message[160];
    snprintf(message, sizeof(message), "%s expects an I/O handle", operation);
    hey_runtime_error(message);
    return NULL;
  }
  HeyIoHandle *handle = value.as.io_handle_value;
  if (handle->poisoned) {
    char message[192];
    snprintf(message, sizeof(message), "%s on an io-handle whose ownership was moved to another actor via Io.into_actor; this reference is poisoned", operation);
    hey_runtime_error(message);
    return NULL;
  }
  if (handle->io_kind == HEY_IO_PROCESS || handle->io_kind == HEY_IO_LISTENER || handle->io_kind == HEY_IO_UDP || handle->io_kind == HEY_IO_CANCEL || handle->io_kind == HEY_IO_MAPPING) {
    char message[160];
    snprintf(message, sizeof(message), "%s expects a readable/writable stream handle", operation);
    hey_runtime_error(message);
    return NULL;
  }
  return handle;
}

static HeyIoHandle *hey_io_file_handle(HeyValue value, const char *operation) {
  if (value.kind != HEY_IO_HANDLE || !value.as.io_handle_value || value.as.io_handle_value->io_kind != HEY_IO_FILE) {
    char message[160];
    snprintf(message, sizeof(message), "%s expects a file handle", operation);
    hey_runtime_error(message);
    return NULL;
  }
  return value.as.io_handle_value;
}

static int hey_io_origin_value(HeyValue origin, int *whence) {
  if (origin.kind == HEY_STRING) {
    if (hey_string_value_compare_cstr(&origin, "start") == 0) { *whence = SEEK_SET; return 1; }
    if (hey_string_value_compare_cstr(&origin, "current") == 0) { *whence = SEEK_CUR; return 1; }
    if (hey_string_value_compare_cstr(&origin, "end") == 0) { *whence = SEEK_END; return 1; }
  }
  return 0;
}

HeyValue hey_file_open_builtin(HeyValue path_value, HeyValue mode_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value, &mode_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!hey_cstr_value_require(path_value, "file_open path_value") || !hey_cstr_value_require(mode_value, "file_open mode_value")) {
    hey_value_release(path_value); path_value = hey_nil(); hey_value_release(mode_value); mode_value = hey_nil();
    { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }

  hey_browser_capability_require("filesystem access");
  const char *c_mode = NULL;
  if (mode_value.kind == HEY_STRING) {
    if (hey_string_value_compare_cstr(&mode_value, "read") == 0) c_mode = "rb";
    else if (hey_string_value_compare_cstr(&mode_value, "write") == 0) c_mode = "wb";
    else if (hey_string_value_compare_cstr(&mode_value, "append") == 0) c_mode = "ab+";
    else if (hey_string_value_compare_cstr(&mode_value, "read_write") == 0) c_mode = "rb+";
    else if (hey_string_value_compare_cstr(&mode_value, "create_read_write") == 0) c_mode = "wb+";
  }
  if (path_value.kind != HEY_STRING || !c_mode) {
    hey_value_release(path_value); path_value = hey_nil(); hey_value_release(mode_value); mode_value = hey_nil();
    { HeyValue returned = hey_io_error("invalid_file_mode", "Files.open expects a path and read/write/append/read_write/create_read_write mode"); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  HeyCstrLease lease;
  const char *path = hey_cstr_lease_take(&lease, &path_value, "file_open path");
  if (!path) { hey_value_release(path_value); path_value = hey_nil(); hey_value_release(mode_value); mode_value = hey_nil(); { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; } }
  FILE *file = fopen(path, c_mode);
  if (!file) {
    char message[512];
    snprintf(message, sizeof(message), "could not open %s: %s", path, strerror(errno));
    hey_cstr_lease_close(&lease); hey_value_release(path_value); path_value = hey_nil(); hey_value_release(mode_value); mode_value = hey_nil();
    { HeyValue returned = hey_io_error("file_open_failed", message); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  HeyIoHandle *handle = hey_io_handle_new(HEY_IO_FILE, fileno(file), file, path);
  hey_cstr_lease_close(&lease); hey_value_release(path_value); path_value = hey_nil(); hey_value_release(mode_value); mode_value = hey_nil();
  { HeyValue returned = hey_result_ok_take(hey_io_handle_value_take(handle)); hey_frame_cleanup_pop(&owned_frame); return returned; }
}

HeyValue hey_file_lock_exclusive_builtin(HeyValue handle_value) {
  hey_browser_capability_require("filesystem access");
  HeyIoHandle *handle = hey_io_file_handle(handle_value, "Files.lock_exclusive");
  if (!handle) { hey_value_release(handle_value); return hey_io_error("invalid_handle", "Files.lock_exclusive expects a file handle"); }
  pthread_mutex_lock(&handle->mutex);
  if (handle->closed || handle->fd < 0) {
    pthread_mutex_unlock(&handle->mutex);
    hey_value_release(handle_value);
    return hey_io_error("handle_closed", "Files.lock_exclusive cannot lock a closed handle");
  }
  int rc = flock(handle->fd, LOCK_EX | LOCK_NB);
  int saved = errno;
  pthread_mutex_unlock(&handle->mutex);
  hey_value_release(handle_value);
  if (rc == 0) return hey_result_ok_take(hey_bool(1));
  if (saved == EWOULDBLOCK || saved == EAGAIN) return hey_io_error("file_lock_busy", "exclusive file lock is already held");
  return hey_io_error("file_lock_failed", strerror(saved));
}

HeyValue hey_io_open_mapping_builtin(HeyValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!hey_cstr_value_require(path_value, "io_open_mapping path_value")) {
    hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }

  hey_browser_capability_require("filesystem access");
  HeyCstrLease lease;
  const char *path = path_value.kind == HEY_STRING ? hey_cstr_lease_take(&lease, &path_value, "file path") : NULL;
  if (!path) {
    if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_io_error("invalid_path", "Files.open_mapping expects a path string"); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  int fd = open(path, O_RDONLY);
  if (fd < 0) {
    char message[512];
    snprintf(message, sizeof(message), "could not open %s: %s", path, strerror(errno));
    if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_io_error("file_open_failed", message); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size < 0) {
    close(fd);
    if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_io_error("file_stat_failed", "open_mapping could not stat file"); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  size_t length = (size_t)st.st_size;
  HeyBytesBacking *backing = NULL;
  if (length == 0) {
    backing = hey_bytes_backing_new_owned(NULL, 0);
  } else {
    void *mapped = mmap(NULL, length, PROT_READ, MAP_PRIVATE, fd, 0);
    if (mapped == MAP_FAILED) {
      close(fd);
      if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
      { HeyValue returned = hey_io_error("mmap_failed", "open_mapping could not map file"); hey_frame_cleanup_pop(&owned_frame); return returned; }
    }
    backing = hey_bytes_backing_new_mapped((unsigned char *)mapped, length);
  }
  close(fd);
  HeyIoHandle *handle = hey_io_handle_new(HEY_IO_MAPPING, -1, NULL, path);
  handle->mapping_backing = backing;
  handle->mapping_length = length;
  if (path) { hey_cstr_lease_close(&lease); } hey_value_release(path_value); path_value = hey_nil();
  { HeyValue returned = hey_result_ok_take(hey_io_handle_value_take(handle)); hey_frame_cleanup_pop(&owned_frame); return returned; }
}

static HeyIoHandle *hey_io_mapping_handle(HeyValue value, const char *operation) {
  if (value.kind != HEY_IO_HANDLE || !value.as.io_handle_value || value.as.io_handle_value->io_kind != HEY_IO_MAPPING) {
    char message[160];
    snprintf(message, sizeof(message), "%s expects a mapping handle", operation);
    hey_runtime_error(message);
    return NULL;
  }
  return value.as.io_handle_value;
}

HeyValue hey_io_mapping_bytes_builtin(HeyValue handle_value) {
  HeyIoHandle *handle = hey_io_mapping_handle(handle_value, "mapping_bytes");
  if (!handle) { hey_value_release(handle_value); return hey_io_error("invalid_handle", "invalid mapping handle"); }
  pthread_mutex_lock(&handle->mutex);
  if (handle->closed || !handle->mapping_backing) {
    pthread_mutex_unlock(&handle->mutex);
    hey_value_release(handle_value);
    return hey_io_error("handle_closed", "mapping is closed");
  }
  HeyValue bytes = hey_bytes_from_backing(handle->mapping_backing, 0, handle->mapping_length, 1);
  pthread_mutex_unlock(&handle->mutex);
  hey_value_release(handle_value);
  return hey_result_ok_take(bytes);
}

HeyValue hey_io_mapping_slice_builtin(HeyValue handle_value, HeyValue start_value, HeyValue finish_value) {
  long start = start_value.kind == HEY_INT ? start_value.as.int_value : -1;
  long finish = finish_value.kind == HEY_INT ? finish_value.as.int_value : -1;
  HeyIoHandle *handle = hey_io_mapping_handle(handle_value, "mapping_slice");
  if (!handle || start < 0 || finish < start) {
    hey_value_release(handle_value); hey_value_release(start_value); hey_value_release(finish_value);
    return hey_io_error("invalid_range", "mapping_slice requires 0 <= start <= finish");
  }
  pthread_mutex_lock(&handle->mutex);
  if (handle->closed || !handle->mapping_backing) {
    pthread_mutex_unlock(&handle->mutex);
    hey_value_release(handle_value); hey_value_release(start_value); hey_value_release(finish_value);
    return hey_io_error("handle_closed", "mapping is closed");
  }
  size_t from = (size_t)start > handle->mapping_length ? handle->mapping_length : (size_t)start;
  size_t to = (size_t)finish > handle->mapping_length ? handle->mapping_length : (size_t)finish;
  HeyValue bytes = hey_bytes_from_backing(handle->mapping_backing, from, to - from, 1);
  pthread_mutex_unlock(&handle->mutex);
  hey_value_release(handle_value); hey_value_release(start_value); hey_value_release(finish_value);
  return hey_result_ok_take(bytes);
}

HeyValue hey_io_capabilities_builtin(HeyValue handle_value) {
  HeyIoHandle *handle = handle_value.kind == HEY_IO_HANDLE ? handle_value.as.io_handle_value : NULL;
  if (!handle) { hey_value_release(handle_value); return hey_io_error("invalid_handle", "capabilities expects an I/O handle"); }
  int readable = 0, writable = 0, seekable = 0, pollable = 0;
  const char *kind = "io";
  switch (handle->io_kind) {
  case HEY_IO_FILE: kind = "file"; readable = 1; writable = 1; seekable = 1; break;
  case HEY_IO_MAPPING: kind = "mapping"; readable = 1; seekable = 1; break;
  case HEY_IO_PIPE_READ: kind = "pipe_read"; readable = 1; pollable = 1; break;
  case HEY_IO_PIPE_WRITE: kind = "pipe_write"; writable = 1; pollable = 1; break;
  case HEY_IO_SOCKET: kind = "tcp"; readable = 1; writable = 1; pollable = 1; break;
  case HEY_IO_TLS: kind = "tls"; readable = 1; writable = 1; pollable = 1; break;
  case HEY_IO_LISTENER: kind = "listener"; pollable = 1; break;
  case HEY_IO_UDP: kind = "udp"; readable = 1; writable = 1; pollable = 1; break;
  case HEY_IO_CANCEL: kind = "cancel"; readable = 1; pollable = 1; break;
  case HEY_IO_PROCESS: kind = "process"; break;
  }
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "kind", hey_string(kind));
  hey_json_object_set_take(out, "readable", hey_bool(readable));
  hey_json_object_set_take(out, "writable", hey_bool(writable));
  hey_json_object_set_take(out, "seekable", hey_bool(seekable));
  hey_json_object_set_take(out, "closable", hey_bool(handle->io_kind != HEY_IO_PROCESS));
  hey_json_object_set_take(out, "pollable", hey_bool(pollable));
  hey_json_object_set_take(out, "deadline_aware", hey_bool(pollable));
  hey_json_object_set_take(out, "closed", hey_bool(handle->closed));
  hey_value_release(handle_value);
  return hey_result_ok_take(hey_json_value_take(out));
}

HEY_RT_INTERNAL ssize_t hey_io_read_once(HeyIoHandle *handle, unsigned char *buffer, size_t length) {
  hey_turn_flush_sends();
  /* fread waits for `length` bytes or end of file; on a pipe that blocks a line protocol until the writer closes. */
  if (handle->file && handle->file_regular) return (ssize_t)fread(buffer, 1, length, handle->file);
#if !defined(HEY_RUNTIME_NO_TLS_HANDLE)
  if (handle->io_kind == HEY_IO_TLS && handle->tls_state) return handle->tls_state->ops->read(handle->tls_state, buffer, length);
#endif
  if (handle->io_kind == HEY_IO_SOCKET && !handle->file && handle->fd >= 0) {
    long tmo = handle->timeout_ms > 0 ? handle->timeout_ms : -1;
    int ready = hey_wait_fd_readable(handle->fd, tmo);
    if (ready == 0) { errno = EAGAIN; return -1; }
    if (ready < 0) return -1;
  }
  ssize_t got;
  do { got = read(handle->fd, buffer, length); } while (got < 0 && errno == EINTR);
  return got;
}

/* File handles read through a read-ahead buffer (the shape of Go's bufio.Scanner, Rust's BufReader and glibc's
 * getdelim): one fread fills up to HEY_IO_READ_AHEAD bytes, delimiter scans use memchr over the buffer, and every
 * reader drains it before reading again. A FILE on a pipe or terminal fills with one short read(2), so a line
 * arrives as soon as it is written. Sockets read directly, because readiness polling cannot see buffered bytes. */
#define HEY_IO_READ_AHEAD 65536

HEY_RT_INTERNAL size_t hey_io_unread(const HeyIoHandle *handle) {
  return handle->rbuf ? handle->rbuf_end - handle->rbuf_start : 0;
}

/* Refill an empty read-ahead buffer: the byte count, 0 at end of file, -1 on a read error. */
static ssize_t hey_io_fill(HeyIoHandle *handle) {
  if (!handle->rbuf) handle->rbuf = (unsigned char *)hey_xmalloc(HEY_IO_READ_AHEAD);
  handle->rbuf_start = handle->rbuf_end = 0;
  ssize_t got = hey_io_read_once(handle, handle->rbuf, HEY_IO_READ_AHEAD);
  if (got == 0 && handle->file_regular && ferror(handle->file)) { clearerr(handle->file); return -1; }
  if (got > 0) handle->rbuf_end = (size_t)got;
  return got;
}

/* Up to `length` bytes for a reader: buffered bytes first; a large read of an empty buffer goes straight to the file. */
static ssize_t hey_io_take(HeyIoHandle *handle, unsigned char *buffer, size_t length) {
  if (!handle->file) return hey_io_read_once(handle, buffer, length);
  if (hey_io_unread(handle) == 0) {
    if (length >= HEY_IO_READ_AHEAD) return hey_io_read_once(handle, buffer, length);
    ssize_t got = hey_io_fill(handle);
    if (got <= 0) return got;
  }
  size_t count = hey_io_unread(handle) < length ? hey_io_unread(handle) : length;
  memcpy(buffer, handle->rbuf + handle->rbuf_start, count);
  handle->rbuf_start += count;
  return (ssize_t)count;
}

/* Drop read-ahead bytes before the file position is used for anything else (seek, tell, write). */
static void hey_io_discard_read_ahead(HeyIoHandle *handle) {
  size_t unread = hey_io_unread(handle);
  if (unread && handle->file) fseek(handle->file, -(long)unread, SEEK_CUR);
  handle->rbuf_start = handle->rbuf_end = 0;
}

static void hey_io_line_append(HeyBuffer *out, size_t limit, const unsigned char *bytes, size_t length) {
  if (out->prefix) {
    hey_buffer_append_slice(out, (const char *)bytes, length);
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
static int hey_io_read_delimited(HeyIoHandle *handle, unsigned char delimiter, size_t limit, int keep_delimiter, int string_output, HeyBuffer *out) {
  if (string_output) hey_buffer_init_sds(out);
  else {
    memset(out, 0, sizeof(*out));
    hey_io_line_append(out, limit, (const unsigned char *)"", 0);
  }
  while (out->length < limit) {
    if (!handle->file) {
      unsigned char ch = 0;
      ssize_t got = hey_io_read_once(handle, &ch, 1);
      if (got < 0) { (out->data)[out->length] = '\0'; return -1; }
      if (got == 0) { handle->eof = 1; break; }
      if (ch == delimiter && !keep_delimiter) { (out->data)[out->length] = '\0'; return 1; }
      hey_io_line_append(out, limit, &ch, 1);
      if (ch == delimiter) { (out->data)[out->length] = '\0'; return 1; }
      continue;
    }
    if (hey_io_unread(handle) == 0) {
      ssize_t got = hey_io_fill(handle);
      if (got < 0) { (out->data)[out->length] = '\0'; return -1; }
      if (got == 0) { handle->eof = 1; break; }
    }
    const unsigned char *start = handle->rbuf + handle->rbuf_start;
    size_t window = hey_io_unread(handle);
    if (window > limit - out->length) window = limit - out->length;
    const unsigned char *hit = (const unsigned char *)memchr(start, delimiter, window);
    if (hit) {
      size_t content = (size_t)(hit - start);
      hey_io_line_append(out, limit, start, content + (keep_delimiter ? 1 : 0));
      handle->rbuf_start += content + 1;
      (out->data)[out->length] = '\0';
      return 1;
    }
    hey_io_line_append(out, limit, start, window);
    handle->rbuf_start += window;
  }
  (out->data)[out->length] = '\0';
  return 0;
}

#if !defined(HEY_RUNTIME_NO_TLS_HANDLE)
HEY_RT_INTERNAL int hey_io_tls_pending(HeyIoHandle *handle) {
  if (!handle || handle->io_kind != HEY_IO_TLS || !handle->tls_state || !handle->tls_state->ops) return 0;
  int pending = 0;
  pthread_mutex_lock(&handle->mutex);
  if (!handle->closed) pending = handle->tls_state->ops->pending(handle->tls_state);
  pthread_mutex_unlock(&handle->mutex);
  return pending > 0;
}
#else
/* No handle can be HEY_IO_TLS here, so buffered-TLS readiness is constantly false. Keeping the
 * predicate (rather than editing its three call sites) keeps the reactor identical on every target. */
HEY_RT_INTERNAL int hey_io_tls_pending(HeyIoHandle *handle) { (void)handle; return 0; }
#endif

HEY_RT_INTERNAL ssize_t hey_io_write_once(HeyIoHandle *handle, const unsigned char *buffer, size_t length) {
  if (handle->file) {
    /* A write goes where the reader is, not where the read-ahead stopped. */
    if (handle->rbuf && handle->rbuf_end > handle->rbuf_start) fseek(handle->file, -(long)(handle->rbuf_end - handle->rbuf_start), SEEK_CUR);
    if (handle->rbuf) handle->rbuf_start = handle->rbuf_end = 0;
    return (ssize_t)fwrite(buffer, 1, length, handle->file);
  }
#if !defined(HEY_RUNTIME_NO_TLS_HANDLE)
  if (handle->io_kind == HEY_IO_TLS && handle->tls_state) return handle->tls_state->ops->write(handle->tls_state, buffer, length);
#endif
  ssize_t wrote;
  do { wrote = write(handle->fd, buffer, length); } while (wrote < 0 && errno == EINTR);
  return wrote;
}

static inline int hey_io_stream_is_open(const HeyIoHandle *handle) {
  if (!handle || handle->closed) return 0;
  if (handle->file || handle->fd >= 0) return 1;
#if !defined(HEY_RUNTIME_NO_TLS_HANDLE)
  if (handle->io_kind == HEY_IO_TLS && handle->tls_state) return 1;
#endif
  return 0;
}

static HeyValue hey_stream_read_common(HeyValue handle_value, HeyValue count_value, int exact) {
  HeyIoHandle *handle = hey_io_stream_handle(handle_value, exact ? "read_exact" : "read");
  long requested = count_value.kind == HEY_INT ? count_value.as.int_value : -1;
  if (!handle || requested < 0) {
    hey_value_release(handle_value); hey_value_release(count_value);
    return hey_io_error("invalid_read", "read expects a non-negative byte count");
  }
  pthread_mutex_lock(&handle->mutex);
  if (!hey_io_stream_is_open(handle)) {
    pthread_mutex_unlock(&handle->mutex);
    hey_value_release(handle_value); hey_value_release(count_value);
    return hey_io_error("stream_closed", "read on closed stream");
  }
  size_t req_size = (size_t)requested;
  size_t cap = req_size < HEY_IO_READ_AHEAD ? req_size : (size_t)HEY_IO_READ_AHEAD;
  HeyBytesBacking *backing = hey_bytes_backing_new_uninit(cap);
  size_t total = 0;
  int failed = 0;
  while (total < req_size) {
    if (total == cap) {
      size_t next_cap = cap <= req_size / 4 ? cap * 4 : req_size;
      backing->base = (unsigned char *)hey_xrealloc(backing->base, next_cap);
      cap = next_cap;
      backing->length = cap;
    }
    size_t want = req_size - total;
    if (want > cap - total) want = cap - total;
    ssize_t got = hey_io_take(handle, backing->base + total, want);
    if (got < 0) { failed = 1; break; }
    total += (size_t)got;
    if (got == 0) { handle->eof = 1; break; }
    if (!exact && (!handle->file || !handle->file_regular || (size_t)got < want)) break;
  }
  if (handle->file) {
    handle->eof = feof(handle->file) && hey_io_unread(handle) == 0 ? 1 : handle->eof;
    if (ferror(handle->file)) { failed = 1; clearerr(handle->file); }
  }
  int eof = handle->eof;
  pthread_mutex_unlock(&handle->mutex);
  hey_value_release(handle_value); hey_value_release(count_value);
  if (failed) {
    hey_bytes_backing_release(backing);
    return hey_io_error("stream_read_failed", "stream read failed");
  }
  if (total == 0 && backing->base) {
    free(backing->base);
    backing->base = NULL;
  } else if (total > 0 && total < cap / 2) {
    unsigned char *shrunk = (unsigned char *)realloc(backing->base, total);
    if (shrunk) backing->base = shrunk;
  }
  backing->length = total;
  HeyValue bytes = hey_bytes_from_backing(backing, 0, total, 0);
  if (exact && total != req_size) {
    HeyJsonObject *partial = hey_json_object_new();
    hey_json_object_set_take(partial, "data", bytes);
    hey_json_object_set_take(partial, "count", hey_int((long)total));
    hey_json_object_set_take(partial, "eof", hey_bool(1));
    return hey_result_error_with_value_take("unexpected_eof", "read_exact reached EOF", hey_json_value_take(partial));
  }
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "data", bytes);
  hey_json_object_set_take(out, "count", hey_int((long)total));
  hey_json_object_set_take(out, "eof", hey_bool(eof));
  return hey_result_ok_take(hey_json_value_take(out));
}

HeyValue hey_stream_read_builtin(HeyValue handle, HeyValue max_bytes) { return hey_stream_read_common(handle, max_bytes, 0); }
HeyValue hey_stream_read_exact_builtin(HeyValue handle, HeyValue count) { return hey_stream_read_common(handle, count, 1); }

HeyValue hey_stream_read_until_builtin(HeyValue handle_value, HeyValue delimiter_value, HeyValue limit_value) {
  HeyIoHandle *handle = hey_io_stream_handle(handle_value, "read_until");
  long delimiter = delimiter_value.kind == HEY_INT ? delimiter_value.as.int_value : -1;
  long limit = limit_value.kind == HEY_INT ? limit_value.as.int_value : -1;
  if (!handle || delimiter < 0 || delimiter > 255 || limit <= 0) {
    hey_value_release(handle_value); hey_value_release(delimiter_value); hey_value_release(limit_value);
    return hey_io_error("invalid_read_until", "read_until expects a byte delimiter and positive limit");
  }
  pthread_mutex_lock(&handle->mutex);
  if (!hey_io_stream_is_open(handle)) {
    pthread_mutex_unlock(&handle->mutex);
    hey_value_release(handle_value); hey_value_release(delimiter_value); hey_value_release(limit_value);
    return hey_io_error("stream_closed", "read_until on closed stream");
  }
  HeyBuffer buffer;
  int status = hey_io_read_delimited(handle, (unsigned char)delimiter, (size_t)limit, 1, 0, &buffer);
  size_t count = buffer.length;
  int found = status == 1;
  int failed = status < 0;
  int eof = handle->eof;
  int too_long = count == (size_t)limit && !found && !eof;
  pthread_mutex_unlock(&handle->mutex);
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "data", hey_bytes_from_parts((unsigned char *)buffer.data, count));
  hey_json_object_set_take(out, "count", hey_int((long)count));
  hey_json_object_set_take(out, "eof", hey_bool(eof));
  hey_json_object_set_take(out, "delimiter_found", hey_bool(found));
  free(buffer.data);
  hey_value_release(handle_value); hey_value_release(delimiter_value); hey_value_release(limit_value);
  if (failed) return hey_result_error_with_value_take("stream_read_failed", "read_until failed", hey_json_value_take(out));
  if (too_long) return hey_result_error_with_value_take("frame_too_large", "read_until exceeded its limit", hey_json_value_take(out));
  return hey_result_ok_take(hey_json_value_take(out));
}

static HeyValue hey_stream_read_line_borrowed(HeyValue handle_value, HeyValue limit_value) {
  static const char *const line_keys[3] = {"data", "eof", "count"};
  HeyIoHandle *handle = hey_io_stream_handle(handle_value, "read_line");
  long limit = limit_value.kind == HEY_INT ? limit_value.as.int_value : -1;
  if (!handle || limit <= 0) return hey_io_error("invalid_line_limit", "read_line expects a positive limit");
  int need_lock = __builtin_expect(atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) != 0, 0);
  if (need_lock) pthread_mutex_lock(&handle->mutex);
  if (!hey_io_stream_is_open(handle)) { if (need_lock) pthread_mutex_unlock(&handle->mutex); return hey_io_error("stream_closed", "read_line on closed stream"); }
  if (handle->file) {
    if (hey_io_unread(handle) == 0) {
      ssize_t got = hey_io_fill(handle);
      if (got <= 0) {
        if (got == 0) handle->eof = 1;
        int eof = handle->eof;
        if (need_lock) pthread_mutex_unlock(&handle->mutex);
        HeyJsonObject *out = hey_json_shaped_new_uninit(line_keys, 3);
        HeyValue *fields = hey_json_shaped_values(out);
        fields[0] = hey_string_from_str_owned(hey_str_empty());
        fields[1] = hey_bool(eof);
        fields[2] = hey_int(0);
        if (got < 0) return hey_result_error_with_value_take("stream_read_failed", "stream read failed", hey_json_value_take(out));
        return hey_result_ok_take(hey_json_value_take(out));
      }
    }
    const unsigned char *start = handle->rbuf + handle->rbuf_start;
    size_t window = hey_io_unread(handle);
    if (window > (size_t)limit) window = (size_t)limit;
    const unsigned char *hit = (const unsigned char *)memchr(start, '\n', window);
    if (hit) {
      size_t count = (size_t)(hit - start);
      hey_string_cap_require(count);
      HeyStr line_str;
      int eof;
      if (count <= HEY_STR_INLINE_MAX) {
        line_str = hey_str_empty();
        line_str.length = (uint32_t)count;
        if (count) memcpy(line_str.bytes, start, count);
        handle->rbuf_start += count + 1;
        eof = handle->eof;
        if (need_lock) pthread_mutex_unlock(&handle->mutex);
      } else {
        size_t align = sizeof(void *) * 2;
        size_t bytes = (sizeof(HeyStringBacking) + count + 1 + (align - 1)) & ~(align - 1);
        HeyStringBacking *backing = (HeyStringBacking *)hey_small_take(bytes);
        if (!backing) { fprintf(stderr, "hey: out of memory\n"); abort(); }
        char *dst = (char *)(backing + 1);
        memcpy(dst, start, count);
        dst[count] = '\0';
        handle->rbuf_start += count + 1;
        eof = handle->eof;
        if (need_lock) pthread_mutex_unlock(&handle->mutex);
        hey_alloc_note_strdup(count + 1);
        if (hey_alloc_stats_enabled) hey_alloc_shard_bump(hey_alloc_shard_local(), HEY_SHARD_STRING_BACKINGS_MADE, 1);
        atomic_init(&backing->refs, 1);
        backing->cap_origin = 0;
        backing->base = dst;
        backing->length = count;
        hey_string_backing_set(backing, bytes - sizeof(HeyStringBacking) - 1, HEY_STRING_ORIGIN_INLINE);
        line_str = hey_str_adopt_sds(dst);
      }
      HeyJsonObject *out = hey_json_shaped_new_uninit(line_keys, 3);
      HeyValue *fields = hey_json_shaped_values(out);
      fields[0] = hey_string_from_str_owned(line_str);
      fields[1] = hey_bool(eof);
      fields[2] = hey_int((long)count);
      return hey_result_ok_take(hey_json_value_take(out));
    }
  }
  if (!need_lock) pthread_mutex_lock(&handle->mutex);
  HeyBuffer buffer;
  int status = hey_io_read_delimited(handle, '\n', (size_t)limit, 0, 1, &buffer);
  size_t count = buffer.length;
  int saw_newline = status == 1;
  int failed = status < 0;
  int too_long = count == (size_t)limit && !saw_newline && !handle->eof;
  int eof = handle->eof;
  pthread_mutex_unlock(&handle->mutex);
  /* The heap-prefix producer becomes the canonical SDS directly. Short Strings copy
   * inline and release it; longer Strings take its single owned backing. */
  HeyJsonObject *out = hey_json_shaped_new(line_keys, 3);
  HeyValue *fields = hey_json_shaped_values(out);
  hey_string_cap_require(count);
  fields[0] = hey_string_from_str_owned(hey_str_adopt_sds(hey_buffer_finish_sds(&buffer)));
  fields[1] = hey_bool(eof);
  fields[2] = hey_int((long)count);
  if (failed) { HeyValue value = hey_json_value_take(out); return hey_result_error_with_value_take("stream_read_failed", "stream read failed", value); }
  if (too_long) return hey_result_error_with_value_take("line_too_long", "read_line exceeded its limit", hey_json_value_take(out));
  return hey_result_ok_take(hey_json_value_take(out));
}

HEY_RT_INTERNAL int hey_io_bytes_view(const HeyValue *value, const unsigned char **data, size_t *length, char **owned) {
  *owned = NULL;
  if (value->kind == HEY_BYTES) { *data = hey_bytes_value_data(value); *length = hey_bytes_value_length(value); return 1; }
  if (value->kind == HEY_STRING) { *data = (const unsigned char *)hey_string_value_data(value); *length = hey_string_length(value); return 1; }
  return 0;
}

/* A checked write to stdout() or stderr(): the bytes go through the same locked stream `says` and `warn` use, then
 * the stream is flushed, so a closed or full stream answers an error Result instead of a written count. */
static HeyValue hey_stream_write_standard(FILE *stream, HeyValue handle_value, HeyValue data_value, int all) {
  const unsigned char *data = NULL; size_t length = 0; char *owned = NULL;
  hey_value_release(handle_value);
  if (!hey_io_bytes_view(&data_value, &data, &length, &owned)) {
    hey_value_release(data_value); free(owned);
    return hey_io_error("invalid_write", "write expects bytes or text");
  }
  pthread_mutex_lock(&hey_stdout_mutex);
  size_t total = length > 0 ? fwrite(data, 1, length, stream) : 0;
  int failed = fflush(stream) != 0 || ferror(stream);
  if (failed) clearerr(stream);
  pthread_mutex_unlock(&hey_stdout_mutex);
  hey_value_release(data_value); free(owned);
  if (failed || (all && total != length)) return hey_io_error("stream_write_failed", "stream write failed");
  return hey_result_ok_take(hey_int((long)total));
}

static HeyValue hey_stream_write_common(HeyValue handle_value, HeyValue data_value, int all) {
  if (hey_value_is_string_literal(handle_value, "stdout")) return hey_stream_write_standard(stdout, handle_value, data_value, all);
  if (hey_value_is_string_literal(handle_value, "stderr")) return hey_stream_write_standard(stderr, handle_value, data_value, all);
  HeyIoHandle *handle = hey_io_stream_handle(handle_value, all ? "write_all" : "write");
  const unsigned char *data = NULL; size_t length = 0; char *owned = NULL;
  if (!handle || !hey_io_bytes_view(&data_value, &data, &length, &owned)) {
    hey_value_release(handle_value); hey_value_release(data_value); free(owned);
    return hey_io_error("invalid_write", "write expects bytes or text");
  }
  pthread_mutex_lock(&handle->mutex);
  if (!hey_io_stream_is_open(handle)) { pthread_mutex_unlock(&handle->mutex); hey_value_release(handle_value); hey_value_release(data_value); free(owned); return hey_io_error("stream_closed", "write on closed stream"); }
  size_t total = 0;
  int failed = 0;
  while (total < length) {
    ssize_t wrote = hey_io_write_once(handle, data + total, length - total);
    if (wrote < 0) { failed = 1; break; }
    total += (size_t)wrote;
    if (!all || wrote == 0) break;
  }
  if (handle->file && ferror(handle->file)) failed = 1;
  pthread_mutex_unlock(&handle->mutex);
  hey_value_release(handle_value); hey_value_release(data_value); free(owned);
  if (failed || (all && total != length)) return hey_io_error("stream_write_failed", "stream write failed");
  return hey_result_ok_take(hey_int((long)total));
}

HeyValue hey_stream_write_builtin(HeyValue handle, HeyValue value) { return hey_stream_write_common(handle, value, 0); }
HeyValue hey_stream_write_all_builtin(HeyValue handle, HeyValue value) { return hey_stream_write_common(handle, value, 1); }

HeyValue hey_stream_flush_builtin(HeyValue handle_value) {
  if (hey_value_is_string_literal(handle_value, "stdout")) {
    hey_value_release(handle_value);
    pthread_mutex_lock(&hey_stdout_mutex);
    int ok = fflush(stdout) == 0 && !ferror(stdout);
    if (!ok) clearerr(stdout);
    pthread_mutex_unlock(&hey_stdout_mutex);
    return ok ? hey_result_ok_take(hey_bool(1)) : hey_io_error("flush_failed", "stream flush failed");
  }
  if (hey_value_is_string_literal(handle_value, "stderr")) {
    hey_value_release(handle_value);
    pthread_mutex_lock(&hey_stdout_mutex);
    int ok = fflush(stderr) == 0 && !ferror(stderr);
    if (!ok) clearerr(stderr);
    pthread_mutex_unlock(&hey_stdout_mutex);
    return ok ? hey_result_ok_take(hey_bool(1)) : hey_io_error("flush_failed", "stream flush failed");
  }
  HeyIoHandle *handle = hey_io_stream_handle(handle_value, "flush");
  if (!handle) { hey_value_release(handle_value); return hey_io_error("invalid_handle", "flush expects a stream handle"); }
  pthread_mutex_lock(&handle->mutex);
  int ok = hey_io_stream_is_open(handle) && (handle->file ? fflush(handle->file) == 0 : 1);
  pthread_mutex_unlock(&handle->mutex);
  hey_value_release(handle_value);
  return ok ? hey_result_ok_take(hey_bool(1)) : hey_io_error("flush_failed", "stream flush failed");
}

HeyValue hey_stream_close_builtin(HeyValue handle_value) {
  HeyIoHandle *handle = handle_value.kind == HEY_IO_HANDLE ? handle_value.as.io_handle_value : NULL;
  if (!handle || handle->io_kind == HEY_IO_PROCESS) { hey_value_release(handle_value); return hey_io_error("invalid_handle", "close expects a live I/O handle"); }
  pthread_mutex_lock(&handle->mutex);
  int ok = 1;
  if (!handle->closed) {
    if (handle->tls_state) { /* client/server TLS connections and TLS listeners all carry ctx/ssl here */
      hey_tls_state_release(handle->tls_state);
      handle->tls_state = NULL;
    }
    if (handle->file) { ok = fclose(handle->file) == 0; handle->file = NULL; handle->fd = -1; }
    else if (handle->fd >= 0) {
      if (hey_rt_actor_ops && hey_rt_actor_ops->netpoller_cancel_fd) {
        hey_rt_actor_ops->netpoller_cancel_fd(handle->fd);
      }
      ok = close(handle->fd) == 0;
      handle->fd = -1;
    }
    free(handle->rbuf);
    handle->rbuf = NULL;
    handle->rbuf_start = handle->rbuf_end = 0;
    if (handle->io_kind == HEY_IO_CANCEL && handle->pid >= 0) { if (close((int)handle->pid) != 0) ok = 0; handle->pid = -1; }
    if (handle->io_kind == HEY_IO_MAPPING && handle->mapping_backing) {
      hey_bytes_backing_release(handle->mapping_backing);
      handle->mapping_backing = NULL;
      handle->mapping_length = 0;
    }
    handle->closed = 1;
  }
  pthread_mutex_unlock(&handle->mutex);
  hey_value_release(handle_value);
  return ok ? hey_result_ok_take(hey_bool(1)) : hey_io_error("close_failed", "I/O handle close failed");
}

HeyValue hey_stream_eof_builtin(HeyValue handle_value) {
  HeyIoHandle *handle = hey_io_stream_handle(handle_value, "eof?");
  int eof = handle ? handle->eof : 0;
  hey_value_release(handle_value);
  return hey_bool(eof);
}

HeyValue hey_stream_closed_builtin(HeyValue handle_value) {
  HeyIoHandle *handle = handle_value.kind == HEY_IO_HANDLE ? handle_value.as.io_handle_value : NULL;
  if (!handle) hey_runtime_error("closed? expects an I/O handle");
  int closed = handle ? handle->closed : 1;
  hey_value_release(handle_value);
  return hey_bool(closed);
}

/* Io.terminal?(stream): whether stdin(), stdout() or stderr() is attached to an interactive terminal. The operating
 * system is the only source of this fact: POSIX answers through isatty, Win32 through the console mode of the standard
 * handle, and a profile with no console (browser) answers false. */
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
static int hey_stdin_termios_saved = 0;
static struct termios hey_stdin_termios_original;
#endif

HeyValue hey_io_terminal_builtin(HeyValue stream_value) {
#if !defined(_WIN32) && !defined(__EMSCRIPTEN__)
  if (hey_value_is_string_literal(stream_value, "stdin_raw")) {
    hey_value_release(stream_value);
    if (!hey_stdin_termios_saved) {
      if (tcgetattr(STDIN_FILENO, &hey_stdin_termios_original) != 0) return hey_bool(0);
      hey_stdin_termios_saved = 1;
    }
    struct termios raw = hey_stdin_termios_original;
    raw.c_lflag &= (tcflag_t)~(ICANON | ECHO);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    return hey_bool(tcsetattr(STDIN_FILENO, TCSANOW, &raw) == 0);
  }
  if (hey_value_is_string_literal(stream_value, "stdin_cooked")) {
    hey_value_release(stream_value);
    if (!hey_stdin_termios_saved) return hey_bool(0);
    return hey_bool(tcsetattr(STDIN_FILENO, TCSANOW, &hey_stdin_termios_original) == 0);
  }
#endif
  int stream = hey_value_is_string_literal(stream_value, "stdin") ? 0 : hey_value_is_string_literal(stream_value, "stdout") ? 1 : hey_value_is_string_literal(stream_value, "stderr") ? 2 : -1;
  hey_value_release(stream_value);
  if (stream < 0) {
    hey_runtime_error("Io.terminal? expects stdin(), stdout() or stderr()");
    return hey_bool(0);
  }
  if (hey_browser_capability_profile_enabled()) return hey_bool(0);
#if defined(_WIN32)
  return hey_bool(hey_win_standard_stream_is_console(stream));
#else
  return hey_bool(isatty(stream) == 1);
#endif
}

HeyValue hey_stream_set_timeout_builtin(HeyValue handle_value, HeyValue timeout_value) {
  HeyIoHandle *handle = hey_io_stream_handle(handle_value, "set_timeout");
  long timeout = timeout_value.kind == HEY_INT ? timeout_value.as.int_value : -1;
  if (!handle || timeout < 0) { hey_value_release(handle_value); hey_value_release(timeout_value); return hey_io_error("invalid_timeout", "set_timeout expects non-negative milliseconds"); }
  handle->timeout_ms = timeout;
  hey_value_release(handle_value); hey_value_release(timeout_value);
  return hey_result_ok_take(hey_int(timeout));
}

HeyValue hey_file_seek_builtin(HeyValue handle_value, HeyValue offset_value, HeyValue origin_value) {
  if (!hey_cstr_value_require(origin_value, "file_seek origin_value")) {
    hey_value_release(handle_value); hey_value_release(offset_value); hey_value_release(origin_value);
    return hey_nil();
  }

  HeyIoHandle *handle = hey_io_file_handle(handle_value, "seek");
  long offset = offset_value.kind == HEY_INT ? offset_value.as.int_value : 0;
  int whence = SEEK_SET;
  if (!handle || !hey_io_origin_value(origin_value, &whence)) { hey_value_release(handle_value); hey_value_release(offset_value); hey_value_release(origin_value); return hey_io_error("invalid_seek", "seek expects start/current/end origin"); }
  pthread_mutex_lock(&handle->mutex);
  if (!handle->closed && handle->file) hey_io_discard_read_ahead(handle);
  int ok = !handle->closed && handle->file && fseek(handle->file, offset, whence) == 0;
  if (ok) handle->eof = 0;
  pthread_mutex_unlock(&handle->mutex);
  hey_value_release(handle_value); hey_value_release(offset_value); hey_value_release(origin_value);
  return ok ? hey_result_ok_take(hey_bool(1)) : hey_io_error("seek_failed", "file seek failed");
}

HeyValue hey_file_tell_builtin(HeyValue handle_value) {
  HeyIoHandle *handle = hey_io_file_handle(handle_value, "tell");
  long position = -1;
  if (handle) { pthread_mutex_lock(&handle->mutex); if (!handle->closed && handle->file) position = ftell(handle->file) - (long)hey_io_unread(handle); pthread_mutex_unlock(&handle->mutex); }
  hey_value_release(handle_value);
  return position >= 0 ? hey_result_ok_take(hey_int(position)) : hey_io_error("tell_failed", "file tell failed");
}

HeyValue hey_file_read_at_builtin(HeyValue handle_value, HeyValue offset_value, HeyValue count_value) {
  HeyIoHandle *handle = hey_io_file_handle(handle_value, "read_at");
  long offset = offset_value.kind == HEY_INT ? offset_value.as.int_value : -1;
  long count = count_value.kind == HEY_INT ? count_value.as.int_value : -1;
  if (!handle || offset < 0 || count < 0 || handle->closed || handle->fd < 0) { hey_value_release(handle_value); hey_value_release(offset_value); hey_value_release(count_value); return hey_io_error("invalid_read_at", "read_at expects open file and non-negative offset/count"); }
  size_t requested = (size_t)count;
  size_t cap = requested < HEY_IO_READ_AHEAD ? requested : (size_t)HEY_IO_READ_AHEAD;
  HeyBytesBacking *backing = hey_bytes_backing_new_uninit(cap);
  size_t total = 0;
  while (total < requested) {
    if (total == cap) {
      size_t next_cap = cap <= requested / 4 ? cap * 4 : requested;
      backing->base = (unsigned char *)hey_xrealloc(backing->base, next_cap);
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
  HeyValue data = hey_bytes_from_backing(backing, 0, total, 0);
  hey_value_release(handle_value); hey_value_release(offset_value); hey_value_release(count_value);
  HeyJsonObject *out = hey_json_object_new(); hey_json_object_set_take(out, "data", data); hey_json_object_set_take(out, "count", hey_int((long)total)); hey_json_object_set_take(out, "eof", hey_bool(total < requested));
  return hey_result_ok_take(hey_json_value_take(out));
}

HeyValue hey_file_write_at_builtin(HeyValue handle_value, HeyValue offset_value, HeyValue data_value) {
  HeyIoHandle *handle = hey_io_file_handle(handle_value, "write_at");
  long offset = offset_value.kind == HEY_INT ? offset_value.as.int_value : -1;
  const unsigned char *data = NULL; size_t length = 0; char *owned = NULL;
  if (!handle || offset < 0 || handle->closed || handle->fd < 0 || !hey_io_bytes_view(&data_value, &data, &length, &owned)) { hey_value_release(handle_value); hey_value_release(offset_value); hey_value_release(data_value); free(owned); return hey_io_error("invalid_write_at", "write_at expects open file, offset, and bytes/text"); }
  size_t total = 0; while (total < length) { ssize_t n = pwrite(handle->fd, data + total, length - total, (off_t)(offset + (long)total)); if (n > 0) total += (size_t)n; else if (n < 0 && errno == EINTR) continue; else break; }
  hey_value_release(handle_value); hey_value_release(offset_value); hey_value_release(data_value); free(owned);
  return total == length ? hey_result_ok_take(hey_int((long)total)) : hey_io_error("write_at_failed", "positioned file write failed");
}

HeyValue hey_file_truncate_builtin(HeyValue handle_value, HeyValue size_value) {
  HeyIoHandle *handle = hey_io_file_handle(handle_value, "truncate"); long size = size_value.kind == HEY_INT ? size_value.as.int_value : -1;
  int ok = handle && !handle->closed && handle->fd >= 0 && size >= 0 && ftruncate(handle->fd, (off_t)size) == 0;
  hey_value_release(handle_value); hey_value_release(size_value);
  return ok ? hey_result_ok_take(hey_bool(1)) : hey_io_error("truncate_failed", "file truncate failed");
}

HeyValue hey_file_sync_builtin(HeyValue handle_value) {
  HeyIoHandle *handle = hey_io_file_handle(handle_value, "sync"); int ok = 0;
  if (handle && !handle->closed && handle->fd >= 0) { pthread_mutex_lock(&handle->mutex); ok = (!handle->file || fflush(handle->file) == 0) && fsync(handle->fd) == 0; pthread_mutex_unlock(&handle->mutex); }
  hey_value_release(handle_value);
  return ok ? hey_result_ok_take(hey_bool(1)) : hey_io_error("sync_failed", "file sync failed");
}

/* File-staging primitives: durable publication without Python or shell. */

static int hpkg_fsync_parent(const char *path){char *copy=hey_strdup(path);char *slash=strrchr(copy,'/');const char *dir=".";if(slash){if(slash==copy)slash[1]=0;else *slash=0;dir=copy;}int fd=open(dir,O_RDONLY);int ok=fd>=0&&fsync(fd)==0;if(fd>=0)close(fd);free(copy);return ok;}
static int hpkg_atomic_range(const char *path,const char *text,size_t len,char *error,size_t error_len){
  if(!hey_mkdir_p_for_file(path)){snprintf(error,error_len,"atomic_parent_failed");return 0;}char *copy=hey_strdup(path),*slash=strrchr(copy,'/');const char *dir=".";const char *base=copy;if(slash){*slash=0;dir=*copy?copy:"/";base=slash+1;}size_t n=strlen(dir)+strlen(base)+32;char *tmpl=(char*)hey_xmalloc(n);snprintf(tmpl,n,"%s/.%s.XXXXXX",dir,base);int fd=mkstemp(tmpl);if(fd<0){snprintf(error,error_len,"atomic_temp_failed");free(copy);free(tmpl);return 0;}size_t off=0;int ok=1;while(off<len){ssize_t w=write(fd,text+off,len-off);if(w<0&&errno==EINTR)continue;if(w<=0){ok=0;break;}off+=(size_t)w;}if(ok)ok=fsync(fd)==0;if(close(fd)!=0)ok=0;if(ok)ok=rename(tmpl,path)==0;if(ok)ok=hpkg_fsync_parent(path);if(!ok){snprintf(error,error_len,"atomic_publish_failed: %s",path);unlink(tmpl);}free(copy);free(tmpl);return ok;
}

HeyValue hey_path_ensure_dir_builtin(HeyValue path_value) {
  /* The consumed input is owned before the first managed guard. The result
   * keeps its own credit until it transfers to the caller on normal return. */
  HeyValue result = hey_nil();
  void *owned_slots[] = {&path_value, &result};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  HeyCstrLease path_lease;
  int path_open = 0;
  if (!hey_cstr_value_require(path_value, "path_ensure_dir path_value")) goto done;

  hey_browser_capability_require("filesystem access");
  if (path_value.kind != HEY_STRING) {
    result = hey_result_error_cstr("files_invalid_path", "Files.ensure_dir expects a path string");
    goto done;
  }
  /* The existing consuming String lease owns terminated storage across both
   * filesystem work and fallible result materialization; no raw buffer gap. */
  const char *path = hey_cstr_lease_take(&path_lease, &path_value, "path_ensure_dir path_value");
  if (!path) goto done;
  path_open = 1;
  int ok = hey_mkdir_p_cstr(path);
  result = ok ? hey_result_ok_take(hey_string(path)) : hey_result_error_cstr("files_mkdir_failed", path);

done:
  if (path_open) hey_cstr_lease_close(&path_lease);
  hey_value_release(path_value); path_value = hey_nil();
  hey_frame_cleanup_pop(&owned_frame);
  return result;
}

HeyValue hey_path_temp_dir_builtin(HeyValue parent_value, HeyValue prefix_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&parent_value, &prefix_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!hey_cstr_value_require(parent_value, "path_temp_dir parent_value") || !hey_cstr_value_require(prefix_value, "path_temp_dir prefix_value")) {
    hey_value_release(parent_value); parent_value = hey_nil(); hey_value_release(prefix_value); prefix_value = hey_nil();
    { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }

  hey_browser_capability_require("filesystem access");
  if (parent_value.kind != HEY_STRING || prefix_value.kind != HEY_STRING) {
    hey_value_release(parent_value); parent_value = hey_nil(); hey_value_release(prefix_value); prefix_value = hey_nil();
    { HeyValue returned = hey_result_error_cstr("files_invalid_temp_dir", "Files.temp_dir expects parent and prefix strings"); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  HeyCstrLease parent_lease, prefix_lease;
  const char *parent = hey_cstr_lease_open(&parent_lease, &parent_value, "temporary directory parent");
  if (!parent) { hey_value_release(parent_value); parent_value = hey_nil(); hey_value_release(prefix_value); prefix_value = hey_nil(); { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; } }
  const char *prefix = hey_cstr_lease_open(&prefix_lease, &prefix_value, "temporary directory prefix");
  if (!prefix) { hey_cstr_lease_close(&parent_lease); hey_value_release(parent_value); parent_value = hey_nil(); hey_value_release(prefix_value); prefix_value = hey_nil(); { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; } }
  if (!*prefix || strchr(prefix, '/') || strchr(prefix, '\\')) {
    hey_cstr_lease_close(&prefix_lease); hey_cstr_lease_close(&parent_lease); hey_value_release(parent_value); parent_value = hey_nil(); hey_value_release(prefix_value); prefix_value = hey_nil();
    { HeyValue returned = hey_result_error_cstr("files_invalid_temp_prefix", "temporary directory prefix must be a simple name"); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  if (!hey_mkdir_p_cstr(parent)) {
    hey_cstr_lease_close(&prefix_lease); hey_cstr_lease_close(&parent_lease); hey_value_release(parent_value); parent_value = hey_nil(); hey_value_release(prefix_value); prefix_value = hey_nil();
    { HeyValue returned = hey_result_error_cstr("files_mkdir_failed", "could not create temporary directory parent"); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }
  size_t n = strlen(parent) + strlen(prefix) + 16;
  char *tmpl = (char *)hey_xmalloc(n);
  snprintf(tmpl, n, "%s/.%s.XXXXXX", parent, prefix);
  char *created = mkdtemp(tmpl);
  HeyValue result = created ? hey_result_ok_take(hey_string(created)) : hey_result_error_cstr("files_temp_dir_failed", strerror(errno));
  free(tmpl);
  hey_cstr_lease_close(&prefix_lease); hey_cstr_lease_close(&parent_lease); hey_value_release(parent_value); parent_value = hey_nil(); hey_value_release(prefix_value); prefix_value = hey_nil();
  { HeyValue returned = result; hey_frame_cleanup_pop(&owned_frame); return returned; }
}

HeyValue hey_path_move_builtin(HeyValue source_value, HeyValue dest_value) {
  if (!hey_cstr_value_require(source_value, "path_move source_value") || !hey_cstr_value_require(dest_value, "path_move dest_value")) {
    hey_value_release(source_value); hey_value_release(dest_value);
    return hey_nil();
  }

  hey_browser_capability_require("filesystem access");
  if (source_value.kind != HEY_STRING || dest_value.kind != HEY_STRING) {
    hey_value_release(source_value); hey_value_release(dest_value);
    return hey_result_error_cstr("files_invalid_move", "Files.move expects source and destination strings");
  }
  char *source = hey_value_to_owned_cstr(source_value), *dest = hey_value_to_owned_cstr(dest_value);
  hey_value_release(source_value); hey_value_release(dest_value);
  int ok = hey_mkdir_p_for_file(dest) && rename(source, dest) == 0;
  if (ok) ok = hpkg_fsync_parent(dest);
  HeyValue result = ok ? hey_result_ok_take(hey_string(dest)) : hey_result_error_cstr("files_move_failed", strerror(errno));
  free(source); free(dest); return result;
}

HeyValue hey_path_make_executable_builtin(HeyValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until retired. */
  void *owned_slots[] = {&path_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!hey_cstr_value_require(path_value, "path_make_executable path_value")) {
    hey_owned_values_close(&owned_frame);
    return hey_nil();
  }
  hey_browser_capability_require("filesystem access");
  if (path_value.kind != HEY_STRING) {
    hey_owned_values_close(&owned_frame);
    return hey_result_error_cstr("files_invalid_mode", "Files.make_executable expects a path string");
  }
  char *path = hey_value_to_owned_cstr(path_value); struct stat st;
  hey_owned_values_close(&owned_frame);
  int ok = lstat(path, &st) == 0 && S_ISREG(st.st_mode) && !S_ISLNK(st.st_mode) && chmod(path, (st.st_mode & 0777) | 0111) == 0;
  HeyValue result = ok ? hey_result_ok_take(hey_string(path)) : hey_result_error_cstr("files_chmod_failed", path);
  free(path); return result;
}

HeyValue hey_path_mkdir_mode_builtin(HeyValue path_value, HeyValue mode_value) {
  void *owned_slots[] = {&path_value, &mode_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!hey_cstr_value_require(path_value, "path_mkdir_mode path_value")) {
    hey_owned_values_close(&owned_frame);
    return hey_nil();
  }
  hey_browser_capability_require("filesystem access");
  if (path_value.kind != HEY_STRING || hey_string_length(&path_value) == 0) {
    hey_owned_values_close(&owned_frame);
    return hey_result_error_cstr("files_mkdir_failed", "Files.mkdir_mode expects a non-empty path string");
  }
  if (mode_value.kind != HEY_INT || mode_value.as.int_value < 0 || mode_value.as.int_value > 07777) {
    hey_owned_values_close(&owned_frame);
    return hey_result_error_cstr("files_invalid_mode", "Files.mkdir_mode expects a permission mode in 0..07777");
  }
  char *path = hey_value_to_owned_cstr(path_value);
  long mode = mode_value.as.int_value;
  hey_owned_values_close(&owned_frame);
  errno = 0;
#if defined(_WIN32)
  int ok = 0;
  int units = hey_win_utf8_to_utf16(path, NULL, 0);
  if (units > 0) {
    HeyWinUtf16 *wpath = (HeyWinUtf16 *)hey_xmalloc((size_t)units * sizeof(HeyWinUtf16));
    if (hey_win_utf8_to_utf16(path, wpath, units) == units) {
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
  HeyValue result = ok ? hey_result_ok_take(hey_string(path)) : hey_result_error_cstr("files_mkdir_failed", saved_errno ? strerror(saved_errno) : path);
  free(path);
  return result;
}

HeyValue hey_path_chmod_builtin(HeyValue path_value, HeyValue mode_value) {
  void *owned_slots[] = {&path_value, &mode_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!hey_cstr_value_require(path_value, "path_chmod path_value")) {
    hey_owned_values_close(&owned_frame);
    return hey_nil();
  }
  hey_browser_capability_require("filesystem access");
  if (path_value.kind != HEY_STRING || hey_string_length(&path_value) == 0) {
    hey_owned_values_close(&owned_frame);
    return hey_result_error_cstr("files_chmod_failed", "Files.chmod expects a non-empty path string");
  }
  if (mode_value.kind != HEY_INT || mode_value.as.int_value < 0 || mode_value.as.int_value > 07777) {
    hey_owned_values_close(&owned_frame);
    return hey_result_error_cstr("files_invalid_mode", "Files.chmod expects a permission mode in 0..07777");
  }
  char *path = hey_value_to_owned_cstr(path_value);
  long mode = mode_value.as.int_value;
  hey_owned_values_close(&owned_frame);
  errno = 0;
#if defined(_WIN32)
  int ok = 0;
  int units = hey_win_utf8_to_utf16(path, NULL, 0);
  if (units > 0) {
    HeyWinUtf16 *wpath = (HeyWinUtf16 *)hey_xmalloc((size_t)units * sizeof(HeyWinUtf16));
    if (hey_win_utf8_to_utf16(path, wpath, units) == units) {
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
  HeyValue result = ok ? hey_result_ok_take(hey_string(path)) : hey_result_error_cstr("files_chmod_failed", saved_errno ? strerror(saved_errno) : path);
  free(path);
  return result;
}

HeyValue hey_path_symlink_builtin(HeyValue target_value, HeyValue path_value) {
  void *owned_slots[] = {&target_value, &path_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  if (!hey_cstr_value_require(target_value, "path_symlink target_value") || !hey_cstr_value_require(path_value, "path_symlink path_value")) {
    hey_owned_values_close(&owned_frame);
    return hey_nil();
  }
  hey_browser_capability_require("filesystem access");
  if (target_value.kind != HEY_STRING || hey_string_length(&target_value) == 0 || path_value.kind != HEY_STRING || hey_string_length(&path_value) == 0) {
    hey_owned_values_close(&owned_frame);
    return hey_result_error_cstr("files_symlink_failed", "Files.symlink expects non-empty target and path strings");
  }
  char *target = hey_value_to_owned_cstr(target_value);
  char *path = hey_value_to_owned_cstr(path_value);
  hey_owned_values_close(&owned_frame);
  errno = 0;
#if defined(_WIN32)
  int ok = 0;
#else
  (void)unlink(path);
  int ok = symlink(target, path) == 0;
#endif
  int saved_errno = errno;
  HeyValue result = ok ? hey_result_ok_take(hey_string(path)) : hey_result_error_cstr("files_symlink_failed", saved_errno ? strerror(saved_errno) : path);
  free(target);
  free(path);
  return result;
}

#if defined(_WIN32)
__declspec(dllimport) HeyWinDword HEY_WIN_CALL GetFileAttributesW(const HeyWinUtf16 *lpFileName);
__declspec(dllimport) HeyWinDword HEY_WIN_CALL GetLastError(void);
__declspec(dllimport) int HEY_WIN_CALL WideCharToMultiByte(HeyWinDword code_page, HeyWinDword flags, const HeyWinUtf16 *source, int source_units, char *destination, int destination_bytes, const char *default_char, int *used_default);
#endif

HeyValue hey_path_unlink_builtin(HeyValue path_value) {
  void *owned_slots[] = {&path_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!hey_cstr_value_require(path_value, "path_unlink path_value")) {
    hey_owned_values_close(&owned_frame);
    return hey_nil();
  }
  hey_browser_capability_require("filesystem access");
  if (path_value.kind != HEY_STRING || hey_string_length(&path_value) == 0) {
    hey_owned_values_close(&owned_frame);
    return hey_result_error_cstr("files_unlink_failed", "Files.unlink expects a non-empty path string");
  }
  char *path = hey_value_to_owned_cstr(path_value);
  hey_owned_values_close(&owned_frame);
  errno = 0;
  int ok = 1;
#if defined(_WIN32)
  int units = hey_win_utf8_to_utf16(path, NULL, 0);
  if (units <= 0) {
    ok = 0;
  } else {
    HeyWinUtf16 *wpath = (HeyWinUtf16 *)hey_xmalloc((size_t)units * sizeof(HeyWinUtf16));
    if (hey_win_utf8_to_utf16(path, wpath, units) == units) {
      HeyWinDword attrs = GetFileAttributesW(wpath);
      if (attrs == (HeyWinDword)0xffffffffUL) {
        HeyWinDword werr = GetLastError();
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
  HeyValue result = ok ? hey_result_ok_take(hey_string(path)) : hey_result_error_cstr("files_unlink_failed", saved_errno ? strerror(saved_errno) : path);
  free(path);
  return result;
}

HeyValue hey_path_realpath_builtin(HeyValue path_value) {
  void *owned_slots[] = {&path_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!hey_cstr_value_require(path_value, "path_realpath path_value")) {
    hey_owned_values_close(&owned_frame);
    return hey_nil();
  }
  hey_browser_capability_require("filesystem access");
  if (path_value.kind != HEY_STRING || hey_string_length(&path_value) == 0) {
    hey_owned_values_close(&owned_frame);
    return hey_result_error_cstr("files_realpath_failed", "Files.realpath expects a non-empty path string");
  }
  char *cpath = hey_value_to_owned_cstr(path_value);
  hey_owned_values_close(&owned_frame);
#if defined(_WIN32)
  errno = 0;
  char *resolved = NULL;
  int units = hey_win_utf8_to_utf16(cpath, NULL, 0);
  if (units > 0) {
    HeyWinUtf16 *wpath = (HeyWinUtf16 *)hey_xmalloc((size_t)units * sizeof(HeyWinUtf16));
    if (hey_win_utf8_to_utf16(cpath, wpath, units) == units) {
      wchar_t *wfull = _wfullpath(NULL, (const wchar_t *)wpath, 0);
      if (wfull) {
        HeyWinDword attrs = GetFileAttributesW((const HeyWinUtf16 *)wfull);
        if (attrs != (HeyWinDword)0xffffffffUL) {
          int u8_len = WideCharToMultiByte(65001UL, 0, (const HeyWinUtf16 *)wfull, -1, NULL, 0, NULL, NULL);
          if (u8_len > 0) {
            resolved = (char *)hey_xmalloc((size_t)u8_len);
            if (WideCharToMultiByte(65001UL, 0, (const HeyWinUtf16 *)wfull, -1, resolved, u8_len, NULL, NULL) <= 0) {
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
    return hey_result_error_cstr(saved == ENOENT ? "file_missing" : "files_realpath_failed",
                                 saved ? strerror(saved) : "realpath failed");
  }
  HeyValue result = hey_result_ok_take(hey_string(resolved));
  free(resolved);
  return result;
#else
  errno = 0;
  char *resolved = realpath(cpath, NULL);
  int saved = errno;
  free(cpath);
  if (!resolved) {
    return hey_result_error_cstr(saved == ENOENT ? "file_missing" : "files_realpath_failed",
                                 saved ? strerror(saved) : "realpath failed");
  }
  HeyValue result = hey_result_ok_take(hey_string(resolved));
  free(resolved);
  return result;
#endif
}

HeyValue hey_path_write_atomic_builtin(HeyValue path_value, HeyValue text_value) {
  if (!hey_cstr_value_require(path_value, "path_write_atomic path_value")) {
    hey_value_release(path_value); hey_value_release(text_value);
    return hey_nil();
  }

  hey_browser_capability_require("filesystem access");
  if (path_value.kind != HEY_STRING || (text_value.kind != HEY_STRING && text_value.kind != HEY_BYTES)) {
    hey_value_release(path_value); hey_value_release(text_value);
    return hey_result_error_cstr("files_invalid_atomic_write", "Files.write_atomic expects path and text or bytes");
  }
  char *path = hey_value_to_owned_cstr(path_value);
  HeyValue text = text_value;
  hey_value_release(path_value);
  char error[512] = {0};
  const char *raw_data = text.kind == HEY_BYTES ? (const char *)hey_bytes_value_data(&text) : hey_string_value_data(&text);
  size_t raw_len = text.kind == HEY_BYTES ? hey_bytes_value_length(&text) : hey_string_length(&text);
  int ok = hpkg_atomic_range(path, raw_data ? raw_data : "", raw_len, error, sizeof(error));
  HeyValue result = ok ? hey_result_ok_take(hey_string(path)) : hey_result_error_cstr("files_atomic_write_failed", error[0] ? error : path);
  free(path); hey_value_release(text);
  return result;
}

HEY_RT_INTERNAL HeyIoHandle *hey_io_kind_handle(HeyValue value, HeyIoKind kind, const char *operation) {
  if (value.kind != HEY_IO_HANDLE || !value.as.io_handle_value || value.as.io_handle_value->io_kind != kind) {
    char message[192];
    snprintf(message, sizeof(message), "%s expects the required live I/O handle", operation);
    hey_runtime_error(message);
    return NULL;
  }
  if (value.as.io_handle_value->poisoned) {
    char message[192];
    snprintf(message, sizeof(message), "%s on an io-handle whose ownership was moved to another actor via Io.into_actor; this reference is poisoned", operation);
    hey_runtime_error(message);
    return NULL;
  }
  return value.as.io_handle_value;
}

HEY_RT_INTERNAL int hey_socket_address(const char *host, long port, int socktype, int passive, struct sockaddr_storage *storage, socklen_t *length) {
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


void hey_llvm_says_bool(long value) {
  pthread_mutex_lock(&hey_stdout_mutex); printf("%s\n", value ? "true" : "false"); fflush(stdout); pthread_mutex_unlock(&hey_stdout_mutex);
}

/* say/print over an UNBOXED f64: route through hey_says(hey_float(v)) so the rendering is the
   shortest-round-trip float format IDENTICAL to a boxed float's -- never printf %g, which prints
   "1" for 1.0 and would diverge from the interpreter oracle. `raw` omits the trailing newline. */
void hey_llvm_says_f64(double value) {
  hey_says(hey_float(value));
}

void hey_llvm_print_f64(double value) {
  hey_print(hey_float(value));
}

/* Declared statement effect ABIs borrow every tagged operand. hey_write_mode
 * owns content rendering, target validation and default-mode semantics. */
void hey_llvm_write_value(HeyValue *value) {
  hey_write_mode(hey_nil(), value ? *value : hey_nil(), hey_nil());
}
void hey_llvm_write_target_value(HeyValue *target, HeyValue *value) {
  hey_write_mode(target ? *target : hey_nil(), value ? *value : hey_nil(), hey_nil());
}
void hey_llvm_write_mode_value(HeyValue *target, HeyValue *value, HeyValue *mode) {
  hey_write_mode(target ? *target : hey_nil(), value ? *value : hey_nil(), mode ? *mode : hey_nil());
}

/* Statement operands are borrowed for the operation, just as hey_log requires.
 * Preserve arbitrary values, file() targets and length-bearing String data. */
void hey_llvm_log_value(HeyValue *path, HeyValue *value) {
  hey_log(path ? *path : hey_nil(), value ? *value : hey_nil());
}


/* Worker box cells are cache-line isolated: neighboring workers must not invalidate each other's
   free-list/slot writes (see docs/actor-throughput-receipt.md). That isolation is a worker-only
   policy, NOT the allocation ABI of every application. On the main thread and ordinary non-worker
   threads there is no competing worker updating an adjacent cell, and reserving HEY_RUNQ_LINE
   bytes for each 32-byte HeyValue amplified a self-host compiler's millions of live boxes to
   twice the 598a peak footprint. Both kinds are individually freeable by the same free() path;
   neither collection ownership nor box_refs semantics depends on the allocation's alignment. */
/* hey_box_cell_alloc, hey_llvm_box_value, hey_runtime_box_value live in hey_rt_alloc.c (rt_core);
 * hey_llvm_argv_value lives in hey_rt_containers.c (rt_containers). */

/* LLVM docs/introspection metadata shims mirroring the API catalog in stdlib/Docs.hey. */
typedef struct { const char *symbol; const char *json; } HeyDocsCatalogEntry;

/* The standard streams on the compiled route: each is its own value (the text stdin, stdout or stderr), boxed. */
HeyValue *hey_llvm_stdin_value(void) { return hey_llvm_box_value(hey_stdin_value()); }
HeyValue *hey_llvm_stdout_value(void) { return hey_llvm_box_value(hey_stdout_value()); }
HeyValue *hey_llvm_stderr_value(void) { return hey_llvm_box_value(hey_stderr_value()); }

HeyValue *hey_llvm_read_range_value(const char *path, long offset, long count) {
  if (!path) return hey_llvm_box_value(hey_nil());

  return hey_llvm_box_value(hey_read_range_builtin(hey_sds_value(path), hey_int(offset), hey_int(count)));
}

HeyValue *hey_llvm_read_bytes_at_value(const char *path, long offset, long count) {
  if (!path) return hey_llvm_box_value(hey_nil());

  return hey_llvm_box_value(hey_read_bytes_range_builtin(hey_sds_value(path), hey_int(offset), hey_int(count)));
}

HeyValue *hey_llvm_map_readonly_value(const char *path) {
  if (!path) return hey_llvm_box_value(hey_nil());

  return hey_llvm_box_value(hey_map_readonly_builtin(hey_sds_value(path)));
}

HeyValue *hey_llvm_io_open_mapping_value(HeyValue *path) { return hey_llvm_box_value(hey_io_open_mapping_builtin(path ? hey_value_clone(*path) : hey_nil())); }
HeyValue *hey_llvm_io_mapping_bytes_value(HeyValue *handle) { return hey_llvm_box_value(hey_io_mapping_bytes_builtin(handle ? hey_value_clone(*handle) : hey_nil())); }
HeyValue *hey_llvm_io_mapping_slice_value(HeyValue *handle, HeyValue *start, HeyValue *finish) { return hey_llvm_box_value(hey_io_mapping_slice_builtin(handle ? hey_value_clone(*handle) : hey_nil(), start ? hey_value_clone(*start) : hey_nil(), finish ? hey_value_clone(*finish) : hey_nil())); }
HeyValue *hey_llvm_io_capabilities_value(HeyValue *handle) { return hey_llvm_box_value(hey_io_capabilities_builtin(handle ? hey_value_clone(*handle) : hey_nil())); }

HeyValue *hey_llvm_file_open_value(HeyValue *path, HeyValue *mode) { return hey_llvm_box_value(hey_file_open_builtin(path ? hey_value_clone(*path) : hey_nil(), mode ? hey_value_clone(*mode) : hey_nil())); }
HeyValue *hey_llvm_file_lock_exclusive_value(HeyValue *handle) { return hey_llvm_box_value(hey_file_lock_exclusive_builtin(handle ? hey_value_clone(*handle) : hey_nil())); }
HeyValue *hey_llvm_stream_read_value(HeyValue *handle, HeyValue *count) { return hey_llvm_box_value(hey_stream_read_builtin(handle ? hey_value_clone(*handle) : hey_nil(), count ? hey_value_clone(*count) : hey_nil())); }
HeyValue *hey_llvm_stream_read_exact_value(HeyValue *handle, HeyValue *count) { return hey_llvm_box_value(hey_stream_read_exact_builtin(handle ? hey_value_clone(*handle) : hey_nil(), count ? hey_value_clone(*count) : hey_nil())); }
HeyValue *hey_llvm_stream_read_until_value(HeyValue *handle, HeyValue *delimiter, HeyValue *limit) { return hey_llvm_box_value(hey_stream_read_until_builtin(handle ? hey_value_clone(*handle) : hey_nil(), delimiter ? hey_value_clone(*delimiter) : hey_nil(), limit ? hey_value_clone(*limit) : hey_nil())); }
HeyValue *hey_llvm_stream_read_line_value(HeyValue *handle, HeyValue *limit) {
  HeyValue hv = handle ? *handle : hey_nil();
  HeyValue lv = limit ? *limit : hey_nil();
  return hey_llvm_box_value(hey_stream_read_line_borrowed(hv, lv));
}
HeyValue *hey_llvm_stream_read_line_i64_value(HeyValue *handle, int64_t limit) {
  HeyValue hv = handle ? *handle : hey_nil();
  HeyValue lv = hey_int((long)limit);
  return hey_llvm_box_value(hey_stream_read_line_borrowed(hv, lv));
}

static HeyValue *hey_stream_each_line_fold_impl(HeyValue *init, HeyValue *handle_val, int64_t limit,
                                                int64_t max_rows, HeyValue *cb_val,
                                                HeyValue *(*direct_cb)(HeyValue *, const HeyStr *),
                                                int yield_fold) {
  static const char *const fold_keys[2] = {"rows", "value"};
  HeyValue *acc = init;
  HeyValue hv = handle_val ? *handle_val : hey_nil();
  HeyIoHandle *handle = hey_io_stream_handle(hv, "each_line");
  if (!handle || limit <= 0) {
    if (yield_fold) hey_llvm_release_value_ptr(acc);
    return hey_llvm_box_value(hey_io_error("invalid_line_limit", "each_line expects a positive limit"));
  }
  HeyCallable *def = NULL;
  int fast_direct_callable = 0;
  if (!direct_cb) {
    if (!cb_val || cb_val->kind != HEY_CALLABLE || !cb_val->as.callable_value) {
      if (yield_fold) hey_llvm_release_value_ptr(acc);
      hey_rt_non_callable_error(cb_val);
      return hey_llvm_nil_value();
    }
    def = cb_val->as.callable_value;
    long bound = hey_callable_bound_count(*cb_val);
    long want_arity = yield_fold ? 2 : 1;
    fast_direct_callable = (def->entry != NULL && def->binding == HEY_CALLABLE_BINDS_BY_POSITION &&
                            def->arity == want_arity && bound == 0);
  }
  int need_lock = __builtin_expect(atomic_load_explicit(&hey_concurrent_user_threads, memory_order_relaxed) != 0, 0);
  if (need_lock) pthread_mutex_lock(&handle->mutex);
  int closed = handle->closed || (!handle->file && handle->fd < 0);
  if (need_lock) pthread_mutex_unlock(&handle->mutex);
  if (closed) {
    if (yield_fold) hey_llvm_release_value_ptr(acc);
    return hey_llvm_box_value(hey_io_error("stream_closed", "each_line on closed stream"));
  }

  HeyStr tmp_owned_line = hey_str_empty();
  HeyValue *tmp_line_box = NULL;
  void *slots[3] = {&acc, &tmp_owned_line, &tmp_line_box};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "vSv", 3);
  if (!yield_fold) acc = NULL;

  int64_t rows = 0;
  int failed = 0;
  int too_long = 0;
  while (max_rows <= 0 || rows < max_rows) {
    if (__builtin_expect((rows & 4095) == 0, 0) &&
        (uintptr_t)__builtin_frame_address(0) < hey_unit_guard) {
      hey_safepoint_slow(0);
    }
    if (__builtin_expect(handle->file != NULL && !need_lock, 1)) {
      if (__builtin_expect(hey_io_unread(handle) == 0, 0)) {
        ssize_t got = hey_io_fill(handle);
        if (got <= 0) {
          if (got == 0) handle->eof = 1;
          else failed = 1;
          break;
        }
      }
      const unsigned char *start = handle->rbuf + handle->rbuf_start;
      size_t window = hey_io_unread(handle);
      if (window > (size_t)limit) window = (size_t)limit;
      const unsigned char *hit = (const unsigned char *)memchr(start, '\n', window);
      if (__builtin_expect(hit != NULL, 1)) {
        size_t count = (size_t)(hit - start);
        handle->rbuf_start += count + 1u;
        HeyStr line_str = hey_str_borrow_bytes((const char *)start, count);
        if (direct_cb) {
          HeyValue *cur_acc = acc;
          acc = NULL;
          acc = direct_cb(cur_acc, &line_str);
        } else {
          tmp_line_box = hey_llvm_box_value(hey_string_from_str_owned(hey_str_from_bytes((const char *)start, count)));
          if (yield_fold) {
            HeyValue *argv[2] = {acc, tmp_line_box};
            HeyValue *next = fast_direct_callable ? def->entry(argv, 2) : hey_llvm_callable_invoke(cb_val, argv, 2);
            HeyValue *old = acc;
            acc = next;
            hey_llvm_release_value_ptr(old);
          } else {
            HeyValue *argv[1] = {tmp_line_box};
            HeyValue *ignored = fast_direct_callable ? def->entry(argv, 1) : hey_llvm_callable_invoke(cb_val, argv, 1);
            hey_llvm_release_value_ptr(ignored);
          }
          HeyValue *old_lb = tmp_line_box;
          tmp_line_box = NULL;
          hey_llvm_release_value_ptr(old_lb);
        }
        rows++;
        continue;
      }
    }
    pthread_mutex_lock(&handle->mutex);
    HeyBuffer buffer;
    int status = hey_io_read_delimited(handle, '\n', (size_t)limit, 0, 1, &buffer);
    size_t count = buffer.length;
    int saw_newline = status == 1;
    int rd_failed = status < 0;
    int rd_too_long = count == (size_t)limit && !saw_newline && !handle->eof;
    int eof = handle->eof;
    pthread_mutex_unlock(&handle->mutex);
    if (rd_failed) {
      hey_buffer_dispose(&buffer);
      failed = 1;
      break;
    }
    if (rd_too_long) {
      hey_buffer_dispose(&buffer);
      too_long = 1;
      break;
    }
    if (count == 0 && !saw_newline && eof) {
      hey_buffer_dispose(&buffer);
      break;
    }
    hey_string_cap_require(count);
    tmp_owned_line = hey_str_adopt_sds(hey_buffer_finish_sds(&buffer));
    if (direct_cb) {
      HeyValue *cur_acc = acc;
      acc = NULL;
      acc = direct_cb(cur_acc, &tmp_owned_line);
    } else {
      tmp_line_box = hey_llvm_box_value(hey_string_from_str_owned(hey_str_to_owned(&tmp_owned_line)));
      if (yield_fold) {
        HeyValue *argv[2] = {acc, tmp_line_box};
        HeyValue *next = fast_direct_callable ? def->entry(argv, 2) : hey_llvm_callable_invoke(cb_val, argv, 2);
        HeyValue *old = acc;
        acc = next;
        hey_llvm_release_value_ptr(old);
      } else {
        HeyValue *argv[1] = {tmp_line_box};
        HeyValue *ignored = fast_direct_callable ? def->entry(argv, 1) : hey_llvm_callable_invoke(cb_val, argv, 1);
        hey_llvm_release_value_ptr(ignored);
      }
      HeyValue *old_lb = tmp_line_box;
      tmp_line_box = NULL;
      hey_llvm_release_value_ptr(old_lb);
    }
    hey_str_release(&tmp_owned_line);
    tmp_owned_line = hey_str_empty();
    rows++;
    if (eof) break;
  }

  HeyValue *final_acc = acc;
  acc = NULL;
  hey_frame_cleanup_pop(&frame);

  if (failed) {
    if (yield_fold) hey_llvm_release_value_ptr(final_acc);
    return hey_llvm_box_value(hey_io_error("stream_read_failed", "stream read failed"));
  }
  if (too_long) {
    if (yield_fold) hey_llvm_release_value_ptr(final_acc);
    return hey_llvm_box_value(hey_io_error("line_too_long", "each_line exceeded its limit"));
  }
  if (!yield_fold) {
    return hey_llvm_box_value(hey_result_ok_take(hey_int((long)rows)));
  }
  HeyJsonObject *out = hey_json_shaped_new_uninit(fold_keys, 2);
  HeyValue *fields = hey_json_shaped_values(out);
  fields[0] = hey_int((long)rows);
  if (final_acc && final_acc->box_refs == 0u) {
    fields[1] = *final_acc;
    hey_box_cell_retire(final_acc);
  } else {
    fields[1] = final_acc ? hey_value_clone(*final_acc) : hey_nil();
    hey_llvm_release_value_ptr(final_acc);
  }
  return hey_llvm_box_value(hey_result_ok_take(hey_json_value_take(out)));
}

HeyValue *hey_llvm_stream_each_line_value(HeyValue *handle, int64_t limit, HeyValue *cb) {
  return hey_stream_each_line_fold_impl(NULL, handle, limit, 0, cb, NULL, 0);
}

HeyValue *hey_llvm_stream_each_line_fold_take_value(HeyValue *init, HeyValue *handle, int64_t limit, int64_t max_rows, HeyValue *cb) {
  return hey_stream_each_line_fold_impl(init, handle, limit, max_rows, cb, NULL, 1);
}

HeyValue *hey_llvm_stream_each_line_fold_value(HeyValue *init, HeyValue *handle, int64_t limit, int64_t max_rows, HeyValue *cb) {
  /* `init` is a borrowed extern argument (may point into an object/array slot or immortal sentinel);
   * materialize a fresh owned box (O(1) refcount clone of the payload) before entering the fold loop. */
  HeyValue *owned_init = hey_llvm_box_value(init ? hey_value_clone(*init) : hey_nil());
  return hey_stream_each_line_fold_impl(owned_init, handle, limit, max_rows, cb, NULL, 1);
}

__attribute__((noinline)) static int hey_stream_fold_direct_slow_line(
    HeyIoHandle *handle, int64_t limit, HeyValue **acc_io, HeyStr *tmp_owned_io,
    HeyValue *(*direct_cb)(HeyValue *, const HeyStr *), int *failed_out, int *too_long_out) {
  pthread_mutex_lock(&handle->mutex);
  HeyBuffer buffer;
  int status = hey_io_read_delimited(handle, '\n', (size_t)limit, 0, 1, &buffer);
  size_t count = buffer.length;
  int saw_newline = status == 1;
  int rd_failed = status < 0;
  int rd_too_long = count == (size_t)limit && !saw_newline && !handle->eof;
  int eof = handle->eof;
  pthread_mutex_unlock(&handle->mutex);
  if (rd_failed) {
    hey_buffer_dispose(&buffer);
    *failed_out = 1;
    return 0;
  }
  if (rd_too_long) {
    hey_buffer_dispose(&buffer);
    *too_long_out = 1;
    return 0;
  }
  if (count == 0 && !saw_newline && eof) {
    hey_buffer_dispose(&buffer);
    return 0;
  }
  hey_string_cap_require(count);
  *tmp_owned_io = hey_str_adopt_sds(hey_buffer_finish_sds(&buffer));
  HeyValue *cur_acc = *acc_io;
  *acc_io = NULL;
  *acc_io = direct_cb(cur_acc, tmp_owned_io);
  hey_str_release(tmp_owned_io);
  *tmp_owned_io = hey_str_empty();
  return eof ? 2 : 1;
}

__attribute__((noinline)) static HeyValue *hey_stream_fold_finish(HeyValue *final_acc, int64_t rows, int failed, int too_long) {
  static const char *const fold_keys[2] = {"rows", "value"};
  if (failed) {
    hey_llvm_release_value_ptr(final_acc);
    return hey_llvm_box_value(hey_io_error("stream_read_failed", "stream read failed"));
  }
  if (too_long) {
    hey_llvm_release_value_ptr(final_acc);
    return hey_llvm_box_value(hey_io_error("line_too_long", "each_line exceeded its limit"));
  }
  HeyJsonObject *out = hey_json_shaped_new_uninit(fold_keys, 2);
  HeyValue *fields = hey_json_shaped_values(out);
  fields[0] = hey_int((long)rows);
  if (final_acc && final_acc->box_refs == 0u) {
    fields[1] = *final_acc;
    hey_box_cell_retire(final_acc);
  } else {
    fields[1] = final_acc ? hey_value_clone(*final_acc) : hey_nil();
    hey_llvm_release_value_ptr(final_acc);
  }
  return hey_llvm_box_value(hey_result_ok_take(hey_json_value_take(out)));
}

HEY_ALWAYS_INLINE HeyValue *hey_llvm_stream_each_line_fold_direct_take(HeyValue *init, HeyValue *handle_val, int64_t limit, int64_t max_rows,
                                                     HeyValue *(*direct_cb)(HeyValue *, const HeyStr *)) {
  if (__builtin_expect(limit <= 0 || !direct_cb || !handle_val || handle_val->kind != HEY_IO_HANDLE || !handle_val->as.io_handle_value, 0)) {
    return hey_stream_each_line_fold_impl(init, handle_val, limit, max_rows, NULL, direct_cb, 1);
  }
  HeyIoHandle *handle = handle_val->as.io_handle_value;
  int need_lock = __builtin_expect(
      atomic_load_explicit(&handle->shared_cross_thread, memory_order_acquire) != 0, 0);
  if (__builtin_expect(need_lock || !handle->file || handle->closed, 0)) {
    return hey_stream_each_line_fold_impl(init, handle_val, limit, max_rows, NULL, direct_cb, 1);
  }
  HeyValue *acc = init;
  HeyStr tmp_owned_line = hey_str_empty();
  void *slots[2] = {&acc, &tmp_owned_line};
  HeyFrameCleanup frame;
  hey_frame_cleanup_push(&frame, slots, "vS", 2);
  int64_t rows = 0;
  int failed = 0;
  int too_long = 0;
  while (max_rows <= 0 || rows < max_rows) {
    if (__builtin_expect((rows & 4095) == 0, 0) &&
        (uintptr_t)__builtin_frame_address(0) < hey_unit_guard) {
      hey_safepoint_slow(0);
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
      ssize_t got = hey_io_fill(handle);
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
        HeyStr copied = hey_str_from_bytes((const char *)start, count);
        pthread_mutex_unlock(&handle->mutex);
        hey_str_release(&tmp_owned_line);
        tmp_owned_line = copied;
        HeyValue *cur_acc = acc;
        acc = NULL;
        acc = direct_cb(cur_acc, &tmp_owned_line);
        rows++;
        continue;
      }
      HeyStr line_str = hey_str_borrow_bytes((const char *)start, count);
      HeyValue *cur_acc = acc;
      acc = NULL;
      acc = direct_cb(cur_acc, &line_str);
      rows++;
      continue;
    }
    if (__builtin_expect(mid_shared, 0)) pthread_mutex_unlock(&handle->mutex);
    int step = hey_stream_fold_direct_slow_line(handle, limit, &acc, &tmp_owned_line, direct_cb, &failed, &too_long);
    if (step == 0) break;
    rows++;
    if (step == 2) break;
  }
  HeyValue *final_acc = acc;
  acc = NULL;
  hey_frame_cleanup_pop(&frame);
  return hey_stream_fold_finish(final_acc, rows, failed, too_long);
}
HeyValue *hey_llvm_stream_write_value(HeyValue *handle, HeyValue *value) { return hey_llvm_box_value(hey_stream_write_builtin(handle ? hey_value_clone(*handle) : hey_nil(), value ? hey_value_clone(*value) : hey_nil())); }
HeyValue *hey_llvm_stream_write_all_value(HeyValue *handle, HeyValue *value) { return hey_llvm_box_value(hey_stream_write_all_builtin(handle ? hey_value_clone(*handle) : hey_nil(), value ? hey_value_clone(*value) : hey_nil())); }
HeyValue *hey_llvm_stream_flush_value(HeyValue *handle) { return hey_llvm_box_value(hey_stream_flush_builtin(handle ? hey_value_clone(*handle) : hey_nil())); }
HeyValue *hey_llvm_stream_close_value(HeyValue *handle) { return hey_llvm_box_value(hey_stream_close_builtin(handle ? hey_value_clone(*handle) : hey_nil())); }
long hey_llvm_stream_eof_i64(HeyValue *handle) { HeyValue result = hey_stream_eof_builtin(handle ? hey_value_clone(*handle) : hey_nil()); long value = result.kind == HEY_BOOL ? result.as.bool_value : 0; hey_value_release(result); return value; }
long hey_llvm_stream_closed_i64(HeyValue *handle) { HeyValue result = hey_stream_closed_builtin(handle ? hey_value_clone(*handle) : hey_nil()); long value = result.kind == HEY_BOOL ? result.as.bool_value : 0; hey_value_release(result); return value; }
long hey_llvm_io_terminal_i64(HeyValue *stream) { HeyValue result = hey_io_terminal_builtin(stream ? hey_value_clone(*stream) : hey_nil()); long value = result.kind == HEY_BOOL ? result.as.bool_value : 0; hey_value_release(result); return value; }
HeyValue *hey_llvm_stream_set_timeout_value(HeyValue *handle, HeyValue *timeout) { return hey_llvm_box_value(hey_stream_set_timeout_builtin(handle ? hey_value_clone(*handle) : hey_nil(), timeout ? hey_value_clone(*timeout) : hey_nil())); }
HeyValue *hey_llvm_file_seek_value(HeyValue *handle, HeyValue *offset, HeyValue *origin) { return hey_llvm_box_value(hey_file_seek_builtin(handle ? hey_value_clone(*handle) : hey_nil(), offset ? hey_value_clone(*offset) : hey_nil(), origin ? hey_value_clone(*origin) : hey_nil())); }
HeyValue *hey_llvm_file_tell_value(HeyValue *handle) { return hey_llvm_box_value(hey_file_tell_builtin(handle ? hey_value_clone(*handle) : hey_nil())); }
HeyValue *hey_llvm_file_read_at_value(HeyValue *handle, HeyValue *offset, HeyValue *count) { return hey_llvm_box_value(hey_file_read_at_builtin(handle ? hey_value_clone(*handle) : hey_nil(), offset ? hey_value_clone(*offset) : hey_nil(), count ? hey_value_clone(*count) : hey_nil())); }
HeyValue *hey_llvm_file_write_at_value(HeyValue *handle, HeyValue *offset, HeyValue *value) { return hey_llvm_box_value(hey_file_write_at_builtin(handle ? hey_value_clone(*handle) : hey_nil(), offset ? hey_value_clone(*offset) : hey_nil(), value ? hey_value_clone(*value) : hey_nil())); }
HeyValue *hey_llvm_file_truncate_value(HeyValue *handle, HeyValue *size) { return hey_llvm_box_value(hey_file_truncate_builtin(handle ? hey_value_clone(*handle) : hey_nil(), size ? hey_value_clone(*size) : hey_nil())); }
HeyValue *hey_llvm_file_sync_value(HeyValue *handle) { return hey_llvm_box_value(hey_file_sync_builtin(handle ? hey_value_clone(*handle) : hey_nil())); }
HeyValue *hey_llvm_pipes_create_value(HeyValue *capacity) { return hey_llvm_box_value(hey_pipes_create_builtin(capacity ? hey_value_clone(*capacity) : hey_int(0))); }
HeyValue *hey_llvm_process_spawn_value(HeyValue *args, HeyValue *options) { return hey_llvm_box_value(hey_process_spawn_builtin(args ? hey_value_clone(*args) : hey_json_empty_array(), options ? hey_value_clone(*options) : hey_json_empty_object())); }
/* hey_llvm_net_*, hey_llvm_listener_*, hey_llvm_connection_*, hey_llvm_udp_*, hey_llvm_cancel*,
 * hey_llvm_io_select*, hey_llvm_io_reactor_*, hey_llvm_tls_* live in pal_net_tls.c (rt_tls_crypto). */
HeyValue *hey_llvm_child_wait_value(HeyValue *child, HeyValue *timeout) { return hey_llvm_box_value(hey_child_wait_builtin(child ? hey_value_clone(*child) : hey_nil(), timeout ? hey_value_clone(*timeout) : hey_int(-1))); }
HeyValue *hey_llvm_child_poll_value(HeyValue *child) { return hey_llvm_box_value(hey_child_poll_builtin(child ? hey_value_clone(*child) : hey_nil())); }
HeyValue *hey_llvm_child_terminate_value(HeyValue *child) { return hey_llvm_box_value(hey_child_terminate_builtin(child ? hey_value_clone(*child) : hey_nil())); }
HeyValue *hey_llvm_child_kill_value(HeyValue *child) { return hey_llvm_box_value(hey_child_kill_builtin(child ? hey_value_clone(*child) : hey_nil())); }
long hey_llvm_child_pid_i64(HeyValue *child) { HeyValue out = hey_child_pid_builtin(child ? hey_value_clone(*child) : hey_nil()); long value = out.kind == HEY_INT ? out.as.int_value : -1; hey_value_release(out); return value; }

long hey_llvm_cpu_count_i64(void) {
  return hey_cpu_count_builtin();
}

long hey_llvm_memory_total_bytes_i64(void) { return hey_memory_total_bytes_builtin(); }
long hey_llvm_memory_available_bytes_i64(void) { return hey_memory_available_bytes_builtin(); }
long hey_llvm_memory_rss_bytes_i64(void) { return hey_memory_rss_bytes_builtin(); }

/* hey_runtime_take_boxed_value lives in hey_rt_alloc.c (rt_core). */

/* file(path, mode) and pipe(command, mode) with boxed operands, for the prelude functions file and pipe (a nil mode
 * is the one-argument form, mode "r"). The operands are borrowed: the io target copies what it keeps. */
HeyValue *hey_llvm_io_file_value(HeyValue *path, HeyValue *mode) {
  return hey_llvm_box_value(hey_file_value(path ? *path : hey_nil(), mode ? *mode : hey_nil()));
}

HeyValue *hey_llvm_io_pipe_value(HeyValue *command, HeyValue *mode) {
  return hey_llvm_box_value(hey_pipe_value(command ? *command : hey_nil(), mode ? *mode : hey_nil()));
}

/* read(source): the language form. hey_read borrows its source, so a path String and a file value read alike. */
HeyValue *hey_llvm_read_value(HeyValue *source) {
  return hey_llvm_box_value(hey_read(source ? *source : hey_nil()));
}

HeyValue *hey_llvm_read_lines_value(HeyValue *source) {
  return hey_llvm_box_value(hey_lines_builtin(source ? hey_value_clone(*source) : hey_nil()));
}



HeyValue hey_file_value(HeyValue path, HeyValue mode) { return hey_io_target_value("file", path, mode); }
HeyValue hey_pipe_value(HeyValue command, HeyValue mode) { return hey_io_target_value("pipe", command, mode); }




HeyValue hey_stdin_value(void) { return hey_string("stdin"); }
HeyValue hey_stdout_value(void) { return hey_string("stdout"); }
HeyValue hey_stderr_value(void) { return hey_string("stderr"); }


HeyValue *hey_llvm_read_bytes_value(HeyValue *path) { return hey_llvm_box_value(hey_read_bytes_builtin(HEY_F_CLONE(path))); }
HeyValue *hey_llvm_read_text_value(HeyValue *path) { return hey_llvm_box_value(hey_read_text_builtin(HEY_F_CLONE(path))); }
HeyStr hey_llvm_read_text_str(HeyValue *path) {
  HeyValue res = hey_read_text_builtin(HEY_F_CLONE(path));
  if (res.kind == HEY_STRING) {
    HeyStr out = hey_value_to_heystr_owned(&res);
    hey_value_release(res);
    return out;
  }
  hey_value_release(res);
  return hey_str_from_bytes("", 0);
}
HeyValue *hey_llvm_env_pid_value(void) { return hey_llvm_box_value(hey_env_pid_builtin()); }
int64_t hey_llvm_env_pid_i64(void) { return (int64_t)hey_env_pid_builtin().as.int_value; }
HeyValue *hey_llvm_path_mkdir_mode_value(HeyValue *path, HeyValue *mode) { return hey_llvm_box_value(hey_path_mkdir_mode_builtin(HEY_F_CLONE(path), HEY_F_CLONE(mode))); }
HeyValue *hey_llvm_path_chmod_value(HeyValue *path, HeyValue *mode) { return hey_llvm_box_value(hey_path_chmod_builtin(HEY_F_CLONE(path), HEY_F_CLONE(mode))); }
HeyValue *hey_llvm_path_symlink_value(HeyValue *target, HeyValue *path) { return hey_llvm_box_value(hey_path_symlink_builtin(HEY_F_CLONE(target), HEY_F_CLONE(path))); }
HeyValue *hey_llvm_path_unlink_value(HeyValue *path) { return hey_llvm_box_value(hey_path_unlink_builtin(HEY_F_CLONE(path))); }
HeyValue *hey_llvm_path_realpath_value(HeyValue *path) { return hey_llvm_box_value(hey_path_realpath_builtin(HEY_F_CLONE(path))); }



static long hey_io_read_step(HeyValue *wake) {
  hey_llvm_release_value_ptr(wake);
  HeyValue source = hey_current_actor_arg_clone(0);
  HeyValue watcher = hey_current_actor_arg_clone(1);
  HeyValue data = hey_read(source);
  HeyJsonObject *object = hey_json_object_new();
  hey_json_object_set_take(object, "event", hey_string("read"));
  hey_json_object_set_take(object, "data", hey_value_clone(data));
  HeyValue message = hey_json_value_take(object);
  hey_actor_send_value(watcher, message);
  hey_value_release(message);
  hey_value_release(data);
  hey_value_release(source);
  hey_value_release(watcher);
  return 0;
}

HEY_RT_INTERNAL HeyValue hey_read_async(HeyValue source, HeyValue watcher) {
  HeyValue args[2] = {hey_value_clone(source), hey_value_clone(watcher)};
  HeyValue actor = hey_actor_spawn_record_owned("io_read", hey_io_read_step, 0, 2, args);
  hey_actor_send_move_value(actor, hey_bool(1));
  return actor;
}

HeyValue *hey_llvm_path_exists_value(HeyValue *arg0) {
  HeyValue v0 = arg0 ? hey_value_clone(*arg0) : hey_nil();
  return hey_llvm_box_value(hey_path_exists_builtin(v0));
}

HeyValue *hey_llvm_read_async_value(HeyValue *source, HeyValue *watcher) {
  HeyValue source_value = source ? hey_value_clone(*source) : hey_nil();
  HeyValue watcher_value = watcher ? hey_value_clone(*watcher) : hey_nil();
  HeyValue task = hey_read_async(source_value, watcher_value);
  hey_value_release(source_value);
  hey_value_release(watcher_value);
  return hey_llvm_box_value(task);
}

/* Result semantics, including validation/rename/directory fsync, stay in the
 * language builtin. The resolved ABI borrows its two tagged input carriers. */
HeyValue *hey_llvm_path_write_atomic_value(HeyValue *path, HeyValue *text) {
  return hey_llvm_box_value(hey_path_write_atomic_builtin(
      path ? hey_value_clone(*path) : hey_nil(),
      text ? hey_value_clone(*text) : hey_nil()));
}

HeyValue *hey_llvm_path_move_value(HeyValue *source, HeyValue *destination) {
  return hey_llvm_box_value(hey_path_move_builtin(
      source ? hey_value_clone(*source) : hey_nil(),
      destination ? hey_value_clone(*destination) : hey_nil()));
}

HeyValue *hey_llvm_path_ensure_dir_value(const char *path) {
  if (!path) return hey_llvm_box_value(hey_nil());

  return hey_llvm_box_value(hey_path_ensure_dir_builtin(hey_sds_value(path)));
}

HeyValue *hey_llvm_path_temp_dir_value(const char *parent, const char *prefix) {
  if (!parent || !prefix) return hey_llvm_box_value(hey_nil());

  return hey_llvm_box_value(hey_path_temp_dir_builtin(
      hey_string(parent ? parent : ""), hey_string(prefix ? prefix : "")));
}

HeyValue *hey_llvm_path_make_executable_value(const char *path) {
  if (!path) return hey_llvm_box_value(hey_nil());

  return hey_llvm_box_value(hey_path_make_executable_builtin(hey_string(path ? path : "")));
}

HEY_RT_INTERNAL int hey_wait_fd_readable(int fd, long timeout_ms) {
  hey_turn_flush_sends();
  struct pollfd pfd;
  pfd.fd = fd;
  pfd.events = POLLIN;
  pfd.revents = 0;
  int ready;
  do { ready = poll(&pfd, 1, 0); } while (ready < 0 && errno == EINTR);
  if (ready != 0 || timeout_ms == 0) return ready;
  int parked = hey_fiber_wait_fd(fd, 0, timeout_ms);
  if (parked >= -1) return parked;
  hey_worker_before_blocking();
  do { ready = poll(&pfd, 1, (int)timeout_ms); } while (ready < 0 && errno == EINTR);
  return ready;
}

HeyValue hey_path_is_dir_builtin(HeyValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!hey_cstr_value_require(path_value, "path_is_dir path_value")) {
    hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }

  hey_browser_capability_require("filesystem access");
  int is_dir = 0;
  if (path_value.kind == HEY_STRING) {
    HeyCstrLease lease;
    const char *path = hey_cstr_lease_take(&lease, &path_value, "hey_path_is_dir_builtin");
    struct stat st;
    is_dir = path && stat(path, &st) == 0 && S_ISDIR(st.st_mode);
    if (path) hey_cstr_lease_close(&lease);
  } else {
    hey_runtime_error("is_dir expects a path string");
  }
  hey_value_release(path_value); path_value = hey_nil();
  { HeyValue returned = hey_bool(is_dir); hey_frame_cleanup_pop(&owned_frame); return returned; }
}

HeyValue hey_path_is_file_builtin(HeyValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!hey_cstr_value_require(path_value, "path_is_file path_value")) {
    hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }

  hey_browser_capability_require("filesystem access");
  int is_file = 0;
  if (path_value.kind == HEY_STRING) {
    HeyCstrLease lease;
    const char *path = hey_cstr_lease_take(&lease, &path_value, "hey_path_is_file_builtin");
    struct stat st;
    is_file = path && stat(path, &st) == 0 && S_ISREG(st.st_mode);
    if (path) hey_cstr_lease_close(&lease);
  } else {
    hey_runtime_error("is_file expects a path string");
  }
  hey_value_release(path_value); path_value = hey_nil();
  { HeyValue returned = hey_bool(is_file); hey_frame_cleanup_pop(&owned_frame); return returned; }
}
