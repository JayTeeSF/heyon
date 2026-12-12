// SPDX-License-Identifier: Apache-2.0
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#else
#define _XOPEN_SOURCE 700
#define _POSIX_C_SOURCE 200809L
#endif

#include "jyt_driver_platform.h"
#include "jyt_cli_driver.h"
#include "jyt_sha256.h"
#include "compiler_input_directory.h"

#include "driver_common.h"
#include "driver_common.c"

#ifndef JYT_VERSION
#define JYT_VERSION "unknown"
#endif

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif

#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif

typedef enum {
  JYT_FAST_CACHE_OK = 0,
  JYT_FAST_CACHE_MISSING = 1,
  JYT_FAST_CACHE_UNSAFE = 2
} JytFastCacheResult;

typedef struct {
  bool exists;
  bool has_identity;
  long long device;
  long long inode;
  long long mode;
  long long modified_sec;
  long long modified_sub_ns;
  long long changed_sec;
  long long changed_sub_ns;
  long long size;
  char *path;
  char *type;
  char *sha256;
} JytFastStamp;

static bool jyt_fast_trace_enabled(void) {
  const char *value = getenv("JYT_RUN_TRACE");
  return value != NULL && value[0] != '\0';
}

#ifndef _WIN32
static void jyt_fast_trace(const char *message) {
  if (jyt_fast_trace_enabled()) {
    fprintf(stderr, "hey-run: %s\n", message);
  }
}
#endif

static char *jyt_fast_parent(const char *path) {
  return jyt_os_parent(path);
}

static char *jyt_fast_executable_path(const char *argv0) {
  return jyt_os_executable_path(argv0);
}

static bool jyt_fast_root_has_launcher(const char *root) {
  const char *markers[] = {
    "stdlib/Version.jyt",
    "stdlib/Version.hey",
    "libexec/jyt/jyt-selfc-pipeline",
    "libexec/jyt/jyt-selfc-pipeline.exe",
    "libexec/jayotee-command",
    "libexec/jyt/jyt-full",
    "libexec/jyt/jyt-full.exe",
    "build/jyt-full",
    "build/jyt-full.exe"
  };
  for (size_t index = 0; index < sizeof(markers) / sizeof(markers[0]); index++) {
    char *candidate = jyt_driver_join(root, markers[index]);
    if (candidate == NULL) {
      return false;
    }
    bool exists = jyt_os_is_file(candidate);
    free(candidate);
    if (exists) {
      return true;
    }
  }
  return false;
}

static char *jyt_fast_root_select(const char *argv0, bool *used_adjacent_out) {
  if (used_adjacent_out != NULL) {
    *used_adjacent_out = false;
  }
  char *executable = jyt_fast_executable_path(argv0);
  if (executable != NULL) {
    char *directory = jyt_fast_parent(executable);
    free(executable);
    if (directory != NULL) {
      char *adjacent_root = jyt_fast_parent(directory);
      free(directory);
      if (adjacent_root != NULL && jyt_fast_root_has_launcher(adjacent_root)) {
        if (used_adjacent_out != NULL) {
          *used_adjacent_out = true;
        }
        return adjacent_root;
      }
      free(adjacent_root);
    }
  }

  const char *explicit_root = getenv("JYT_ROOT");
  if (explicit_root != NULL && explicit_root[0] != '\0') {
    return jyt_driver_strdup(explicit_root);
  }
  return NULL;
}

static char *jyt_fast_absolute_source(const char *path) {
  if (path[0] == '/') {
    return jyt_driver_strdup(path);
  }
#ifdef _WIN32
  if ((path[0] != '\0' && path[1] == ':') || path[0] == '\\') {
    return jyt_driver_strdup(path);
  }
  char cwd[PATH_MAX];
  if (_getcwd(cwd, sizeof(cwd)) == NULL) {
    return NULL;
  }
  return jyt_driver_join(cwd, path);
#else
  char cwd[PATH_MAX];
  if (getcwd(cwd, sizeof(cwd)) == NULL) {
    return NULL;
  }
  return jyt_driver_join(cwd, path);
#endif
}

static bool jyt_fast_file_exists(const char *path) {
  return jyt_os_is_file(path);
}

static char *jyt_fast_first_existing(const char *root, const char *const *relative_paths, size_t count) {
  for (size_t index = 0; index < count; index++) {
    char *candidate = jyt_driver_join(root, relative_paths[index]);
    if (candidate == NULL) {
      return NULL;
    }
    if (jyt_fast_file_exists(candidate)) {
      return candidate;
    }
    free(candidate);
  }
  return NULL;
}

static char *jyt_fast_compiler(const char *root) {
  static const char *const paths[] = {
      "bin/jayotee-compile",
      "bin/jayotee-compile.exe",
      "bin/subcmds/jayotee-compile",
      "bin/subcmds/jayotee-compile.exe",
      "build/jyt-compile",
      "build/jyt-compile.exe",
  };
  return jyt_fast_first_existing(root, paths, sizeof(paths) / sizeof(paths[0]));
}

static char *jyt_fast_full_launcher(const char *argv0, const char *root) {
#ifdef JYT_RUNTIME_TEST_HOOKS
  const char *explicit_launcher = getenv("JYT_RUN_FULL");
  if (explicit_launcher != NULL && explicit_launcher[0] != '\0') {
    return jyt_driver_strdup(explicit_launcher);
  }
#endif
  char *executable = jyt_fast_executable_path(argv0);
  if (executable != NULL) {
    char *directory = jyt_fast_parent(executable);
    free(executable);
    if (directory != NULL) {
      char *sibling = jyt_driver_join(directory, jyt_os_host_is_windows() ? "jyt-full.exe" : "jyt-full");
      free(directory);
      if (sibling != NULL && jyt_fast_file_exists(sibling)) {
        return sibling;
      }
      free(sibling);
    }
  }
  static const char *const paths[] = {
      "build/jyt-full",
      "build/jyt-full.exe",
      "libexec/jyt/jyt-full",
      "libexec/jyt/jyt-full.exe",
  };
  return jyt_fast_first_existing(root, paths, sizeof(paths) / sizeof(paths[0]));
}

static char *jyt_fast_cache_home(void) {
  const char *explicit_home = getenv("JYT_CACHE_HOME");
  if (explicit_home != NULL && explicit_home[0] != '\0') {
    return jyt_driver_strdup(explicit_home);
  }
  const char *home = getenv("HOME");
#ifdef _WIN32
  if (home == NULL || home[0] == '\0') {
    home = getenv("LOCALAPPDATA");
  }
#endif
  if (home == NULL || home[0] == '\0') {
    return NULL;
  }
#ifdef __APPLE__
  char *library = jyt_driver_join(home, "Library/Caches");
  if (library == NULL) {
    return NULL;
  }
  char *result = jyt_driver_join(library, "Hey");
  free(library);
  return result;
#else
  const char *xdg = getenv("XDG_CACHE_HOME");
  if (xdg != NULL && xdg[0] != '\0') {
    return jyt_driver_join(xdg, "hey");
  }
  char *dot_cache = jyt_driver_join(home, ".cache");
  if (dot_cache == NULL) {
    return NULL;
  }
  char *result = jyt_driver_join(dot_cache, "hey");
  free(dot_cache);
  return result;
#endif
}

static char *jyt_fast_cache_dir(const char *override_name, const char *leaf) {
  const char *override = getenv(override_name);
  if (override != NULL && override[0] != '\0') {
    return jyt_driver_strdup(override);
  }
  char *home = jyt_fast_cache_home();
  if (home == NULL) {
    return NULL;
  }
  char *result = jyt_driver_join(home, leaf);
  free(home);
  return result;
}

#ifndef _WIN32
static void jyt_fast_refuse_unsafe_cache(const char *kind, const char *path, const char *reason) {
  fprintf(stderr, "hey: refusing unsafe %s %s (%s)\n", kind, path != NULL ? path : "<unknown>", reason);
}

static bool jyt_fast_is_safe_child_name(const char *name) {
  return name != NULL && name[0] != '\0' && strcmp(name, ".") != 0 && strcmp(name, "..") != 0 && strchr(name, '/') == NULL;
}

static bool jyt_fast_stat_safe(const struct stat *st, const char *path, bool want_dir) {
  const char *kind = want_dir ? "cache directory" : "cache file";
  if (want_dir ? !S_ISDIR(st->st_mode) : !S_ISREG(st->st_mode)) {
    jyt_fast_refuse_unsafe_cache(kind, path, want_dir ? "not a real directory" : "not a regular file");
    return false;
  }
  if (st->st_uid != geteuid()) { jyt_fast_refuse_unsafe_cache(kind, path, "not owned by current user"); return false; }
  if ((st->st_mode & (S_IWGRP | S_IWOTH)) != 0) { jyt_fast_refuse_unsafe_cache(kind, path, "group- or world-writable permissions"); return false; }
  return true;
}

static bool jyt_fast_is_symlink_err(int err) {
  return err == ELOOP
#ifdef EMLINK
      || err == EMLINK
#endif
#ifdef EFTYPE
      || err == EFTYPE
#endif
      ;
}

static JytFastCacheResult jyt_fast_open_safe_at(int parent_fd, const char *parent_path, const char *name, bool want_dir, struct stat *st_out, int *fd_out) {
  *fd_out = -1;
  if (parent_fd < 0 && parent_fd != AT_FDCWD) return JYT_FAST_CACHE_MISSING;
  if (name == NULL || name[0] == '\0') return JYT_FAST_CACHE_MISSING;
  if (parent_fd != AT_FDCWD && !jyt_fast_is_safe_child_name(name)) {
    jyt_fast_refuse_unsafe_cache(want_dir ? "cache subdirectory" : "cache file", name, "invalid path component");
    return JYT_FAST_CACHE_UNSAFE;
  }
  int flags = O_RDONLY | O_NOFOLLOW | O_CLOEXEC | (want_dir ? O_DIRECTORY : 0);
  int fd = (parent_fd == AT_FDCWD) ? open(name, flags) : openat(parent_fd, name, flags);
  char *full = (parent_fd != AT_FDCWD && parent_path != NULL) ? jyt_driver_join(parent_path, name) : NULL;
  const char *label = full != NULL ? full : name;
  const char *kind = want_dir ? "cache directory" : "cache file";
  if (fd < 0) {
    int err = errno;
    struct stat lst;
    int lrc = (parent_fd == AT_FDCWD) ? lstat(name, &lst) : fstatat(parent_fd, name, &lst, AT_SYMLINK_NOFOLLOW);
    if (lrc == 0) {
      jyt_fast_refuse_unsafe_cache(kind, label, S_ISLNK(lst.st_mode) ? "symlink rejected" : (want_dir ? "not an accessible real directory" : "not an accessible regular file"));
      free(full);
      return JYT_FAST_CACHE_UNSAFE;
    }
    if (jyt_fast_is_symlink_err(err)) {
      jyt_fast_refuse_unsafe_cache(kind, label, "symlink rejected");
      free(full);
      return JYT_FAST_CACHE_UNSAFE;
    }
    free(full);
    return JYT_FAST_CACHE_MISSING;
  }
  struct stat st;
  if (fstat(fd, &st) != 0 || !jyt_fast_stat_safe(&st, label, want_dir)) {
    close(fd);
    free(full);
    return JYT_FAST_CACHE_UNSAFE;
  }
  if (st_out != NULL) *st_out = st;
  free(full);
  *fd_out = fd;
  return JYT_FAST_CACHE_OK;
}

static JytFastCacheResult jyt_fast_open_safe_dir_root(const char *path, int *fd_out) {
  return jyt_fast_open_safe_at(AT_FDCWD, NULL, path, true, NULL, fd_out);
}
static JytFastCacheResult jyt_fast_open_safe_subdir(int parent_fd, const char *parent_path, const char *child_name, int *fd_out) {
  return jyt_fast_open_safe_at(parent_fd, parent_path, child_name, true, NULL, fd_out);
}
static JytFastCacheResult jyt_fast_open_safe_regfile(int dir_fd, const char *dir_path, const char *file_name, struct stat *st_out, int *fd_out) {
  return jyt_fast_open_safe_at(dir_fd, dir_path, file_name, false, st_out, fd_out);
}

static char *jyt_fast_read_fd_bytes(int fd, const struct stat *st, size_t *size_out) {
  if (st->st_size < 0 || (uintmax_t)st->st_size > (uintmax_t)(SIZE_MAX - 1U)) return NULL;
  size_t expected = (size_t)st->st_size, total = 0;
  char *data = malloc(expected + 1U);
  if (data == NULL) return NULL;
  while (total < expected) {
    ssize_t got = read(fd, data + total, expected - total);
    if (got == 0) break;
    if (got < 0) { if (errno == EINTR) continue; free(data); return NULL; }
    total += (size_t)got;
  }
  if (total != expected) { free(data); return NULL; }
  data[total] = '\0';
  if (size_out != NULL) *size_out = total;
  return data;
}
#endif

/* ★ THE FILE IDENTITY CACHE: fallback for files still inside the 2-second racy window when the receipt was written.
 * Once `stamp->changed_sec + 2 <= receipt_written_sec`, warm runs verify `(device, inode, size, mode, mtime, ctime)`
 * directly from the inline `hey-run-source-index-v9` receipt in memory without opening any `file-identity` entry. */
typedef struct {
  long long device;
  long long inode;
  long long size;
  long long mode;
  long long modified_sec;
  long long modified_nsec;
  long long changed_sec;
  long long changed_nsec;
} JytFastFileIdentity;

static long long jyt_fast_stat_sub_ns(const struct stat *info) {
#if defined(__APPLE__)
  return (long long)info->st_mtimespec.tv_nsec;
#elif defined(_WIN32)
  (void)info;
  return 0;
#elif defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200809L
  return (long long)info->st_mtim.tv_nsec;
#else
  (void)info;
  return 0;
#endif
}

static long long jyt_fast_stat_changed_sec(const struct stat *info) {
#if defined(__APPLE__)
  return (long long)info->st_ctimespec.tv_sec;
#elif defined(_WIN32)
  return (long long)info->st_ctime;
#elif defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200809L
  return (long long)info->st_ctim.tv_sec;
#else
  return (long long)info->st_ctime;
#endif
}

static long long jyt_fast_stat_changed_sub_ns(const struct stat *info) {
#if defined(__APPLE__)
  return (long long)info->st_ctimespec.tv_nsec;
#elif defined(_WIN32)
  (void)info;
  return 0;
#elif defined(_POSIX_C_SOURCE) && _POSIX_C_SOURCE >= 200809L
  return (long long)info->st_ctim.tv_nsec;
#else
  (void)info;
  return 0;
#endif
}

static void jyt_fast_identity_of(const struct stat *info, JytFastFileIdentity *identity) {
  identity->device = (long long)(long)info->st_dev;
  identity->inode = (long long)(long)info->st_ino;
  identity->size = (long long)info->st_size;
  identity->mode = (long long)(info->st_mode & 07777);
  identity->modified_sec = (long long)info->st_mtime;
  identity->modified_nsec = jyt_fast_stat_sub_ns(info);
  identity->changed_sec = jyt_fast_stat_changed_sec(info);
  identity->changed_nsec = jyt_fast_stat_changed_sub_ns(info);
}

static bool jyt_fast_identity_equal(const JytFastFileIdentity *left, const JytFastFileIdentity *right) {
  return memcmp(left, right, sizeof(*left)) == 0;
}

static int jyt_fast_identity_prefix(const JytFastFileIdentity *identity, char *buffer, size_t size) {
  return snprintf(buffer, size, "hey-file-identity-v2 %lld %lld %lld %lld %lld %lld %lld %lld ",
                  identity->device, identity->inode, identity->size, identity->mode,
                  identity->modified_sec, identity->modified_nsec, identity->changed_sec, identity->changed_nsec);
}

#ifndef _WIN32
static JytFastCacheResult jyt_fast_open_identity_dir(bool create_if_missing, int *dir_fd_out) {
  *dir_fd_out = -1;
  const char *override = getenv("JYT_SOURCE_INDEX_CACHE_DIR");
  int index_fd = -1;
  char *index_path = NULL;
  if (override != NULL && override[0] != '\0') {
    index_path = jyt_driver_strdup(override);
    JytFastCacheResult r = jyt_fast_open_safe_dir_root(index_path, &index_fd);
    if (r != JYT_FAST_CACHE_OK) {
      free(index_path);
      return r;
    }
  } else {
    char *home = jyt_fast_cache_home();
    if (home == NULL) {
      return JYT_FAST_CACHE_MISSING;
    }
    int home_fd = -1;
    JytFastCacheResult hr = jyt_fast_open_safe_dir_root(home, &home_fd);
    if (hr != JYT_FAST_CACHE_OK) {
      free(home);
      return hr;
    }
    index_path = jyt_driver_join(home, "source-index");
    JytFastCacheResult ir = jyt_fast_open_safe_subdir(home_fd, home, "source-index", &index_fd);
    close(home_fd);
    free(home);
    if (ir != JYT_FAST_CACHE_OK) {
      free(index_path);
      return ir;
    }
  }
  if (create_if_missing) {
    if (mkdirat(index_fd, "file-identity", 0700) != 0 && errno != EEXIST) {
      close(index_fd);
      free(index_path);
      return JYT_FAST_CACHE_MISSING;
    }
  }
  int id_fd = -1;
  JytFastCacheResult res = jyt_fast_open_safe_subdir(index_fd, index_path, "file-identity", &id_fd);
  close(index_fd);
  free(index_path);
  if (res == JYT_FAST_CACHE_OK) {
    *dir_fd_out = id_fd;
  }
  return res;
}

static bool jyt_fast_identity_lookup(const char *path, const JytFastFileIdentity *identity, char output[65]) {
  char name_digest[65];
  jyt_sha256_text_hex(path, name_digest);
  char name[33];
  snprintf(name, sizeof(name), "%.32s", name_digest);
  int dir_fd = -1;
  JytFastCacheResult dr = jyt_fast_open_identity_dir(false, &dir_fd);
  if (dr == JYT_FAST_CACHE_UNSAFE) {
    _exit(70);
  }
  if (dr != JYT_FAST_CACHE_OK) {
    return false;
  }
  struct stat st;
  int fd = -1;
  JytFastCacheResult fr = jyt_fast_open_safe_regfile(dir_fd, "file-identity", name, &st, &fd);
  close(dir_fd);
  if (fr == JYT_FAST_CACHE_UNSAFE) {
    _exit(70);
  }
  if (fr != JYT_FAST_CACHE_OK) {
    return false;
  }
  char prefix[256];
  int prefix_size = jyt_fast_identity_prefix(identity, prefix, sizeof(prefix));
  if (prefix_size <= 0 || (size_t)prefix_size >= sizeof(prefix)) {
    close(fd);
    return false;
  }
  size_t size = 0;
  char *record = jyt_fast_read_fd_bytes(fd, &st, &size);
  close(fd);
  if (record == NULL) {
    return false;
  }
  size_t path_size = strlen(path);
  bool hit = size == (size_t)prefix_size + 64U + 1U + path_size + 1U &&
             memcmp(record, prefix, (size_t)prefix_size) == 0 &&
             record[prefix_size + 64] == ' ' &&
             memcmp(record + prefix_size + 65, path, path_size) == 0 &&
             record[size - 1U] == '\n';
  for (int index = 0; hit && index < 64; index++) {
    char digit = record[prefix_size + index];
    hit = (digit >= '0' && digit <= '9') || (digit >= 'a' && digit <= 'f');
  }
  if (hit) {
    memcpy(output, record + prefix_size, 64U);
    output[64] = '\0';
  }
  free(record);
  return hit;
}

static void jyt_fast_identity_record(const char *path, const JytFastFileIdentity *identity, const char digest[65]) {
  char name_digest[65];
  jyt_sha256_text_hex(path, name_digest);
  char name[33];
  snprintf(name, sizeof(name), "%.32s", name_digest);
  char prefix[256];
  int prefix_size = jyt_fast_identity_prefix(identity, prefix, sizeof(prefix));
  if (prefix_size <= 0 || (size_t)prefix_size >= sizeof(prefix)) {
    return;
  }
  int dir_fd = -1;
  JytFastCacheResult dr = jyt_fast_open_identity_dir(true, &dir_fd);
  if (dr == JYT_FAST_CACHE_UNSAFE) {
    _exit(70);
  }
  if (dr != JYT_FAST_CACHE_OK) {
    return;
  }
  struct timespec now;
  clock_gettime(CLOCK_REALTIME, &now);
  char tmp_name[96];
  snprintf(tmp_name, sizeof(tmp_name), ".%s.tmp.%ld.%ld", name, (long)getpid(), (long)now.tv_nsec);
  int fd = openat(dir_fd, tmp_name, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
  if (fd < 0) {
    close(dir_fd);
    return;
  }
  FILE *file = fdopen(fd, "wb");
  if (file == NULL) {
    close(fd);
    unlinkat(dir_fd, tmp_name, 0);
    close(dir_fd);
    return;
  }
  bool ok = fprintf(file, "%s%s %s\n", prefix, digest, path) > 0;
  ok = fclose(file) == 0 && ok;
  struct stat existing_st;
  if (ok && fstatat(dir_fd, name, &existing_st, AT_SYMLINK_NOFOLLOW) == 0) {
    if (!jyt_fast_stat_safe(&existing_st, name, false)) {
      unlinkat(dir_fd, tmp_name, 0);
      close(dir_fd);
      _exit(70);
    }
  }
  if (!ok || renameat(dir_fd, tmp_name, dir_fd, name) != 0) {
    unlinkat(dir_fd, tmp_name, 0);
  }
  close(dir_fd);
}
#endif

/* The content hash of the regular file at `path`, whose current stat is `info`. */
static bool jyt_fast_file_digest(const char *path, const struct stat *info, char output[65]) {
  JytFastFileIdentity identity;
  jyt_fast_identity_of(info, &identity);
#ifndef _WIN32
  if (jyt_fast_identity_lookup(path, &identity, output)) {
    if (jyt_fast_trace_enabled()) {
      fprintf(stderr, "hey-run: identity=cached path=%s\n", path);
    }
    return true;
  }
#endif
  time_t started = time(NULL);
  if (!jyt_sha256_file_hex(path, output)) {
    return false;
  }
  if (jyt_fast_trace_enabled()) {
    fprintf(stderr, "hey-run: identity=hashed path=%s\n", path);
  }
#ifndef _WIN32
  struct stat after;
  JytFastFileIdentity after_identity;
  if (lstat(path, &after) == 0) {
    jyt_fast_identity_of(&after, &after_identity);
    if (jyt_fast_identity_equal(&identity, &after_identity) && identity.changed_sec + 2 <= (long long)started) {
      jyt_fast_identity_record(path, &identity, output);
    }
  }
#else
  (void)started;
  (void)jyt_fast_identity_equal;
  (void)jyt_fast_identity_prefix;
#endif
  return true;
}

static void jyt_fast_stamp_release(JytFastStamp *stamp) {
  free(stamp->path);
  free(stamp->type);
  free(stamp->sha256);
  stamp->path = NULL;
  stamp->type = NULL;
  stamp->sha256 = NULL;
}

static bool jyt_fast_parse_stamp(const char *start, const char *end, JytFastStamp *stamp) {
  memset(stamp, 0, sizeof(*stamp));
  if (!jyt_driver_json_boolean_field(start, end, "exists", &stamp->exists) ||
      !jyt_driver_json_integer_field(start, end, "mode", &stamp->mode) ||
      !jyt_driver_json_integer_field(start, end, "modified_sec", &stamp->modified_sec) ||
      !jyt_driver_json_integer_field(start, end, "modified_sub_ns", &stamp->modified_sub_ns) ||
      !jyt_driver_json_integer_field(start, end, "size", &stamp->size)) {
    return false;
  }
  if (jyt_driver_json_integer_field(start, end, "device", &stamp->device) &&
      jyt_driver_json_integer_field(start, end, "inode", &stamp->inode) &&
      jyt_driver_json_integer_field(start, end, "changed_sec", &stamp->changed_sec) &&
      jyt_driver_json_integer_field(start, end, "changed_sub_ns", &stamp->changed_sub_ns)) {
    stamp->has_identity = true;
  }
  stamp->path = jyt_driver_json_string_field(start, end, "path");
  stamp->type = jyt_driver_json_string_field(start, end, "type");
  stamp->sha256 = jyt_driver_json_string_field(start, end, "sha256");
  if (stamp->path == NULL || stamp->type == NULL || stamp->sha256 == NULL) {
    jyt_fast_stamp_release(stamp);
    return false;
  }
  return true;
}

static bool jyt_fast_stamp_matches(const JytFastStamp *stamp, long long receipt_written_sec) {
  struct stat info;
#ifdef _WIN32
  bool exists = stat(stamp->path, &info) == 0;
#else
  bool exists = lstat(stamp->path, &info) == 0;
#endif
  if (exists != stamp->exists) {
    return false;
  }
  if (!exists) {
    return true;
  }
  const char *type = "other";
  if (S_ISREG(info.st_mode)) {
    type = "file";
  } else if (S_ISDIR(info.st_mode)) {
    type = "directory";
#ifndef _WIN32
  } else if (S_ISLNK(info.st_mode)) {
    type = "symlink";
#endif
  }
  if (strcmp(type, stamp->type) != 0) {
    return false;
  }
  if ((long long)(info.st_mode & 07777) != stamp->mode ||
      (long long)info.st_size != stamp->size ||
      (long long)info.st_mtime != stamp->modified_sec ||
      jyt_fast_stat_sub_ns(&info) != stamp->modified_sub_ns) {
    return false;
  }
  if (S_ISREG(info.st_mode)) {
    if (stamp->has_identity &&
        (stamp->device != 0 || stamp->inode != 0) &&
        receipt_written_sec > 0 &&
        stamp->changed_sec + 2 <= receipt_written_sec &&
        (long long)(long)info.st_dev == stamp->device &&
        (long long)(long)info.st_ino == stamp->inode &&
        jyt_fast_stat_changed_sec(&info) == stamp->changed_sec &&
        jyt_fast_stat_changed_sub_ns(&info) == stamp->changed_sub_ns) {
      return true;
    }
    char digest[65];
    if (!jyt_fast_file_digest(stamp->path, &info, digest) || strcmp(digest, stamp->sha256) != 0) {
      return false;
    }
  }
  return true;
}
static bool jyt_fast_stamp_array_matches(const char *json, const char *end, const char *name, long long receipt_written_sec) {
  const char *array_end = NULL;
  const char *cursor = jyt_driver_json_array(json, end, name, &array_end);
  if (cursor == NULL) {
    return false;
  }
  while (true) {
    cursor = jyt_driver_skip_space(cursor, array_end);
    if (cursor >= array_end) {
      return true;
    }
    if (*cursor == ',') {
      cursor++;
      continue;
    }
    if (*cursor != '{') {
      return false;
    }
    const char *object_end = jyt_driver_json_object_end(cursor, array_end);
    if (object_end == NULL) {
      return false;
    }
    JytFastStamp stamp;
    if (!jyt_fast_parse_stamp(cursor, object_end, &stamp)) {
      return false;
    }
    bool matches = jyt_fast_stamp_matches(&stamp, receipt_written_sec);
    jyt_fast_stamp_release(&stamp);
    if (!matches) {
      return false;
    }
    cursor = object_end;
  }
}

static bool jyt_fast_allowed_selection_var(const char *name) {
  if (name == NULL) {
    return false;
  }
  return strncmp(name, "JYT_", 4) == 0 || strcmp(name, "CC") == 0 || strcmp(name, "CLANG") == 0;
}

static bool jyt_fast_execution_context_matches(const char *json, const char *end, const char *root) {
  bool requires_live_admission = true;
  if (!jyt_driver_json_boolean_field(json, end, "compiler_requires_live_admission", &requires_live_admission) || requires_live_admission)
    return false; /* The full launcher delegates that admission to its owner. */
  char *held_root = jyt_driver_json_string_field(json, end, "compiler_root");
  char *held_cwd = jyt_driver_json_string_field(json, end, "compiler_cwd");
  char cwd[PATH_MAX];
#ifdef _WIN32
  bool got_cwd = _getcwd(cwd, sizeof cwd) != NULL;
#else
  bool got_cwd = getcwd(cwd, sizeof cwd) != NULL;
#endif
  bool okay = held_root && held_cwd && !strcmp(held_root, root) && got_cwd && !strcmp(held_cwd, cwd);
  free(held_root); free(held_cwd);
  if (!okay) return false;
  const char *array_end = NULL;
  const char *cursor = jyt_driver_json_array(json, end, "compiler_selection", &array_end);
  if (!cursor) return false;
  size_t selection_count = 0;
  while ((cursor = jyt_driver_skip_space(cursor, array_end)) < array_end) {
    if (*cursor == ',') { cursor++; continue; }
    if (*cursor != '{') return false;
    const char *object_end = jyt_driver_json_object_end(cursor, array_end);
    if (!object_end) return false;
    char *name = jyt_driver_json_string_field(cursor, object_end, "name");
    char *held = jyt_driver_json_string_field(cursor, object_end, "value");
    const char *actual = name ? getenv(name) : NULL;
    okay = name && held && jyt_fast_allowed_selection_var(name) && !strcmp(held, actual ? actual : "");
    free(name); free(held);
    if (!okay) return false;
    selection_count++; cursor = object_end;
  }
  if (!selection_count) return false;
  cursor = jyt_driver_json_array(json, end, "compiler_directories", &array_end);
  if (!cursor) return false;
  while ((cursor = jyt_driver_skip_space(cursor, array_end)) < array_end) {
    if (*cursor == ',') { cursor++; continue; }
    if (*cursor != '{') return false;
    const char *object_end = jyt_driver_json_object_end(cursor, array_end);
    if (!object_end) return false;
    char *path = jyt_driver_json_string_field(cursor, object_end, "path");
    char *held = jyt_driver_json_string_field(cursor, object_end, "sha256");
    char current[65];
    /* Directory timestamps cannot attest membership: an added provider whose
     * parent mtime was restored must still withdraw a source-loaded warm hit. */
    okay = path && held && jyt_input_directory_digest(path, current, NULL, NULL) && !strcmp(held, current);
    free(path); free(held);
    if (!okay) return false;
    cursor = object_end;
  }
  return true;
}

static char *jyt_fast_stdlib_root(const char *root) {
  const char *explicit_stdlib = getenv("JYT_STDLIB_PATH");
  if (explicit_stdlib != NULL && explicit_stdlib[0] != '\0') {
    return jyt_driver_strdup(explicit_stdlib);
  }
  return jyt_driver_join(root, "stdlib");
}

static bool jyt_fast_index_filename(const char *source, const char *compiler, const char *stdlib_root, char filename[30]) {
  size_t identity_size = strlen(source) + 1U + strlen(compiler) + 1U + strlen(stdlib_root) + 1U;
  char *identity = malloc(identity_size);
  if (identity == NULL) {
    return false;
  }
  snprintf(identity, identity_size, "%s\n%s\n%s", source, compiler, stdlib_root);
  char digest[65];
  jyt_sha256_text_hex(identity, digest);
  free(identity);
  snprintf(filename, 30U, "%.24s.json", digest);
  return true;
}

#ifndef _WIN32
static bool jyt_fast_verify_program_fd(int prog_fd, const struct stat *prog_st, const char *program_path,
                                       const char *json, const char *json_end) {
  const char *pstamp_end = NULL;
  const char *pstamp_obj = jyt_driver_json_object_field(json, json_end, "program_stamp", &pstamp_end);
  if (pstamp_obj == NULL) {
    return false;
  }
  JytFastStamp pstamp;
  if (!jyt_fast_parse_stamp(pstamp_obj, pstamp_end, &pstamp)) {
    return false;
  }
  bool ok = pstamp.exists &&
            strcmp(pstamp.type, "file") == 0 &&
            strcmp(pstamp.path, program_path) == 0 &&
            strlen(pstamp.sha256) == 64U &&
            (prog_st->st_mode & S_IXUSR) != 0 &&
            (long long)(prog_st->st_mode & 07777) == pstamp.mode &&
            (long long)prog_st->st_size == pstamp.size &&
            (long long)prog_st->st_mtime == pstamp.modified_sec &&
            jyt_fast_stat_sub_ns(prog_st) == pstamp.modified_sub_ns;
  if (ok) {
    long long cur_dev = (long long)(long)prog_st->st_dev;
    long long cur_ino = (long long)(long)prog_st->st_ino;
    long long cur_csec = jyt_fast_stat_changed_sec(prog_st);
    long long cur_cnsec = jyt_fast_stat_changed_sub_ns(prog_st);
    bool coarse_racy = cur_cnsec == 0 && pstamp.changed_sub_ns == 0 && (long long)time(NULL) < pstamp.changed_sec + 2;
    bool need_rehash = !pstamp.has_identity ||
                       (pstamp.device == 0 && pstamp.inode == 0) ||
                       cur_dev != pstamp.device ||
                       cur_ino != pstamp.inode ||
                       cur_csec != pstamp.changed_sec ||
                       cur_cnsec != pstamp.changed_sub_ns ||
                       coarse_racy;
    if (need_rehash) {
      char actual_sha[65];
      ok = jyt_sha256_fd_hex(prog_fd, actual_sha) && strcmp(actual_sha, pstamp.sha256) == 0;
    }
  }
  if (!ok) {
    jyt_fast_trace("index_reason=program_stamp");
  }
  jyt_fast_stamp_release(&pstamp);
  return ok;
}

static char *jyt_fast_backend_from_dir(int unit_dir_fd, const char *unit_dir) {
  struct stat st;
  int fd = -1;
  JytFastCacheResult r = jyt_fast_open_safe_regfile(unit_dir_fd, unit_dir, "backend.txt", &st, &fd);
  if (r == JYT_FAST_CACHE_UNSAFE) {
    _exit(70);
  }
  if (r != JYT_FAST_CACHE_OK) {
    return jyt_driver_strdup("unknown");
  }
  size_t size = 0;
  char *value = jyt_fast_read_fd_bytes(fd, &st, &size);
  close(fd);
  if (value == NULL) {
    return jyt_driver_strdup("unknown");
  }
  while (size > 0 && (value[size - 1] == '\n' || value[size - 1] == '\r' || value[size - 1] == ' ' || value[size - 1] == '\t')) {
    value[--size] = '\0';
  }
  return value;
}
#endif

static bool jyt_fast_export_root(const char *root) {
#ifdef _WIN32
  if (_putenv_s("JYT_ROOT", root) != 0) {
    return false;
  }
  char *stdlib = jyt_driver_join(root, "stdlib");
  if (stdlib == NULL) {
    return false;
  }
  bool ok = _putenv_s("JYT_STDLIB_PATH", stdlib) == 0;
  free(stdlib);
  return ok;
#else
  if (setenv("JYT_ROOT", root, 1) != 0) {
    return false;
  }
  char *stdlib = jyt_driver_join(root, "stdlib");
  if (stdlib == NULL) {
    return false;
  }
  bool ok = setenv("JYT_STDLIB_PATH", stdlib, 1) == 0;
  free(stdlib);
  return ok;
#endif
}

static bool jyt_fast_export_script_path(const char *source) {
  if (source == NULL || source[0] == '\0') {
    return true;
  }
#ifdef _WIN32
  return _putenv_s("JYT_SCRIPT_PATH", source) == 0;
#else
  return setenv("JYT_SCRIPT_PATH", source, 1) == 0;
#endif
}

static bool jyt_fast_validate_index_json(const char *json, const char *json_end, const char *source, const char *root, char **key_out) {
  *key_out = NULL;
  char *kind = jyt_driver_json_string_field(json, json_end, "kind");
  char *version = jyt_driver_json_string_field(json, json_end, "version");
  char *indexed_source = jyt_driver_json_string_field(json, json_end, "source");
  char *request_identity = jyt_driver_json_string_field(json, json_end, "request_identity");
  char *mode = jyt_driver_json_string_field(json, json_end, "request_mode");
  char *key = jyt_driver_json_string_field(json, json_end, "key");
  char *authority_digest = jyt_driver_json_string_field(json, json_end, "compiler_authority_digest");
  long long receipt_written_sec = 0;
  bool has_receipt_sec = jyt_driver_json_integer_field(json, json_end, "receipt_written_sec", &receipt_written_sec);
  const char *expected_mode = getenv("JYT_RUN_MODE");
  if (expected_mode == NULL || expected_mode[0] == '\0') expected_mode = "script";
  char *expected_ver = jyt_driver_read_version(root);
  bool valid = kind != NULL && strcmp(kind, "hey-run-source-index-v9") == 0 &&
               version != NULL && expected_ver != NULL && strcmp(version, expected_ver) == 0 &&
               indexed_source != NULL && strcmp(indexed_source, source) == 0 &&
               request_identity != NULL && strlen(request_identity) == 64U &&
               mode != NULL && strcmp(mode, expected_mode) == 0 &&
               key != NULL && strlen(key) >= 24U &&
               has_receipt_sec && receipt_written_sec > 0 &&
               jyt_driver_json_has_object(json, json_end, "compiler_authority") &&
               jyt_driver_json_has_object(json, json_end, "program_stamp") &&
               authority_digest != NULL && strlen(authority_digest) == 64U &&
               jyt_fast_execution_context_matches(json, json_end, root) &&
               jyt_fast_stamp_array_matches(json, json_end, "dependencies", receipt_written_sec) &&
               jyt_fast_stamp_array_matches(json, json_end, "compiler_files", receipt_written_sec);
  free(expected_ver);
  if (!valid && jyt_fast_trace_enabled()) {
    fprintf(stderr, "hey-run: index=miss kind=%s version=%s source_match=%s mode=%s expected_mode=%s\n",
            kind ? kind : "<missing>", version ? version : "<missing>",
            (indexed_source && strcmp(indexed_source, source) == 0) ? "true" : "false",
            mode ? mode : "<missing>", expected_mode);
  }
  free(kind); free(version); free(indexed_source); free(request_identity); free(mode); free(authority_digest);
  if (!valid) { free(key); return false; }
  *key_out = key;
  return true;
}

static bool jyt_fast_try_cached(int argc, char **argv, int script_arg_index, const char *root) {
  if (script_arg_index < 1 || script_arg_index >= argc) return false;
#ifdef _WIN32
  char *index_root = jyt_fast_cache_dir("JYT_SOURCE_INDEX_CACHE_DIR", "source-index");
  char *run_root = jyt_fast_cache_dir("JYT_RUN_CACHE_DIR", "run");
  char *source = jyt_fast_absolute_source(argv[script_arg_index]);
  char *compiler = jyt_fast_compiler(root);
  char *stdlib_root = jyt_fast_stdlib_root(root);
  char index_name[30];
  if (!index_root || !run_root || !source || !compiler || !stdlib_root || !jyt_fast_index_filename(source, compiler, stdlib_root, index_name)) {
    free(index_root); free(run_root); free(source); free(compiler); free(stdlib_root); return false;
  }
  free(compiler);
  free(stdlib_root);
  char *index_path = jyt_driver_join(index_root, index_name);
  free(index_root);
  size_t json_size = 0;
  char *json = index_path ? jyt_os_read_file(index_path, &json_size) : NULL;
  free(index_path);
  if (!json) { free(run_root); free(source); return false; }
  const char *json_end = json + json_size;
  char *key = NULL;
  if (!jyt_fast_validate_index_json(json, json_end, source, root, &key)) {
    free(source); free(run_root); free(json); return false;
  }
  char unit_name[25];
  memcpy(unit_name, key, 24U); unit_name[24] = '\0';
  char *unit_dir = jyt_driver_join(run_root, unit_name);
  free(run_root); free(key);
  char *program = unit_dir ? jyt_driver_join(unit_dir, "program") : NULL;
  char *diag_path = unit_dir ? jyt_driver_join(unit_dir, "diagnostics.txt") : NULL;
  char *exp_path = unit_dir ? jyt_driver_join(unit_dir, "expectations.json") : NULL;
  free(unit_dir);
  bool has_exp = exp_path && jyt_fast_file_exists(exp_path);
  free(exp_path);
  size_t diag_size = 0;
  char *diag = diag_path ? jyt_os_read_file(diag_path, &diag_size) : NULL;
  free(diag_path);
  const char *pstamp_end = NULL;
  const char *pstamp_obj = jyt_driver_json_object_field(json, json_end, "program_stamp", &pstamp_end);
  JytFastStamp pstamp;
  bool prog_ok = program && diag && has_exp && pstamp_obj && jyt_fast_parse_stamp(pstamp_obj, pstamp_end, &pstamp);
  if (prog_ok) {
    char actual_sha[65];
    prog_ok = pstamp.exists && strcmp(pstamp.path, program) == 0 && jyt_sha256_file_hex(program, actual_sha) && strcmp(actual_sha, pstamp.sha256) == 0;
    jyt_fast_stamp_release(&pstamp);
  }
  free(json);
  if (!prog_ok || !jyt_fast_export_root(root) || !jyt_fast_export_script_path(source)) {
    free(source); free(diag); free(program); return false;
  }
  free(source);
  int app_count = argc - script_arg_index;
  char **app_argv = calloc((size_t)app_count + 1U, sizeof(char *));
  if (!app_argv) { free(diag); free(program); return false; }
  app_argv[0] = program;
  for (int i = script_arg_index + 1; i < argc; i++) app_argv[i - script_arg_index] = argv[i];
  if (diag_size > 0) { fwrite(diag, 1, diag_size, stderr); fflush(stderr); }
  free(diag);
  (void)jyt_os_exec_replace(program, app_argv);
  free(app_argv); free(program);
  return false;
#else
  const char *ch_ov = getenv("JYT_CACHE_HOME");
  const char *idx_ov = getenv("JYT_SOURCE_INDEX_CACHE_DIR");
  const char *run_ov = getenv("JYT_RUN_CACHE_DIR");
  bool use_idx_ov = idx_ov && idx_ov[0] != '\0';
  bool use_run_ov = run_ov && run_ov[0] != '\0';
  char *cache_home = NULL;
  int cache_home_fd = -1;
  if ((ch_ov && ch_ov[0] != '\0') || !use_idx_ov || !use_run_ov) {
    cache_home = jyt_fast_cache_home();
    if (!cache_home) return false;
    if (jyt_fast_open_safe_dir_root(cache_home, &cache_home_fd) == JYT_FAST_CACHE_UNSAFE) { free(cache_home); _exit(70); }
  }
  char *index_root = jyt_fast_cache_dir("JYT_SOURCE_INDEX_CACHE_DIR", "source-index");
  char *run_root = jyt_fast_cache_dir("JYT_RUN_CACHE_DIR", "run");
  if (!index_root || !run_root) {
    if (cache_home_fd >= 0) close(cache_home_fd);
    free(cache_home); free(index_root); free(run_root); return false;
  }
  int index_dir_fd = -1, run_dir_fd = -1;
  JytFastCacheResult ir = use_idx_ov ? jyt_fast_open_safe_dir_root(index_root, &index_dir_fd) : jyt_fast_open_safe_subdir(cache_home_fd, cache_home, "source-index", &index_dir_fd);
  if (ir == JYT_FAST_CACHE_UNSAFE) { if (cache_home_fd >= 0) close(cache_home_fd); free(cache_home); free(index_root); free(run_root); _exit(70); }
  JytFastCacheResult rr = use_run_ov ? jyt_fast_open_safe_dir_root(run_root, &run_dir_fd) : jyt_fast_open_safe_subdir(cache_home_fd, cache_home, "run", &run_dir_fd);
  if (cache_home_fd >= 0) close(cache_home_fd);
  free(cache_home);
  if (rr == JYT_FAST_CACHE_UNSAFE) { if (index_dir_fd >= 0) close(index_dir_fd); free(index_root); free(run_root); _exit(70); }
  if (ir != JYT_FAST_CACHE_OK || rr != JYT_FAST_CACHE_OK) {
    if (index_dir_fd >= 0) close(index_dir_fd);
    if (run_dir_fd >= 0) close(run_dir_fd);
    free(index_root); free(run_root); return false;
  }
  char *source = jyt_fast_absolute_source(argv[script_arg_index]);
  char *compiler = jyt_fast_compiler(root);
  char *stdlib_root = jyt_fast_stdlib_root(root);
  char index_name[30];
  if (!source || !compiler || !stdlib_root || !jyt_fast_index_filename(source, compiler, stdlib_root, index_name)) {
    close(index_dir_fd); close(run_dir_fd); free(index_root); free(run_root); free(source); free(compiler); free(stdlib_root); return false;
  }
  free(compiler);
  free(stdlib_root);
  struct stat index_st; int index_fd = -1;
  JytFastCacheResult idx_res = jyt_fast_open_safe_regfile(index_dir_fd, index_root, index_name, &index_st, &index_fd);
  close(index_dir_fd); free(index_root);
  if (idx_res == JYT_FAST_CACHE_UNSAFE) { close(run_dir_fd); free(run_root); free(source); _exit(70); }
  if (idx_res != JYT_FAST_CACHE_OK) { close(run_dir_fd); free(run_root); free(source); return false; }
  size_t json_size = 0;
  char *json = jyt_fast_read_fd_bytes(index_fd, &index_st, &json_size);
  close(index_fd);
  if (!json) { close(run_dir_fd); free(run_root); free(source); return false; }
  const char *json_end = json + json_size;
  char *key = NULL;
  if (!jyt_fast_validate_index_json(json, json_end, source, root, &key)) {
    close(run_dir_fd); free(run_root); free(source); free(json); return false;
  }
  char unit_name[25];
  memcpy(unit_name, key, 24U); unit_name[24] = '\0';
  for (size_t i = 0; i < 24U; i++) {
    char c = unit_name[i];
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) {
      close(run_dir_fd); free(run_root); free(source); free(key); free(json); return false;
    }
  }
  char *unit_dir = jyt_driver_join(run_root, unit_name);
  char *program = unit_dir ? jyt_driver_join(unit_dir, "program") : NULL;
  int unit_dir_fd = -1;
  JytFastCacheResult ur = jyt_fast_open_safe_subdir(run_dir_fd, run_root, unit_name, &unit_dir_fd);
  close(run_dir_fd); free(run_root);
  if (ur == JYT_FAST_CACHE_UNSAFE) { free(source); free(unit_dir); free(program); free(key); free(json); _exit(70); }
  if (ur != JYT_FAST_CACHE_OK || !program) {
    if (unit_dir_fd >= 0) close(unit_dir_fd);
    free(source); free(unit_dir); free(program); free(key); free(json); return false;
  }
  struct stat exp_st, diag_st, prog_st;
  int exp_fd = -1, diag_fd = -1, prog_fd = -1;
  JytFastCacheResult exp_res = jyt_fast_open_safe_regfile(unit_dir_fd, unit_dir, "expectations.json", &exp_st, &exp_fd);
  if (exp_fd >= 0) close(exp_fd);
  if (exp_res == JYT_FAST_CACHE_UNSAFE) { close(unit_dir_fd); free(source); free(unit_dir); free(program); free(key); free(json); _exit(70); }
  if (exp_res != JYT_FAST_CACHE_OK) { close(unit_dir_fd); free(source); free(unit_dir); free(program); free(key); free(json); return false; }
  JytFastCacheResult diag_res = jyt_fast_open_safe_regfile(unit_dir_fd, unit_dir, "diagnostics.txt", &diag_st, &diag_fd);
  if (diag_res == JYT_FAST_CACHE_UNSAFE) { close(unit_dir_fd); free(source); free(unit_dir); free(program); free(key); free(json); _exit(70); }
  if (diag_res != JYT_FAST_CACHE_OK) { close(unit_dir_fd); free(source); free(unit_dir); free(program); free(key); free(json); return false; }
  size_t diag_size = 0;
  char *diag = jyt_fast_read_fd_bytes(diag_fd, &diag_st, &diag_size);
  close(diag_fd);
  JytFastCacheResult prog_res = jyt_fast_open_safe_regfile(unit_dir_fd, unit_dir, "program", &prog_st, &prog_fd);
  if (prog_res == JYT_FAST_CACHE_UNSAFE) { close(unit_dir_fd); free(source); free(diag); free(unit_dir); free(program); free(key); free(json); _exit(70); }
  if (prog_res != JYT_FAST_CACHE_OK || !diag || !jyt_fast_verify_program_fd(prog_fd, &prog_st, program, json, json_end)) {
    if (prog_fd >= 0) close(prog_fd);
    close(unit_dir_fd); free(source); free(diag); free(unit_dir); free(program); free(key); free(json); return false;
  }
  if (jyt_fast_trace_enabled()) {
    char trace[128];
    snprintf(trace, sizeof(trace), "index=hit key=%.24s", key); jyt_fast_trace(trace);
    char *backend = jyt_fast_backend_from_dir(unit_dir_fd, unit_dir);
    snprintf(trace, sizeof(trace), "cache=hit backend=%s key=%.24s", backend ? backend : "unknown", key); jyt_fast_trace(trace);
    free(backend);
  }
  close(unit_dir_fd); free(unit_dir); free(key); free(json);
  if (!jyt_fast_export_root(root) || !jyt_fast_export_script_path(source)) {
    free(source); close(prog_fd); free(diag); free(program); return false;
  }
  free(source);
  int app_count = argc - script_arg_index;
  char **app_argv = calloc((size_t)app_count + 1U, sizeof(char *));
  if (!app_argv) { close(prog_fd); free(diag); free(program); return false; }
  app_argv[0] = program;
  for (int i = script_arg_index + 1; i < argc; i++) app_argv[i - script_arg_index] = argv[i];
  if (diag_size > 0) { fwrite(diag, 1, diag_size, stderr); fflush(stderr); }
  free(diag);
#if defined(__linux__)
  unsigned char magic[2] = {0, 0};
  if (pread(prog_fd, magic, 2U, 0) == 2 && magic[0] == '#' && magic[1] == '!') (void)fcntl(prog_fd, F_SETFD, 0);
  fexecve(prog_fd, app_argv, environ);
  if (errno == ENOSYS || errno == ENOENT) { close(prog_fd); execv(program, app_argv); } else { close(prog_fd); }
#else
  close(prog_fd);
  execv(program, app_argv);
#endif
  free(app_argv); free(program);
  return false;
#endif
}

static bool jyt_fast_has_hey_shebang(const char *path) {
  FILE *fp = fopen(path, "rb");
  if (fp == NULL) {
    return false;
  }
  char prefix[32];
  size_t got = fread(prefix, 1, sizeof(prefix) - 1U, fp);
  fclose(fp);
  prefix[got] = '\0';
  return strncmp(prefix, "#!/usr/bin/env jayotee", 22U) == 0 ||
         strncmp(prefix, "#!/usr/bin/env jt", 17U) == 0 ||
         strncmp(prefix, "#!/usr/bin/env hey", 18U) == 0;
}

static bool jyt_fast_is_reserved_command(const char *word) {
  static const char *const commands[] = {
    "help", "commands", "hay", "expressions", "doc", "docs", "describe", "repl",
    "build", "test", "check", "perf", "zip", "package", "packages", "native",
    "vendor", "doc-site", "site", "tour", "challenge", "challenges", "learn",
    "learning", "playground", "rubyquiz", "windows", "mobile",
    "selfc", "toolchain", "link-ll", "phase", "phases", "verify",
    "rebuild", "clean", "cache", "install", "calibrate", "advise", "version", "build-self", NULL
  };
  for (size_t i = 0; commands[i] != NULL; i++) {
    if (strcmp(word, commands[i]) == 0) {
      return true;
    }
  }
  return false;
}

static bool jyt_fast_is_source_file(const char *path) {
  if (path == NULL || path[0] == '\0') {
    return false;
  }
  struct stat info;
  if (stat(path, &info) != 0 || !S_ISREG(info.st_mode)) {
    return false;
  }
  if (jyt_fast_is_reserved_command(path) && !jyt_fast_has_hey_shebang(path)) {
    return false;
  }
  return true;
}

static int jyt_fast_script_arg_index(int argc, char **argv) {
  if (argc < 2 || argv[1] == NULL || argv[1][0] == '\0') {
    return -1;
  }
  if (strcmp(argv[1], "--") == 0) {
    if (argc < 3 || argv[2] == NULL || argv[2][0] == '\0') {
      return -1;
    }
    struct stat dash_info;
    return (stat(argv[2], &dash_info) == 0 && S_ISREG(dash_info.st_mode)) ? 2 : -1;
  }
  if (argv[1][0] == '-') {
    return -1;
  }
  return jyt_fast_is_source_file(argv[1]) ? 1 : -1;
}

static int jyt_fast_command_dispatch(int argc, char **argv, const char *root) {
  if (!jyt_fast_export_root(root)) {
    fprintf(stderr, "hey: could not export SDK root %s: %s\n", root, strerror(errno));
    return 70;
  }
  char *exe = jyt_fast_executable_path(argc > 0 ? argv[0] : "hey");
  int rc = jyt_driver_command_main(argc, argv, root, exe != NULL ? exe : "hey");
  free(exe);
  return rc;
}

static int jyt_fast_fallback(int argc, char **argv, const char *root) {
  char *launcher = jyt_fast_full_launcher(argv[0], root);
  if (launcher == NULL) {
    fprintf(stderr, "hey: full source launcher is missing under %s\n", root);
    return 70;
  }
  if (!jyt_fast_export_root(root)) {
    fprintf(stderr, "hey: could not export SDK root %s: %s\n", root, strerror(errno));
    free(launcher);
    return 70;
  }
  char **forwarded = calloc((size_t)argc + 1U, sizeof(char *));
  if (forwarded == NULL) {
    free(launcher);
    return 70;
  }
  forwarded[0] = launcher;
  for (int index = 1; index < argc; index++) {
    forwarded[index] = argv[index];
  }
  forwarded[argc] = NULL;
  (void)jyt_os_exec_replace(launcher, forwarded);
  fprintf(stderr, "hey: could not execute full source launcher %s: %s\n", launcher, strerror(errno));
  free(forwarded);
  free(launcher);
  return 70;
}

int main(int argc, char **argv) {
  bool multicall_handled = false;
  int multicall_rc = jyt_driver_multicall_dispatch(argc, argv, &multicall_handled);
  if (multicall_handled) {
    return multicall_rc;
  }
  bool used_adjacent = false;
  char *root = jyt_fast_root_select(argv[0], &used_adjacent);
  if (root == NULL) {
    fprintf(stderr, "hey: could not resolve the Hey SDK root\n");
    return 70;
  }
  if (used_adjacent) {
    (void)jyt_fast_export_root(root);
  } else {
    const char *stdlib_env = getenv("JYT_STDLIB_PATH");
    if (stdlib_env == NULL || stdlib_env[0] == '\0') {
      (void)jyt_fast_export_root(root);
    }
  }
  if (argc >= 2 && argv[1] != NULL && strcmp(argv[1], "--llvm-fragment") == 0) {
    if (argc < 3 || argv[2] == NULL || argv[2][0] == '\0') {
      fprintf(stderr, "hey: --llvm-fragment requires FILE.hey\n");
      free(root);
      return 2;
    }
    if (!jyt_fast_file_exists(argv[2])) {
      fprintf(stderr, "hey: fragment not found: %s\n", argv[2]);
      free(root);
      return 2;
    }
    jyt_os_setenv("JYT_RUN_MODE", "repl-fragment");
    if (jyt_fast_try_cached(argc, argv, 2, root)) {
      free(root);
      return 0;
    }
    int status = jyt_fast_command_dispatch(argc, argv, root);
    free(root);
    return status;
  }
  if (argc >= 2 && argv[1] != NULL &&
      (((strcmp(argv[1], "-e") == 0 || strcmp(argv[1], "--eval") == 0) && argc >= 3) ||
       strncmp(argv[1], "--eval=", 7) == 0)) {
    int status = jyt_fast_fallback(argc, argv, root);
    free(root);
    return status;
  }
  int script_arg_index = jyt_fast_script_arg_index(argc, argv);
  if (script_arg_index < 0) {
    int status = jyt_fast_command_dispatch(argc, argv, root);
    free(root);
    return status;
  }
  if (jyt_fast_try_cached(argc, argv, script_arg_index, root)) {
    free(root);
    return 0;
  }
  int status = jyt_fast_fallback(argc, argv, root);
  free(root);
  return status;
}
