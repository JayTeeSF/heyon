// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"


/* Unix epoch milliseconds, the one reading both Time.unix_ms entry points share. */
static long hey_unix_ms_now(void) {
  struct timespec ts;
  if (timespec_get(&ts, TIME_UTC) != TIME_UTC) return (long)time(NULL) * 1000L;
  unsigned long long millis = (unsigned long long)ts.tv_sec * 1000ULL + (unsigned long long)ts.tv_nsec / 1000000ULL;
  return (long)millis;
}

static pthread_once_t hey_process_sigchld_once = PTHREAD_ONCE_INIT;

/* Inherited SIGCHLD-ignore/SA_NOCLDWAIT auto-reaping makes waitpid report ECHILD, so normalize only those dispositions and keep explicit handlers */
static void hey_process_normalize_sigchld_once(void) {
#if !defined(_WIN32)
  struct sigaction current;
  if (sigaction(SIGCHLD, NULL, &current) != 0) return;
  int auto_reap = current.sa_handler == SIG_IGN;
#if defined(SA_NOCLDWAIT)
  auto_reap = auto_reap || (current.sa_flags & SA_NOCLDWAIT) != 0;
#endif
  if (!auto_reap) return;

  struct sigaction waitable;
  memset(&waitable, 0, sizeof(waitable));
  waitable.sa_handler = SIG_DFL;
  sigemptyset(&waitable.sa_mask);
  (void)sigaction(SIGCHLD, &waitable, NULL);
#endif
}

void hey_runtime_require_waitable_children(void) {
  (void)pthread_once(&hey_process_sigchld_once, hey_process_normalize_sigchld_once);
}

static void hey_command_free_argv(char **argv) {
  if (!argv) return;
  for (int i = 0; argv[i]; ++i) free(argv[i]);
  free(argv);
}

#if !defined(HEY_RUNTIME_NO_PROCESS_SPAWN)
static int hey_buffer_append_bytes(char **buffer, size_t *length, const char *chunk, size_t n) {
  char *next = (char *)realloc(*buffer, *length + n + 1);
  if (!next) {
    free(*buffer);
    *buffer = NULL;
    *length = 0;
    return 0;
  }
  *buffer = next;
  memcpy(*buffer + *length, chunk, n);
  *length += n;
  (*buffer)[*length] = '\0';
  return 1;
}
#endif /* !HEY_RUNTIME_NO_PROCESS_SPAWN */

/* command(text) / Process.shell(text) always runs the text through the system shell
 * (/bin/sh -c on POSIX, cmd /c on Windows) (L-CLI-04): there is no hidden switch on metacharacters.
 * A program that must never meet a shell passes an argument list to the always-exec form,
 * Process.exec_command / Process.run_argv / Process.run_env_argv. */
static int hey_command_run_shell(const char *command, char **buffer, size_t *length) {
#if defined(HEY_RUNTIME_NO_PROCESS_SPAWN)
  /* tvOS/watchOS: posix_spawn and execve are __API_UNAVAILABLE. */
  hey_turn_flush_sends();
  (void)command; (void)buffer; (void)length;
  errno = ENOTSUP;
  return -1;
#elif defined(_WIN32)
  int status = -1;
  FILE *pipe = _popen(command, "r");
  if (pipe) {
    char chunk[4096];
    size_t n = 0;
    while ((n = fread(chunk, 1, sizeof(chunk), pipe)) > 0) {
      if (!hey_buffer_append_bytes(buffer, length, chunk, n)) break;
    }
    status = _pclose(pipe);
  }
  return status;
#else
  hey_runtime_require_waitable_children();
  int status = -1;
  FILE *pipe = popen(command, "r");
  if (pipe) {
    char chunk[4096];
    size_t n = 0;
    while ((n = fread(chunk, 1, sizeof(chunk), pipe)) > 0) {
      if (!hey_buffer_append_bytes(buffer, length, chunk, n)) break;
    }
    int rc = pclose(pipe);
    if (rc == -1) status = -1;
    else if (WIFEXITED(rc)) status = WEXITSTATUS(rc);
    else status = rc;
  }
  return status;
#endif /* HEY_RUNTIME_NO_PROCESS_SPAWN */
}

HeyValue hey_command_builtin(HeyValue command_value) {
  HeyFrameCleanup argument_frame; void *argument_slots[]={&command_value};
  hey_frame_cleanup_push(&argument_frame, argument_slots, "V", 1);
  int command_is_string = command_value.kind == HEY_STRING;
  HeyCstrLease command_lease;
  const char *command = command_is_string
    ? hey_cstr_lease_take(&command_lease, &command_value, "command") : NULL;
  if (command_is_string && !command) { hey_value_release(command_value); command_value=hey_nil(); hey_frame_cleanup_pop(&argument_frame); return hey_nil(); }
  hey_browser_capability_require("process execution");
  if (!command) hey_runtime_error("command expects a command string");
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "kind", hey_string("command_result"));
  hey_json_object_set_take(out, "command", command ? hey_string(command) : hey_string(""));
  char *buffer = NULL;
  size_t length = 0;
  int status = -1;
  if (command) {
    status = hey_command_run_shell(command, &buffer, &length);
  }
  hey_json_object_set_take(out, "exit", hey_int(status));
  hey_json_object_set_take(out, "ok", hey_bool(status == 0));
  hey_json_object_set_take(out, "stdout", hey_string_from_range(buffer ? buffer : "", length));
  free(buffer);
  if (command) hey_cstr_lease_close(&command_lease);
  hey_value_release(command_value); command_value=hey_nil();
  hey_frame_cleanup_pop(&argument_frame); return hey_json_value_take(out);
}

static char **hey_command_argv_from_array(HeyValue argv_value, int *argc_out) {
  if (argv_value.kind != HEY_ARRAY) {
    hey_runtime_error("command_argv expects an array of strings");
    if (argc_out) *argc_out = 0;
    return NULL;
  }
  HeyJsonArray *array = argv_value.as.array_value;
  size_t count = array ? array->count : 0;
  /* Validate before allocating the owned output vector: ordinary failure can
   * unwind here without stranding an incompletely assembled malloc array. */
  for (size_t i = 0; i < count; i++) {
    HeyValue elem = hey_json_array_get_elem(array, i);
    if (elem.kind != HEY_STRING) {
      hey_runtime_error("command_argv expects every arg to be a string");
      if (argc_out) *argc_out = 0;
      return NULL;
    }
    if (!hey_cstr_value_require(elem, "command argument")) {
      if (argc_out) *argc_out = 0;
      return NULL;
    }
  }
  char **argv = (char **)hey_xmalloc(sizeof(char *) * (count + 1));
  for (size_t i = 0; i < count; i++) {
    HeyValue elem = hey_json_array_get_elem(array, i);
    size_t length = hey_string_value_length(&elem);
    argv[i] = (char *)hey_xmalloc(length + 1);
    memcpy(argv[i], hey_string_value_data(&elem), length);
    argv[i][length] = 0;
  }
  argv[count] = NULL;
  if (argc_out) *argc_out = (int)count;
  return argv;
}

static int hey_command_run_direct_argv_capture(char **argv, char **envp,
                                                  long timeout_ms, int enforce_timeout,
                                                  char **stdout_buffer, size_t *stdout_length,
                                                  char **stderr_buffer, size_t *stderr_length,
                                                  int *timed_out);

#if !defined(HEY_RUNTIME_NO_PROCESS_SPAWN)
static void hey_command_drain_fd(int fd, char **buffer, size_t *length, int *open_flag) {
  if (!open_flag || !*open_flag) return;
  char chunk[4096];
  for (;;) {
    ssize_t n = read(fd, chunk, sizeof(chunk));
    if (n > 0) {
      if (!hey_buffer_append_bytes(buffer, length, chunk, (size_t)n)) {
        close(fd);
        *open_flag = 0;
        return;
      }
      continue;
    }
    if (n == 0) {
      close(fd);
      *open_flag = 0;
      return;
    }
    if (errno == EINTR) continue;
    if (errno == EAGAIN || errno == EWOULDBLOCK) return;
    close(fd);
    *open_flag = 0;
    return;
  }
}
#endif /* !HEY_RUNTIME_NO_PROCESS_SPAWN */

static int hey_command_wait_status_code(int wait_status) {
  if (wait_status == -1) return -1;
  if (WIFEXITED(wait_status)) return WEXITSTATUS(wait_status);
  if (WIFSIGNALED(wait_status)) return 128 + WTERMSIG(wait_status);
  return wait_status;
}

static int hey_command_run_direct_argv_capture(char **argv, char **envp,
                                                long timeout_ms, int enforce_timeout,
                                                char **stdout_buffer, size_t *stdout_length,
                                                char **stderr_buffer, size_t *stderr_length,
                                                int *timed_out) {
#if defined(HEY_RUNTIME_NO_PROCESS_SPAWN)
  (void)argv; (void)envp; (void)timeout_ms; (void)enforce_timeout;
  (void)stdout_buffer; (void)stdout_length;
  (void)stderr_buffer; (void)stderr_length;
  if (timed_out) *timed_out = 0;
  errno = ENOTSUP;
  return -1;
#else
  if (timed_out) *timed_out = 0;
  hey_runtime_require_waitable_children();
  if (!argv || !argv[0] || !*argv[0]) return -1;
  if (enforce_timeout && timeout_ms <= 0) return -1;

  int stdout_fds[2];
  int stderr_fds[2];
  if (pipe(stdout_fds) != 0) return -1;
  if (pipe(stderr_fds) != 0) {
    close(stdout_fds[0]); close(stdout_fds[1]);
    return -1;
  }

  posix_spawn_file_actions_t actions;
  if (posix_spawn_file_actions_init(&actions) != 0) {
    close(stdout_fds[0]); close(stdout_fds[1]);
    close(stderr_fds[0]); close(stderr_fds[1]);
    return -1;
  }
  (void)posix_spawn_file_actions_addclose(&actions, stdout_fds[0]);
  (void)posix_spawn_file_actions_addclose(&actions, stderr_fds[0]);
  (void)posix_spawn_file_actions_adddup2(&actions, stdout_fds[1], STDOUT_FILENO);
  (void)posix_spawn_file_actions_adddup2(&actions, stderr_fds[1], STDERR_FILENO);
  (void)posix_spawn_file_actions_addclose(&actions, stdout_fds[1]);
  (void)posix_spawn_file_actions_addclose(&actions, stderr_fds[1]);

  posix_spawnattr_t attr;
  int attr_ready = posix_spawnattr_init(&attr) == 0;
#if defined(POSIX_SPAWN_SETPGROUP)
  if (attr_ready) {
    short flags = 0;
    (void)posix_spawnattr_getflags(&attr, &flags);
    flags = (short)(flags | POSIX_SPAWN_SETPGROUP);
    (void)posix_spawnattr_setflags(&attr, flags);
    (void)posix_spawnattr_setpgroup(&attr, 0);
  }
#endif

  pid_t pid = 0;
  int spawn_status = posix_spawnp(&pid, argv[0], &actions, attr_ready ? &attr : NULL,
                                  argv, envp ? envp : environ);
  if (attr_ready) posix_spawnattr_destroy(&attr);
  posix_spawn_file_actions_destroy(&actions);
  close(stdout_fds[1]);
  close(stderr_fds[1]);
  if (spawn_status != 0) {
    close(stdout_fds[0]); close(stderr_fds[0]);
    return 127;
  }

  int flags = fcntl(stdout_fds[0], F_GETFL, 0);
  if (flags >= 0) (void)fcntl(stdout_fds[0], F_SETFL, flags | O_NONBLOCK);
  flags = fcntl(stderr_fds[0], F_GETFL, 0);
  if (flags >= 0) (void)fcntl(stderr_fds[0], F_SETFL, flags | O_NONBLOCK);

  int stdout_open = 1;
  int stderr_open = 1;
  int child_done = 0;
  int deadline_fired = 0;
  int wait_status = -1;
  unsigned long long started_ns = hey_now_ns();
  unsigned long long timeout_ns = enforce_timeout
    ? (unsigned long long)timeout_ms * 1000000ULL
    : 0ULL;

  while (!child_done || stdout_open || stderr_open) {
    if (enforce_timeout && !deadline_fired) {
      unsigned long long elapsed_ns = hey_now_ns() - started_ns;
      if (elapsed_ns >= timeout_ns && (!child_done || stdout_open || stderr_open)) {
        deadline_fired = 1;
        if (timed_out) *timed_out = 1;
        if (kill(-pid, SIGTERM) != 0) (void)kill(pid, SIGTERM);
        struct timespec grace = {0, 100000000L};
        while (nanosleep(&grace, &grace) < 0 && errno == EINTR) { }
        pid_t waited = waitpid(pid, &wait_status, WNOHANG);
        if (waited == 0) {
          if (kill(-pid, SIGKILL) != 0) (void)kill(pid, SIGKILL);
          while (waitpid(pid, &wait_status, 0) < 0 && errno == EINTR) { }
        } else if (waited < 0 && errno != ECHILD) {
          wait_status = -1;
        }
        child_done = 1;
      }
    }

    struct pollfd fds[2];
    nfds_t count = 0;
    if (stdout_open) {
      fds[count].fd = stdout_fds[0];
      fds[count].events = POLLIN | POLLHUP;
      fds[count].revents = 0;
      count++;
    }
    if (stderr_open) {
      fds[count].fd = stderr_fds[0];
      fds[count].events = POLLIN | POLLHUP;
      fds[count].revents = 0;
      count++;
    }
    if (count > 0) {
      int ready;
      do { ready = poll(fds, count, 25); } while (ready < 0 && errno == EINTR);
      (void)ready;
    }
    hey_command_drain_fd(stdout_fds[0], stdout_buffer, stdout_length, &stdout_open);
    hey_command_drain_fd(stderr_fds[0], stderr_buffer, stderr_length, &stderr_open);

    if (!child_done) {
      pid_t waited = waitpid(pid, &wait_status, WNOHANG);
      if (waited == pid) child_done = 1;
      else if (waited < 0 && errno == ECHILD) child_done = 1;
    }
  }

  if (stdout_open) close(stdout_fds[0]);
  if (stderr_open) close(stderr_fds[0]);
  return hey_command_wait_status_code(wait_status);
#endif /* HEY_RUNTIME_NO_PROCESS_SPAWN */
}

static int hey_command_run_direct_argv_timeout(char **argv, long timeout_ms,
                                                char **stdout_buffer, size_t *stdout_length,
                                                char **stderr_buffer, size_t *stderr_length,
                                                int *timed_out) {
  return hey_command_run_direct_argv_capture(argv, NULL, timeout_ms, 1,
                                             stdout_buffer, stdout_length,
                                             stderr_buffer, stderr_length,
                                             timed_out);
}

static int hey_command_run_direct_argv(char **argv,
                                       char **stdout_buffer, size_t *stdout_length,
                                       char **stderr_buffer, size_t *stderr_length) {
  return hey_command_run_direct_argv_capture(argv, NULL, 0, 0,
                                             stdout_buffer, stdout_length,
                                             stderr_buffer, stderr_length,
                                             NULL);
}

static int hey_envp_base_entry_is_overridden(const char *entry, HeyJsonObject *overrides) {
  if (!entry) return 0;
  const char *eq = strchr(entry, '=');
  size_t key_len = eq ? (size_t)(eq - entry) : strlen(entry);
  HEY_JSON_FOREACH_KV(entry_key, entry_value, overrides) {
    const char *key = entry_key ? entry_key : "";
    if (strlen(key) == key_len && strncmp(entry, key, key_len) == 0) return 1;
  }
  return 0;
}

static int hey_envp_validate_object(HeyJsonObject *overrides) {
  HEY_JSON_FOREACH_KV(entry_key, entry_value, overrides) {
    size_t length = hey_json_key_length_at(overrides, entry_key__i);
    if (!hey_cstr_range_require(entry_key, length, "environment key") ||
        (entry_value->kind != HEY_NIL && !hey_cstr_value_require(*entry_value, "environment value"))) return 0;
    if (!length || memchr(entry_key, '=', length)) {
      hey_runtime_error("environment key must be nonempty and contain no '='");
      return 0;
    }
  }
  return 1;
}

static char **hey_envp_from_object(HeyValue env_value) {
  if (env_value.kind != HEY_JSON) {
    hey_runtime_error("command_env_argv expects an env object and an array of strings");
    return NULL;
  }
  HeyJsonObject *overrides = env_value.as.json_value;
  /* Validate the full key/value domain before constructing an environment or
   * spawning a child. A rejected environment must not mean 'inherit ambient'. */
  if (!hey_envp_validate_object(overrides)) return NULL;
  size_t base_count = 0;
  while (environ && environ[base_count]) base_count++;
  size_t extra_count = hey_json_object_count(overrides);
  char **envp = (char **)hey_xmalloc(sizeof(char *) * (base_count + extra_count + 1));
  size_t out = 0;
  // Drop base entries whose key is overridden: env lookups return the FIRST match, so a duplicate would let the stale inherited value win
  for (size_t i = 0; i < base_count; i++) {
    if (hey_envp_base_entry_is_overridden(environ[i], overrides)) continue;
    envp[out++] = hey_strdup(environ[i]);
  }
  HEY_JSON_FOREACH_KV(entry_key, entry_value, overrides) {
    if (entry_value->kind == HEY_NIL) continue;
    const char *value = entry_value->kind == HEY_STRING ? hey_string_value_data(entry_value) : "";
    size_t key_len = hey_json_key_length_at(overrides, entry_key__i);
    size_t value_len = entry_value->kind == HEY_STRING ? hey_string_length(entry_value) : 0;
    char *entry = (char *)hey_xmalloc(key_len + value_len + 2);
    memcpy(entry, entry_key ? entry_key : "", key_len);
    entry[key_len] = '=';
    memcpy(entry + key_len + 1, value ? value : "", value_len);
    entry[key_len + value_len + 1] = 0;
    envp[out++] = entry;
  }
  envp[out] = NULL;
  return envp;
}

static void hey_envp_free(char **envp) {
  if (!envp) return;
  for (size_t i = 0; envp[i]; i++) free(envp[i]);
  free(envp);
}

static int hey_command_run_direct_argv_env(char **argv, char **envp,
                                           char **stdout_buffer, size_t *stdout_length,
                                           char **stderr_buffer, size_t *stderr_length) {
  return hey_command_run_direct_argv_capture(argv, envp, 0, 0,
                                             stdout_buffer, stdout_length,
                                             stderr_buffer, stderr_length,
                                             NULL);
}

HeyValue hey_command_argv_builtin(HeyValue argv_value) {
  HeyFrameCleanup argument_frame; void *argument_slots[]={&argv_value};
  hey_frame_cleanup_push(&argument_frame, argument_slots, "V", 1);
  hey_browser_capability_require("process execution");
  int argc = 0;
  char **argv = hey_command_argv_from_array(argv_value, &argc);
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "kind", hey_string("command_result"));
  hey_json_object_set_take(out, "args", hey_value_clone(argv_value));
  char *stdout_buffer = NULL;
  char *stderr_buffer = NULL;
  size_t stdout_length = 0;
  size_t stderr_length = 0;
  int status = (argv && argc > 0)
    ? hey_command_run_direct_argv(argv, &stdout_buffer, &stdout_length, &stderr_buffer, &stderr_length)
    : -1;
  hey_json_object_set_take(out, "exit", hey_int(status));
  hey_json_object_set_take(out, "ok", hey_bool(status == 0));
  hey_json_object_set_take(out, "stdout", hey_string_from_range(stdout_buffer ? stdout_buffer : "", stdout_length));
  hey_json_object_set_take(out, "stderr", hey_string_from_range(stderr_buffer ? stderr_buffer : "", stderr_length));
  free(stdout_buffer);
  free(stderr_buffer);
  hey_command_free_argv(argv);
  hey_value_release(argv_value); argv_value=hey_nil();
  hey_frame_cleanup_pop(&argument_frame); return hey_json_value_take(out);
}

HeyValue hey_command_argv_timeout_builtin(HeyValue argv_value, HeyValue timeout_ms_value) {
  HeyFrameCleanup argument_frame; void *argument_slots[]={&argv_value,&timeout_ms_value};
  hey_frame_cleanup_push(&argument_frame, argument_slots, "VV", 2);
  hey_browser_capability_require("process execution");
  int argc = 0;
  char **argv = hey_command_argv_from_array(argv_value, &argc);
  long timeout_ms = timeout_ms_value.kind == HEY_INT ? timeout_ms_value.as.int_value : 0;
  if (timeout_ms <= 0) hey_runtime_error("command_argv_timeout expects a positive timeout in milliseconds");
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "kind", hey_string("command_result"));
  hey_json_object_set_take(out, "args", hey_value_clone(argv_value));
  hey_json_object_set_take(out, "timeout_ms", hey_int(timeout_ms));
  char *stdout_buffer = NULL;
  char *stderr_buffer = NULL;
  size_t stdout_length = 0;
  size_t stderr_length = 0;
  int timed_out = 0;
  int status = (argv && argc > 0 && timeout_ms > 0)
    ? hey_command_run_direct_argv_timeout(argv, timeout_ms, &stdout_buffer, &stdout_length, &stderr_buffer, &stderr_length, &timed_out)
    : -1;
  hey_json_object_set_take(out, "exit", hey_int(status));
  hey_json_object_set_take(out, "ok", hey_bool(status == 0 && !timed_out));
  hey_json_object_set_take(out, "timed_out", hey_bool(timed_out));
  hey_json_object_set_take(out, "stdout", hey_string_from_range(stdout_buffer ? stdout_buffer : "", stdout_length));
  hey_json_object_set_take(out, "stderr", hey_string_from_range(stderr_buffer ? stderr_buffer : "", stderr_length));
  free(stdout_buffer);
  free(stderr_buffer);
  hey_command_free_argv(argv);
  hey_value_release(timeout_ms_value); timeout_ms_value=hey_nil();
  hey_value_release(argv_value); argv_value=hey_nil();
  hey_frame_cleanup_pop(&argument_frame); return hey_json_value_take(out);
}

HeyValue hey_command_env_argv_builtin(HeyValue env_value, HeyValue argv_value) {
  HeyFrameCleanup argument_frame; void *argument_slots[]={&env_value,&argv_value};
  hey_frame_cleanup_push(&argument_frame, argument_slots, "VV", 2);
  hey_browser_capability_require("process execution");
  int argc = 0;
  char **argv = hey_command_argv_from_array(argv_value, &argc);
  char **envp = hey_envp_from_object(env_value);
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "kind", hey_string("command_result"));
  hey_json_object_set_take(out, "env", hey_value_clone(env_value));
  hey_json_object_set_take(out, "args", hey_value_clone(argv_value));
  char *stdout_buffer = NULL;
  char *stderr_buffer = NULL;
  size_t stdout_length = 0;
  size_t stderr_length = 0;
  int status = (argv && argc > 0 && envp)
    ? hey_command_run_direct_argv_env(argv, envp, &stdout_buffer, &stdout_length, &stderr_buffer, &stderr_length)
    : -1;
  hey_json_object_set_take(out, "exit", hey_int(status));
  hey_json_object_set_take(out, "ok", hey_bool(status == 0));
  hey_json_object_set_take(out, "stdout", hey_string_from_range(stdout_buffer ? stdout_buffer : "", stdout_length));
  hey_json_object_set_take(out, "stderr", hey_string_from_range(stderr_buffer ? stderr_buffer : "", stderr_length));
  free(stdout_buffer);
  free(stderr_buffer);
  hey_envp_free(envp);
  hey_command_free_argv(argv);
  hey_value_release(env_value); env_value=hey_nil();
  hey_value_release(argv_value); argv_value=hey_nil();
  hey_frame_cleanup_pop(&argument_frame); return hey_json_value_take(out);
}

#if !defined(_WIN32) && !defined(HEY_RUNTIME_NO_PROCESS_SPAWN)
static const char *hey_envp_last_value(char **envp, const char *name) {
  if (!envp || !name) return NULL;
  size_t name_len = strlen(name);
  const char *value = NULL;
  for (size_t i = 0; envp[i]; i++) {
    if (strncmp(envp[i], name, name_len) == 0 && envp[i][name_len] == '=')
      value = envp[i] + name_len + 1;
  }
  return value;
}
#endif /* !_WIN32 && !HEY_RUNTIME_NO_PROCESS_SPAWN */

#if !defined(_WIN32)
static int hey_execve_with_path(char **argv, char **envp) {
#if defined(HEY_RUNTIME_NO_PROCESS_SPAWN)
  (void)argv; (void)envp;
  errno = ENOTSUP;
  return -1;
#else
  if (!argv || !argv[0] || !*argv[0]) {
    errno = EINVAL;
    return -1;
  }
  if (strchr(argv[0], '/')) return execve(argv[0], argv, envp ? envp : environ);

  const char *path = hey_envp_last_value(envp, "PATH");
  if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
  char *copy = hey_strdup(path);
  int saved = ENOENT;
  char *cursor = copy;
  while (cursor) {
    char *separator = strchr(cursor, ':');
    if (separator) *separator = '\0';
    const char *directory = *cursor ? cursor : ".";
    size_t size = strlen(directory) + strlen(argv[0]) + 2;
    char *candidate = (char *)hey_xmalloc(size);
    snprintf(candidate, size, "%s/%s", directory, argv[0]);
    execve(candidate, argv, envp ? envp : environ);
    if (errno != ENOENT && errno != ENOTDIR) saved = errno;
    free(candidate);
    if (!separator) break;
    cursor = separator + 1;
  }
  free(copy);
  errno = saved;
  return -1;
#endif /* HEY_RUNTIME_NO_PROCESS_SPAWN */
}
#endif

HeyValue hey_process_exec_env_argv_builtin(HeyValue env_value, HeyValue argv_value) {
  HeyFrameCleanup argument_frame; void *argument_slots[]={&env_value,&argv_value};
  hey_frame_cleanup_push(&argument_frame, argument_slots, "VV", 2);
  hey_browser_capability_require("process execution");
  int argc = 0;
  char **argv = hey_command_argv_from_array(argv_value, &argc);
  char **envp = hey_envp_from_object(env_value);
  if (!argv || !envp || argc <= 0 || !argv[0] || !*argv[0]) {
    hey_envp_free(envp);
    hey_command_free_argv(argv);
    hey_value_release(env_value); env_value=hey_nil();
    hey_value_release(argv_value); argv_value=hey_nil();
    hey_frame_cleanup_pop(&argument_frame); return hey_result_error_cstr("process_exec_invalid", "Process.exec_env_argv expects a non-empty argv array");
  }

  fflush(NULL);
#if defined(_WIN32)
  intptr_t status = _spawnvpe(_P_OVERLAY, argv[0], (const char * const *)argv, (const char * const *)envp);
  (void)status;
#else
  (void)hey_execve_with_path(argv, envp);
#endif
  int error_number = errno;
  char message[512];
  snprintf(message, sizeof(message), "could not execute %s: %s", argv[0], strerror(error_number));
  hey_envp_free(envp);
  hey_command_free_argv(argv);
  hey_value_release(env_value); env_value=hey_nil();
  hey_value_release(argv_value); argv_value=hey_nil();
  hey_frame_cleanup_pop(&argument_frame); return hey_result_error_cstr("process_exec_failed", message);
}

HeyValue hey_env_cwd_builtin(void) {
  hey_browser_capability_require("environment inspection");
  char *cwd = getcwd(NULL, 0);
  if (!cwd) return hey_string(".");
  HeyValue out = hey_string(cwd);
  free(cwd);
  return out;
}

HeyValue hey_env_pid_builtin(void) {
  hey_browser_capability_require("environment inspection");
#if defined(_WIN32)
  return hey_int((long)_getpid());
#else
  return hey_int((long)getpid());
#endif
}

HeyValue hey_env_executable_path_builtin(void) {
  hey_browser_capability_require("environment inspection");
#if defined(__APPLE__)
  uint32_t size = 0;
  (void)_NSGetExecutablePath(NULL, &size);
  if (size == 0) return hey_string("");
  char *buffer = (char *)hey_xmalloc((size_t)size + 1);
  if (_NSGetExecutablePath(buffer, &size) != 0) {
    free(buffer);
    return hey_string("");
  }
  buffer[size] = '\0';
  char *canon = realpath(buffer, NULL);
  HeyValue out = hey_string(canon ? canon : buffer);
  free(canon);
  free(buffer);
  return out;
#elif defined(__linux__)
  size_t capacity = 256;
  for (;;) {
    char *buffer = (char *)hey_xmalloc(capacity + 1);
    ssize_t count = readlink("/proc/self/exe", buffer, capacity);
    if (count < 0) {
      free(buffer);
      return hey_string("");
    }
    if ((size_t)count < capacity) {
      buffer[count] = '\0';
      HeyValue out = hey_string(buffer);
      free(buffer);
      return out;
    }
    free(buffer);
    capacity *= 2;
    if (capacity > 1024 * 1024) return hey_string("");
  }
#else
  return hey_string("");
#endif
}

HeyValue hey_env_os_builtin(void) {
#if defined(__APPLE__)
  return hey_string("Darwin");
#elif defined(__linux__)
  return hey_string("Linux");
#else
  return hey_string("Unknown");
#endif
}

HeyValue hey_env_arch_builtin(void) {
#if defined(__aarch64__) || defined(__arm64__)
  return hey_string("arm64");
#elif defined(__x86_64__) || defined(_M_X64)
  return hey_string("x86_64");
#else
  return hey_string("unknown");
#endif
}

/* Compiler-private execution metadata is supplied only by its live bootstrap
 * owner. Compiled applications have no owner and cannot inherit its authority. */

/* Process.exit(status): flushes stdout and stderr, then ends the whole program with the status, like Go's os.Exit.
 * No further code runs, on any thread, and no cleanup runs, so libraries use `fail` instead. A status that is not an
 * Int from 0 to 255 fails fast. Decided 2026-10-29 by the coordinator. */
HeyValue hey_process_exit_builtin(HeyValue status_value) {
  if (status_value.kind != HEY_INT || status_value.as.int_value < 0 || status_value.as.int_value > 255) {
    hey_value_release(status_value);
    hey_runtime_error("Process.exit: the status must be an Int from 0 to 255");
    return hey_nil();
  }
  int status = (int)status_value.as.int_value;
  if (__builtin_expect(hey_opt_profile_enabled, 0)) hey_opt_profile_report_once(0);
  pthread_mutex_lock(&hey_stdout_mutex);
  fflush(NULL);
  _exit(status);
}

/* Env distinguishes an empty variable from an absent one (L-LAN-09). The lookup gives the value and whether the
 * variable exists; Env.get keeps its "absent reads as empty" meaning, and these two say which it was. */
static const char *hey_env_lookup(const HeyValue *name_value, const char *who) {
  if (!hey_cstr_value_require(*name_value, "environment name")) return NULL;
  hey_browser_capability_require("environment inspection");
  if (name_value->kind != HEY_STRING || !hey_string_value_data(name_value)) {
    char message[96];
    snprintf(message, sizeof(message), "%s expects a string name", who);
    hey_runtime_error(message);
    return NULL;
  }
  HeyCstrLease name_lease;
  const char *name = hey_cstr_lease_open(&name_lease, name_value, "environment name");
  if (!name) return NULL;
  const char *value = getenv(name);
  hey_cstr_lease_close(&name_lease);
  return value;
}

/* Env.has?(name): true when the variable is set, even to the empty string. */
HeyValue hey_env_has_builtin(HeyValue name_value) {
  HeyFrameCleanup argument_frame; void *argument_slots[]={&name_value};
  hey_frame_cleanup_push(&argument_frame, argument_slots, "V", 1);
  const char *value = hey_env_lookup(&name_value, "Env.has?");
  hey_value_release(name_value); name_value=hey_nil();
  hey_frame_cleanup_pop(&argument_frame); return hey_bool(value != NULL);
}

/* Env.fetch(name): the value, which may be empty; an absent variable fails fast, naming it (Ruby's ENV.fetch). */
HeyValue hey_env_fetch_builtin(HeyValue name_value) {
  HeyFrameCleanup argument_frame; void *argument_slots[]={&name_value};
  hey_frame_cleanup_push(&argument_frame, argument_slots, "V", 1);
  const char *value = hey_env_lookup(&name_value, "Env.fetch");
  if (!value) {
    char message[256];
    int shown = name_value.kind == HEY_STRING && hey_string_value_length(&name_value) < 160 ? (int)hey_string_value_length(&name_value) : 160;
    snprintf(message, sizeof(message), "key: environment variable %.*s is not set", shown,
             name_value.kind == HEY_STRING && hey_string_value_data(&name_value) ? hey_string_value_data(&name_value) : "");
    hey_value_release(name_value); name_value=hey_nil();
    hey_runtime_error(message);
    hey_frame_cleanup_pop(&argument_frame); return hey_string("");
  }
  HeyValue out = hey_string(value);
  hey_value_release(name_value); name_value=hey_nil();
  hey_frame_cleanup_pop(&argument_frame); return out;
}



static HeyIoHandle *hey_io_process_handle(HeyValue value, const char *operation) {
  if (value.kind != HEY_IO_HANDLE || !value.as.io_handle_value || value.as.io_handle_value->io_kind != HEY_IO_PROCESS) {
    char message[160]; snprintf(message, sizeof(message), "%s expects a child process handle", operation);
    hey_runtime_error(message); return NULL;
  }
  return value.as.io_handle_value;
}

HeyValue hey_pipes_create_builtin(HeyValue capacity_value) {
  (void)capacity_value;
  int fds[2];
  if (pipe(fds) != 0) { hey_value_release(capacity_value); return hey_io_error("pipe_create_failed", strerror(errno)); }
  HeyIoHandle *reader = hey_io_handle_new(HEY_IO_PIPE_READ, fds[0], NULL, "pipe-reader");
  HeyIoHandle *writer = hey_io_handle_new(HEY_IO_PIPE_WRITE, fds[1], NULL, "pipe-writer");
  HeyJsonObject *pair = hey_json_object_new();
  hey_json_object_set_take(pair, "reader", hey_io_handle_value_take(reader));
  hey_json_object_set_take(pair, "writer", hey_io_handle_value_take(writer));
  hey_value_release(capacity_value);
  return hey_result_ok_take(hey_json_value_take(pair));
}

#if defined(HEY_RUNTIME_NO_PROCESS_SPAWN) || defined(_WIN32)
HeyValue hey_process_spawn_builtin(HeyValue argv_value, HeyValue options_value) {
  hey_value_release(argv_value);
  hey_value_release(options_value);
  return hey_io_error("process_spawn_unavailable",
                      "process spawn is unavailable on this platform");
}
#else
enum {
  HEY_SPAWN_STDIO_PIPE = 0,
  HEY_SPAWN_STDIO_INHERIT = 1,
  HEY_SPAWN_STDIO_NULL = 2,
  HEY_SPAWN_STDIO_HANDLE = 3
};

static int hey_spawn_parse_stdio_opt(HeyJsonObject *opts, const char *key, int *mode_out, int *fd_out, FILE **flush_out) {
  *mode_out = HEY_SPAWN_STDIO_PIPE;
  *fd_out = -1;
  *flush_out = NULL;
  if (!opts) return 1;
  HeyValue *val = hey_json_find_value(opts, key);
  if (!val || val->kind == HEY_NIL) return 1;
  if (val->kind == HEY_STRING) {
    if (hey_string_value_compare_cstr(val, "pipe") == 0) { *mode_out = HEY_SPAWN_STDIO_PIPE; return 1; }
    if (hey_string_value_compare_cstr(val, "inherit") == 0) { *mode_out = HEY_SPAWN_STDIO_INHERIT; return 1; }
    if (hey_string_value_compare_cstr(val, "null") == 0) { *mode_out = HEY_SPAWN_STDIO_NULL; return 1; }
    return 0;
  }
  if (val->kind == HEY_IO_HANDLE && val->as.io_handle_value) {
    HeyIoHandle *h = val->as.io_handle_value;
    if (h->poisoned || (h->io_kind != HEY_IO_FILE && h->io_kind != HEY_IO_PIPE_READ && h->io_kind != HEY_IO_PIPE_WRITE)) return 0;
    pthread_mutex_lock(&h->mutex);
    int closed = h->closed;
    int fd = h->fd;
    FILE *fp = h->file;
    pthread_mutex_unlock(&h->mutex);
    if (closed || fd < 0) return 0;
    *mode_out = HEY_SPAWN_STDIO_HANDLE;
    *fd_out = fd;
    *flush_out = fp;
    return 1;
  }
  return 0;
}

static void hey_spawn_close_pipes(int pipe_fds[3][2]) {
  for (int s = 0; s < 3; s++) {
    if (pipe_fds[s][0] >= 0) close(pipe_fds[s][0]);
    if (pipe_fds[s][1] >= 0) close(pipe_fds[s][1]);
  }
}

HeyValue hey_process_spawn_builtin(HeyValue argv_value, HeyValue options_value) {
  HeyFrameCleanup owned_frame;
  void *owned_slots[] = {&argv_value, &options_value};
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  hey_browser_capability_require("process execution");
  hey_runtime_require_waitable_children();

  if (options_value.kind != HEY_NIL && (options_value.kind != HEY_JSON || !options_value.as.json_value)) {
    hey_owned_values_close(&owned_frame);
    return hey_io_error("process_spawn_invalid", "Process.spawn options must be an object or nil");
  }
  HeyJsonObject *opts = options_value.kind == HEY_JSON ? options_value.as.json_value : NULL;
  HeyValue *cwd_val = opts ? hey_json_find_value(opts, "cwd") : NULL;
  if (cwd_val && cwd_val->kind != HEY_NIL) {
    if (!hey_cstr_value_require(*cwd_val, "Process.spawn cwd")) {
      hey_owned_values_close(&owned_frame);
      return hey_nil();
    }
    if (cwd_val->kind != HEY_STRING || hey_string_length(cwd_val) == 0) {
      hey_owned_values_close(&owned_frame);
      return hey_io_error("process_spawn_invalid", "Process.spawn cwd must be a non-empty string");
    }
  }
  int detached = 0;
  HeyValue *det_val = opts ? hey_json_find_value(opts, "detached") : NULL;
  if (det_val && det_val->kind != HEY_NIL) {
    if (det_val->kind != HEY_BOOL) {
      hey_owned_values_close(&owned_frame);
      return hey_io_error("process_spawn_invalid", "Process.spawn detached must be a Bool");
    }
    detached = det_val->as.bool_value ? 1 : 0;
  }
  HeyValue *env_val = opts ? hey_json_find_value(opts, "env") : NULL;
  if (env_val && env_val->kind != HEY_NIL) {
    if (env_val->kind != HEY_JSON || !env_val->as.json_value) {
      hey_owned_values_close(&owned_frame);
      return hey_io_error("process_spawn_invalid", "Process.spawn env must be an object or nil");
    }
    if (!hey_envp_validate_object(env_val->as.json_value)) {
      hey_owned_values_close(&owned_frame);
      return hey_nil();
    }
  }
  int stdio_mode[3];
  int stdio_hfd[3];
  FILE *stdio_fp[3];
  if (!hey_spawn_parse_stdio_opt(opts, "stdin", &stdio_mode[0], &stdio_hfd[0], &stdio_fp[0]) ||
      !hey_spawn_parse_stdio_opt(opts, "stdout", &stdio_mode[1], &stdio_hfd[1], &stdio_fp[1]) ||
      !hey_spawn_parse_stdio_opt(opts, "stderr", &stdio_mode[2], &stdio_hfd[2], &stdio_fp[2])) {
    hey_owned_values_close(&owned_frame);
    return hey_io_error("process_spawn_invalid", "Process.spawn stdio option must be 'pipe', 'inherit', 'null', or an open file/pipe handle");
  }

  int argc = 0;
  char **argv = hey_command_argv_from_array(argv_value, &argc);
  if (!argv || argc == 0 || !argv[0] || !*argv[0]) {
    hey_command_free_argv(argv);
    hey_owned_values_close(&owned_frame);
    return hey_io_error("process_spawn_invalid", "Process.spawn expects a non-empty argv array");
  }
  char **custom_envp = (env_val && env_val->kind == HEY_JSON) ? hey_envp_from_object(*env_val) : NULL;
  char *cwd_cstr = (cwd_val && cwd_val->kind == HEY_STRING) ? hey_value_to_owned_cstr(*cwd_val) : NULL;

  int pipe_fds[3][2] = {{-1, -1}, {-1, -1}, {-1, -1}};
  int errpipe[2] = {-1, -1};
  for (int s = 0; s < 3; s++) {
    if (stdio_mode[s] == HEY_SPAWN_STDIO_PIPE) {
      if (pipe(pipe_fds[s]) != 0) {
        int saved = errno;
        hey_spawn_close_pipes(pipe_fds);
        free(cwd_cstr); hey_envp_free(custom_envp); hey_command_free_argv(argv);
        hey_owned_values_close(&owned_frame);
        return hey_io_error("process_pipe_failed", strerror(saved));
      }
      int parent_end = (s == 0) ? pipe_fds[s][1] : pipe_fds[s][0];
      (void)fcntl(parent_end, F_SETFD, FD_CLOEXEC);
    }
    if (stdio_fp[s]) fflush(stdio_fp[s]);
  }
  if (pipe(errpipe) != 0) {
    int saved = errno;
    hey_spawn_close_pipes(pipe_fds);
    free(cwd_cstr); hey_envp_free(custom_envp); hey_command_free_argv(argv);
    hey_owned_values_close(&owned_frame);
    return hey_io_error("process_pipe_failed", strerror(saved));
  }
  (void)fcntl(errpipe[0], F_SETFD, FD_CLOEXEC);
  (void)fcntl(errpipe[1], F_SETFD, FD_CLOEXEC);

  pid_t pid = fork();
  if (pid < 0) {
    int saved = errno;
    close(errpipe[0]); close(errpipe[1]);
    hey_spawn_close_pipes(pipe_fds);
    free(cwd_cstr); hey_envp_free(custom_envp); hey_command_free_argv(argv);
    hey_owned_values_close(&owned_frame);
    return hey_io_error("process_spawn_failed", strerror(saved));
  }
  if (pid == 0) {
    close(errpipe[0]);
    if (errpipe[1] >= 0 && errpipe[1] < 3) {
      int hi = fcntl(errpipe[1], F_DUPFD_CLOEXEC, 3);
      if (hi < 0) goto child_fail;
      close(errpipe[1]);
      errpipe[1] = hi;
    }
    if (pipe_fds[0][1] >= 0) close(pipe_fds[0][1]);
    if (pipe_fds[1][0] >= 0) close(pipe_fds[1][0]);
    if (pipe_fds[2][0] >= 0) close(pipe_fds[2][0]);
    if (detached && setsid() < 0) goto child_fail;
    if (cwd_cstr && chdir(cwd_cstr) != 0) goto child_fail;
    int child_src[3] = {-1, -1, -1};
    for (int s = 0; s < 3; s++) {
      if (stdio_mode[s] == HEY_SPAWN_STDIO_PIPE) {
        child_src[s] = (s == 0) ? pipe_fds[0][0] : pipe_fds[s][1];
      } else if (stdio_mode[s] == HEY_SPAWN_STDIO_HANDLE) {
        child_src[s] = stdio_hfd[s];
      } else if (stdio_mode[s] == HEY_SPAWN_STDIO_NULL) {
        child_src[s] = open("/dev/null", s == 0 ? O_RDONLY : O_WRONLY);
        if (child_src[s] < 0) goto child_fail;
      }
      if (child_src[s] >= 0 && child_src[s] < 3 && child_src[s] != s) {
        int hi = fcntl(child_src[s], F_DUPFD_CLOEXEC, 3);
        if (hi < 0) goto child_fail;
        child_src[s] = hi;
      }
    }
    for (int s = 0; s < 3; s++) {
      if (child_src[s] >= 0) {
        if (child_src[s] == s) {
          if (fcntl(s, F_SETFD, 0) < 0) goto child_fail;
        } else {
          if (dup2(child_src[s], s) < 0) goto child_fail;
        }
      }
    }
    for (int s = 0; s < 3; s++) {
      int fd = child_src[s];
      if (fd > 2) {
        int dup_earlier = 0;
        for (int k = 0; k < s; k++) if (child_src[k] == fd) dup_earlier = 1;
        if (!dup_earlier) close(fd);
      }
    }
    if (custom_envp) environ = custom_envp;
    execvp(argv[0], argv);
  child_fail:
    {
      int err = errno ? errno : ENOEXEC;
      ssize_t wr;
      do { wr = write(errpipe[1], &err, sizeof(err)); } while (wr < 0 && errno == EINTR);
      _exit(127);
    }
  }

  close(errpipe[1]);
  if (pipe_fds[0][0] >= 0) close(pipe_fds[0][0]);
  if (pipe_fds[1][1] >= 0) close(pipe_fds[1][1]);
  if (pipe_fds[2][1] >= 0) close(pipe_fds[2][1]);
  free(cwd_cstr);
  hey_envp_free(custom_envp);
  hey_command_free_argv(argv);
  hey_owned_values_close(&owned_frame);

  int child_err = 0;
  ssize_t rd;
  do { rd = read(errpipe[0], &child_err, sizeof(child_err)); } while (rd < 0 && errno == EINTR);
  close(errpipe[0]);
  if (rd != 0) {
    int saved = (rd > 0 && child_err) ? child_err : (rd < 0 ? errno : ENOEXEC);
    if (pipe_fds[0][1] >= 0) close(pipe_fds[0][1]);
    if (pipe_fds[1][0] >= 0) close(pipe_fds[1][0]);
    if (pipe_fds[2][0] >= 0) close(pipe_fds[2][0]);
    int wstatus = 0;
    while (waitpid(pid, &wstatus, 0) < 0 && errno == EINTR) {}
    return hey_io_error("process_spawn_failed", strerror(saved));
  }

  HeyIoHandle *child = hey_io_handle_new(HEY_IO_PROCESS, -1, NULL, "child-process");
  child->pid = pid;
  HeyValue stdin_v = stdio_mode[0] == HEY_SPAWN_STDIO_PIPE
    ? hey_io_handle_value_take(hey_io_handle_new(HEY_IO_PIPE_WRITE, pipe_fds[0][1], NULL, "child-stdin"))
    : hey_nil();
  HeyValue stdout_v = stdio_mode[1] == HEY_SPAWN_STDIO_PIPE
    ? hey_io_handle_value_take(hey_io_handle_new(HEY_IO_PIPE_READ, pipe_fds[1][0], NULL, "child-stdout"))
    : hey_nil();
  HeyValue stderr_v = stdio_mode[2] == HEY_SPAWN_STDIO_PIPE
    ? hey_io_handle_value_take(hey_io_handle_new(HEY_IO_PIPE_READ, pipe_fds[2][0], NULL, "child-stderr"))
    : hey_nil();
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "child", hey_io_handle_value_take(child));
  hey_json_object_set_take(out, "stdin", stdin_v);
  hey_json_object_set_take(out, "stdout", stdout_v);
  hey_json_object_set_take(out, "stderr", stderr_v);
  hey_json_object_set_take(out, "pid", hey_int((long)pid));
  return hey_result_ok_take(hey_json_value_take(out));
}
#endif /* HEY_RUNTIME_NO_PROCESS_SPAWN */

static int hey_process_refresh(HeyIoHandle *handle, int block) {
  hey_turn_flush_sends();
  if (handle->exited) return 1;
  int status = 0;
  pid_t waited;
  do { waited = waitpid(handle->pid, &status, block ? 0 : WNOHANG); } while (waited < 0 && errno == EINTR);
  if (waited == handle->pid) {
    handle->exited = 1;
    handle->exit_status = hey_command_wait_status_code(status);
    return 1;
  }
  if (waited < 0 && errno == ECHILD) { handle->exited = 1; handle->exit_status = -1; return 1; }
  return 0;
}

HeyValue hey_child_poll_builtin(HeyValue child_value) {
  HeyIoHandle *child = hey_io_process_handle(child_value, "child.poll");
  if (!child) { hey_value_release(child_value); return hey_io_error("invalid_child", "poll expects child process handle"); }
  pthread_mutex_lock(&child->mutex);
  int exited = hey_process_refresh(child, 0);
  long status = child->exit_status;
  pthread_mutex_unlock(&child->mutex);
  hey_value_release(child_value);
  HeyJsonObject *out = hey_json_object_new();
  hey_json_object_set_take(out, "exited", hey_bool(exited));
  hey_json_object_set_take(out, "running", hey_bool(!exited));
  hey_json_object_set_take(out, "exit", exited ? hey_int(status) : hey_nil());
  return hey_result_ok_take(hey_json_value_take(out));
}

HeyValue hey_child_wait_builtin(HeyValue child_value, HeyValue timeout_value) {
  HeyIoHandle *child = hey_io_process_handle(child_value, "child.wait");
  long timeout_ms = timeout_value.kind == HEY_INT ? timeout_value.as.int_value : -1;
  if (!child) { hey_value_release(child_value); hey_value_release(timeout_value); return hey_io_error("invalid_child", "wait expects child process handle"); }
  unsigned long long start = hey_now_ns();
  int exited = 0;
  while (!exited) {
    pthread_mutex_lock(&child->mutex);
    exited = hey_process_refresh(child, timeout_ms < 0);
    long status = child->exit_status;
    pthread_mutex_unlock(&child->mutex);
    if (exited) {
      hey_value_release(child_value); hey_value_release(timeout_value);
      HeyJsonObject *out = hey_json_object_new();
      hey_json_object_set_take(out, "exit", hey_int(status));
      hey_json_object_set_take(out, "ok", hey_bool(status == 0));
      return hey_result_ok_take(hey_json_value_take(out));
    }
    if (timeout_ms == 0 || (timeout_ms > 0 && (hey_now_ns() - start) / 1000000ULL >= (unsigned long long)timeout_ms)) {
      hey_value_release(child_value); hey_value_release(timeout_value);
      return hey_io_error("process_timeout", "child wait timed out");
    }
    struct timespec pause = {0, 1000000L}; nanosleep(&pause, NULL);
  }
  return hey_io_error("process_wait_failed", "child wait failed");
}

static HeyValue hey_child_signal(HeyValue child_value, int signal_value, const char *operation) {
  HeyIoHandle *child = hey_io_process_handle(child_value, operation);
  int ok = child && !child->exited && kill(child->pid, signal_value) == 0;
  hey_value_release(child_value);
  return ok ? hey_result_ok_take(hey_bool(1)) : hey_io_error("process_signal_failed", "could not signal child process");
}

HeyValue hey_child_terminate_builtin(HeyValue child) { return hey_child_signal(child, SIGTERM, "child.terminate"); }
HeyValue hey_child_kill_builtin(HeyValue child) { return hey_child_signal(child, SIGKILL, "child.kill"); }
HeyValue hey_child_pid_builtin(HeyValue child_value) {
  HeyIoHandle *child = hey_io_process_handle(child_value, "child.pid");
  long pid = child ? (long)child->pid : -1;
  hey_value_release(child_value);
  return hey_int(pid);
}

static int hey_process_parse_signal(HeyValue sig_value, int *signum_out) {
  if (sig_value.kind == HEY_INT) {
    long s = sig_value.as.int_value;
    if (s == 0) { *signum_out = 0; return 1; }
    if (s == SIGTERM || s == SIGINT) { *signum_out = (int)s; return 1; }
#if defined(SIGKILL)
    if (s == SIGKILL) { *signum_out = (int)s; return 1; }
#endif
#if defined(SIGHUP)
    if (s == SIGHUP) { *signum_out = (int)s; return 1; }
#endif
#if defined(SIGUSR1)
    if (s == SIGUSR1) { *signum_out = (int)s; return 1; }
#endif
#if defined(SIGUSR2)
    if (s == SIGUSR2) { *signum_out = (int)s; return 1; }
#endif
#if defined(SIGCONT)
    if (s == SIGCONT) { *signum_out = (int)s; return 1; }
#endif
    return 0;
  }
  if (sig_value.kind == HEY_STRING) {
    if (hey_string_value_compare_cstr(&sig_value, "0") == 0) { *signum_out = 0; return 1; }
    if (hey_string_value_compare_cstr(&sig_value, "TERM") == 0 || hey_string_value_compare_cstr(&sig_value, "SIGTERM") == 0) { *signum_out = SIGTERM; return 1; }
    if (hey_string_value_compare_cstr(&sig_value, "INT") == 0 || hey_string_value_compare_cstr(&sig_value, "SIGINT") == 0) { *signum_out = SIGINT; return 1; }
#if defined(SIGKILL)
    if (hey_string_value_compare_cstr(&sig_value, "KILL") == 0 || hey_string_value_compare_cstr(&sig_value, "SIGKILL") == 0) { *signum_out = SIGKILL; return 1; }
#endif
#if defined(SIGHUP)
    if (hey_string_value_compare_cstr(&sig_value, "HUP") == 0 || hey_string_value_compare_cstr(&sig_value, "SIGHUP") == 0) { *signum_out = SIGHUP; return 1; }
#endif
#if defined(SIGUSR1)
    if (hey_string_value_compare_cstr(&sig_value, "USR1") == 0 || hey_string_value_compare_cstr(&sig_value, "SIGUSR1") == 0) { *signum_out = SIGUSR1; return 1; }
#endif
#if defined(SIGUSR2)
    if (hey_string_value_compare_cstr(&sig_value, "USR2") == 0 || hey_string_value_compare_cstr(&sig_value, "SIGUSR2") == 0) { *signum_out = SIGUSR2; return 1; }
#endif
#if defined(SIGCONT)
    if (hey_string_value_compare_cstr(&sig_value, "CONT") == 0 || hey_string_value_compare_cstr(&sig_value, "SIGCONT") == 0) { *signum_out = SIGCONT; return 1; }
#endif
    return 0;
  }
  return 0;
}

HeyValue hey_process_signal_builtin(HeyValue target_value, HeyValue sig_value) {
  HeyFrameCleanup owned_frame;
  void *owned_slots[] = {&target_value, &sig_value};
  hey_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  hey_browser_capability_require("process execution");

  int signum = -1;
  if (!hey_process_parse_signal(sig_value, &signum)) {
    hey_owned_values_close(&owned_frame);
    return hey_io_error("process_signal_invalid", "Process.signal expects 0 or a supported signal name/number");
  }
#if defined(_WIN32)
  (void)signum;
  hey_owned_values_close(&owned_frame);
  return hey_io_error("process_signal_unavailable", "Process.signal is unavailable on Windows");
#else
  pid_t pid = -1;
  int handle_exited = 0;
  if (target_value.kind == HEY_IO_HANDLE && target_value.as.io_handle_value &&
      target_value.as.io_handle_value->io_kind == HEY_IO_PROCESS) {
    HeyIoHandle *child = target_value.as.io_handle_value;
    pthread_mutex_lock(&child->mutex);
    handle_exited = (signum == 0) ? hey_process_refresh(child, 0) : child->exited;
    pid = child->pid;
    pthread_mutex_unlock(&child->mutex);
  } else if (target_value.kind == HEY_INT && target_value.as.int_value > 0 &&
             target_value.as.int_value <= (long)INT_MAX) {
    pid = (pid_t)target_value.as.int_value;
  } else {
    hey_owned_values_close(&owned_frame);
    return hey_io_error("process_signal_invalid", "Process.signal expects a positive pid or child process handle");
  }
  hey_owned_values_close(&owned_frame);

  if (signum == 0) {
    if (handle_exited || pid <= 0) return hey_result_ok_take(hey_bool(0));
    errno = 0;
    if (kill(pid, 0) == 0 || errno == EPERM) return hey_result_ok_take(hey_bool(1));
    if (errno == ESRCH) return hey_result_ok_take(hey_bool(0));
    return hey_io_error("process_signal_failed", strerror(errno));
  }
  if (handle_exited || pid <= 0) {
    return hey_io_error("process_signal_failed", "child process has already exited");
  }
  errno = 0;
  if (kill(pid, signum) == 0) return hey_result_ok_take(hey_bool(1));
  return hey_io_error("process_signal_failed", strerror(errno));
#endif
}

/* Fixed-point magnitudes for parse_fixed accumulate unsigned and are checked
 * against the signed 64-bit range of their sign, so the negative end keeps its one extra value. */
#define HEY_FIXED_MAGNITUDE_LIMIT ((unsigned long)LONG_MAX + 1UL)

HEY_RT_INTERNAL int hey_fixed_digit_push(unsigned long *value, unsigned long digit) {
  if (*value > (HEY_FIXED_MAGNITUDE_LIMIT - digit) / 10) return 0;
  *value = *value * 10 + digit;
  return 1;
}

/* *out = sign * (whole * factor + fraction) when that fits in 64 bits; FRACTION is below FACTOR. */
HEY_RT_INTERNAL int hey_fixed_compose(unsigned long whole, unsigned long factor, unsigned long fraction, int negative, long *out) {
  unsigned long limit = negative ? HEY_FIXED_MAGNITUDE_LIMIT : (unsigned long)LONG_MAX;
  if (whole > (limit - fraction) / factor) return 0;
  unsigned long magnitude = whole * factor + fraction;
  *out = !negative ? (long)magnitude : magnitude == HEY_FIXED_MAGNITUDE_LIMIT ? LONG_MIN : -(long)magnitude;
  return 1;
}

long hey_cpu_count_builtin(void) {
#ifdef _SC_NPROCESSORS_ONLN
  long cpus = sysconf(_SC_NPROCESSORS_ONLN);
  if (cpus > 0) return cpus;
#endif
  return 1;
}

static long hey_bytes_to_long(unsigned long long value) {
  return value > (unsigned long long)LONG_MAX ? LONG_MAX : (long)value;
}

#if defined(__linux__)
static int hey_read_unsigned_file(const char *path, unsigned long long *value_out) {
  FILE *fp = fopen(path, "r");
  if (!fp) return 0;
  char buffer[128];
  int ok = fgets(buffer, sizeof(buffer), fp) != NULL;
  fclose(fp);
  if (!ok) return 0;
  char *start = buffer;
  while (*start && isspace((unsigned char)*start)) start++;
  if (strncmp(start, "max", 3) == 0) return 0;
  errno = 0;
  char *end = NULL;
  unsigned long long value = strtoull(start, &end, 10);
  if (errno != 0 || end == start) return 0;
  while (*end && isspace((unsigned char)*end)) end++;
  if (*end != '\0') return 0;
  *value_out = value;
  return 1;
}

/* Binding level = min memory.max from our cgroup-v2 dir up to the mount root; a fixed /sys/fs/cgroup/memory.max is ENOENT under systemd. 0 = cannot determine. */
static int hey_linux_cgroup_v2_binding(char *binding_dir, size_t dir_len,
                                       unsigned long long *limit_out) {
  const char *self_file = hey_test_hook_getenv("HEY_CGROUP_SELF_FILE");
  if (!self_file || !self_file[0]) self_file = "/proc/self/cgroup";
  const char *base = hey_test_hook_getenv("HEY_CGROUP_BASE");
  if (!base || !base[0]) base = "/sys/fs/cgroup";

  char rel[512];
  rel[0] = '\0';
  FILE *fp = fopen(self_file, "r");
  if (!fp) return 0;
  char line[600];
  while (fgets(line, sizeof(line), fp)) {
    if (strncmp(line, "0::", 3) == 0) {
      size_t n = strcspn(line + 3, "\n");
      if (n >= sizeof(rel)) n = sizeof(rel) - 1;
      memcpy(rel, line + 3, n);
      rel[n] = '\0';
      break;
    }
  }
  fclose(fp);
  /* No v2 entry at all (pure-v1 host): nothing to walk. */
  if (rel[0] == '\0') return 0;
  if (strcmp(rel, "/") == 0) rel[0] = '\0';

  char path[1024];
  if ((size_t)snprintf(path, sizeof(path), "%s%s", base, rel) >= sizeof(path)) return 0;

  size_t base_len = strlen(base);
  unsigned long long best = 0;
  char best_dir[1024];
  best_dir[0] = '\0';
  for (;;) {
    char probe[1100];
    unsigned long long v = 0;
    snprintf(probe, sizeof(probe), "%s/memory.max", path);
    if (hey_read_unsigned_file(probe, &v) && v > 0 && v < (1ULL << 60)) {
      if (best == 0 || v < best) {
        best = v;
        snprintf(best_dir, sizeof(best_dir), "%s", path);
      }
    }
    if (strlen(path) <= base_len) break;      /* just probed the mount root */
    char *slash = strrchr(path, '/');
    if (!slash || (size_t)(slash - path) < base_len) break;
    *slash = '\0';
  }
  if (best == 0) return 0;
  if (binding_dir && dir_len) snprintf(binding_dir, dir_len, "%s", best_dir);
  if (limit_out) *limit_out = best;
  return 1;
}

static unsigned long long hey_linux_cgroup_limit_bytes(void) {
  unsigned long long limit = 0;
  char dir[1024];
  if (hey_linux_cgroup_v2_binding(dir, sizeof(dir), &limit)) return limit;
  /* Legacy v1 root (and any host where the v2 walk found no limit). */
  if (!hey_read_unsigned_file("/sys/fs/cgroup/memory/memory.limit_in_bytes", &limit)) return 0;
  /* cgroup v1 often reports a huge sentinel instead of an explicit maximum. */
  return limit > 0 && limit < (1ULL << 60) ? limit : 0;
}

static unsigned long long hey_linux_cgroup_current_bytes(void) {
  unsigned long long limit = 0;
  char dir[1024];
  if (hey_linux_cgroup_v2_binding(dir, sizeof(dir), &limit)) {
    char probe[1100];
    unsigned long long current = 0;
    snprintf(probe, sizeof(probe), "%s/memory.current", dir);
    if (hey_read_unsigned_file(probe, &current)) return current;
    return 0;
  }
  {
    unsigned long long current = 0;
    if (hey_read_unsigned_file("/sys/fs/cgroup/memory/memory.usage_in_bytes", &current)) return current;
  }
  return 0;
}

static unsigned long long hey_linux_cgroup_available_bytes(void) {
  unsigned long long limit = hey_linux_cgroup_limit_bytes();
  if (limit == 0) return 0;
  unsigned long long current = hey_linux_cgroup_current_bytes();
  if (current == 0 && limit > 0) {
    /* current == 0 is ambiguous (fresh cgroup vs unreadable): report cannot-determine, not the whole budget as free. */
    return 0;
  }
  return current < limit ? limit - current : 0;
}
#endif

/* *dedicated_out: 1 for a cgroup memory.max (ours), 0 for whole-machine RAM; a 0 return means cannot determine, never a constant. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
unsigned long long hey_memory_governing_limit_bytes(int *dedicated_out) {
  int dedicated = 0;
  unsigned long long limit = 0;
#if defined(__APPLE__)
  {
    uint64_t host_total = 0;
    size_t size = sizeof(host_total);
    if (sysctlbyname("hw.memsize", &host_total, &size, NULL, 0) == 0 && host_total > 0) {
      limit = (unsigned long long)host_total;
    }
  }
#elif defined(__linux__)
  limit = hey_linux_cgroup_limit_bytes();
  if (limit > 0) {
    dedicated = 1;
  } else {
    struct sysinfo info;
    if (sysinfo(&info) == 0) {
      limit = (unsigned long long)info.totalram * (unsigned long long)info.mem_unit;
    }
  }
#endif
#if defined(_SC_PHYS_PAGES) && defined(_SC_PAGESIZE)
  if (limit == 0) {
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page_size > 0) limit = (unsigned long long)pages * (unsigned long long)page_size;
  }
#endif
  if (dedicated_out) *dedicated_out = dedicated;
  return limit;
}

long hey_memory_total_bytes_builtin(void) {
  unsigned long long total = 0;
#if defined(__APPLE__)
  uint64_t host_total = 0;
  size_t size = sizeof(host_total);
  if (sysctlbyname("hw.memsize", &host_total, &size, NULL, 0) == 0 && host_total > 0) total = host_total;
#elif defined(__linux__)
  struct sysinfo info;
  if (sysinfo(&info) == 0) total = (unsigned long long)info.totalram * (unsigned long long)info.mem_unit;
  unsigned long long cgroup_limit = hey_linux_cgroup_limit_bytes();
  if (cgroup_limit > 0 && (total == 0 || cgroup_limit < total)) total = cgroup_limit;
#endif
#if defined(_SC_PHYS_PAGES) && defined(_SC_PAGESIZE)
  if (total == 0) {
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page_size > 0) total = (unsigned long long)pages * (unsigned long long)page_size;
  }
#endif
  return hey_bytes_to_long(total);
}

long hey_memory_available_bytes_builtin(void) {
  unsigned long long available = 0;
#if defined(__APPLE__)
  mach_msg_type_number_t count = HOST_VM_INFO64_COUNT;
  vm_statistics64_data_t vm;
  vm_size_t page_size = 0;
  mach_port_t host = mach_host_self();
  if (host_page_size(host, &page_size) == KERN_SUCCESS &&
      host_statistics64(host, HOST_VM_INFO64, (host_info64_t)&vm, &count) == KERN_SUCCESS) {
    unsigned long long pages = (unsigned long long)vm.free_count + (unsigned long long)vm.inactive_count + (unsigned long long)vm.speculative_count;
    available = pages * (unsigned long long)page_size;
  }
#elif defined(__linux__)
  FILE *fp = fopen("/proc/meminfo", "r");
  if (fp) {
    char key[64];
    unsigned long long kb = 0;
    char unit[16];
    while (fscanf(fp, "%63s %llu %15s", key, &kb, unit) == 3) {
      if (strcmp(key, "MemAvailable:") == 0) { available = kb * 1024ULL; break; }
    }
    fclose(fp);
  }
  if (available == 0) {
    struct sysinfo info;
    if (sysinfo(&info) == 0) available = (unsigned long long)(info.freeram + info.bufferram) * (unsigned long long)info.mem_unit;
  }
  unsigned long long cgroup_available = hey_linux_cgroup_available_bytes();
  if (cgroup_available > 0 && (available == 0 || cgroup_available < available)) available = cgroup_available;
#endif
  unsigned long long total = (unsigned long long)hey_memory_total_bytes_builtin();
  if (total > 0 && available > total) available = total;
  return hey_bytes_to_long(available);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
long hey_memory_rss_bytes_builtin(void) {
#if defined(__APPLE__)
  mach_task_basic_info_data_t info;
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) == KERN_SUCCESS) {
    return hey_bytes_to_long((unsigned long long)info.resident_size);
  }
  return 0;
#elif defined(__linux__)
  FILE *fp = fopen("/proc/self/statm", "r");
  if (fp) {
    unsigned long long total_pages = 0, resident_pages = 0;
    if (fscanf(fp, "%llu %llu", &total_pages, &resident_pages) == 2) {
      fclose(fp);
      long page_size = sysconf(_SC_PAGESIZE);
      if (page_size > 0) return hey_bytes_to_long(resident_pages * (unsigned long long)page_size);
    } else fclose(fp);
  }
#endif
  struct rusage usage;
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    return hey_bytes_to_long((unsigned long long)usage.ru_maxrss * 1024ULL);
  }
  return 0;
}

/* Darwin phys_footprint (resident under-reports 8.5x: 715 vs 6,093 MB); Linux cgroup memory.current when limited else VmRSS+VmSwap; 0 = cannot measure, never RSS. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
long hey_memory_kill_pressure_bytes_builtin(void) {
#if defined(__APPLE__)
  task_vm_info_data_t info;
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) == KERN_SUCCESS &&
      count >= TASK_VM_INFO_REV1_COUNT) {
    /* phys_footprint exists only from task_vm_info revision 1: a short reply is uninitialised stack, so cannot-measure, never a number. */
    return hey_bytes_to_long((unsigned long long)info.phys_footprint);
  }
  return 0;
#elif defined(__linux__)
  /* (a) cgroup charge, only when a real limit exists, read at the BINDING ancestor so both sides come from one ledger. */
  if (hey_linux_cgroup_limit_bytes() > 0) {
    unsigned long long current = hey_linux_cgroup_current_bytes();
    if (current > 0) return hey_bytes_to_long(current);
  }
  /* (b) RSS + swap, the oom_badness inputs. */
  {
    FILE *fp = fopen("/proc/self/status", "r");
    if (fp) {
      char line[256];
      unsigned long long rss_kb = 0, swap_kb = 0, kb = 0;
      int have_rss = 0, have_swap = 0;
      while (fgets(line, sizeof(line), fp)) {
        if (!have_rss && sscanf(line, "VmRSS: %llu kB", &kb) == 1) { rss_kb = kb; have_rss = 1; }
        else if (!have_swap && sscanf(line, "VmSwap: %llu kB", &kb) == 1) { swap_kb = kb; have_swap = 1; }
        if (have_rss && have_swap) break;
      }
      fclose(fp);
      /* VmSwap is absent on no-swap kernels (VmRSS is then the whole truth); a missing VmRSS is a parse failure -> cannot measure. */
      if (have_rss) return hey_bytes_to_long((rss_kb + swap_kb) * 1024ULL);
    }
  }
  return 0;
#else
  /* No implementation and, by contract, no silent resident fallback; hey_web_monitor_main makes the 0 loud. */
  return 0;
#endif
}

HeyValue hey_path_exists_builtin(HeyValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  HeyFrameCleanup owned_frame;
  hey_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!hey_cstr_value_require(path_value, "path_exists path_value")) {
    hey_value_release(path_value); path_value = hey_nil();
    { HeyValue returned = hey_nil(); hey_frame_cleanup_pop(&owned_frame); return returned; }
  }

  hey_browser_capability_require("filesystem access");
  int exists = 0;
  if (path_value.kind == HEY_STRING) {
    struct stat st;
    HeyCstrLease lease;
    const char *path = hey_cstr_lease_take(&lease, &path_value, "path_exists path");
    if (path) {
      exists = stat(path, &st) == 0;
      hey_cstr_lease_close(&lease);
    }
  } else {
    hey_runtime_error("exists expects a path string");
  }
  hey_value_release(path_value); path_value = hey_nil();
  { HeyValue returned = hey_bool(exists); hey_frame_cleanup_pop(&owned_frame); return returned; }
}

/* Only named external metadata fields cross this checked adapter. Unrelated
 * document fields and full binary String payloads retain their counted domain. */
HEY_RT_INTERNAL int hey_cstr_fields_require(HeyValue object,const char *const *fields,size_t count,const char *context) {
  if(object.kind!=HEY_JSON||!object.as.json_value)return 1;
  for(size_t i=0;i<count;i++) {
    HeyValue *value=hey_json_find_value(object.as.json_value,fields[i]);
    if(value&&!hey_cstr_value_require(*value,context))return 0;
  }
  return 1;
}

HEY_RT_INTERNAL char *hey_object_field_cstr_dup(HeyValue object, const char *key) {
  HeyValue field = hey_json_get_key_borrowed(&object, key);
  char *out = NULL;
  if (field.kind == HEY_STRING) out = hey_value_to_owned_cstr(field);
  hey_value_release(field);
  return out;
}

HEY_RT_INTERNAL long hey_object_field_int(HeyValue object, const char *key, long fallback) {
  HeyValue field = hey_json_get_key_borrowed(&object, key);
  long out = fallback;
  if (field.kind == HEY_INT) out = field.as.int_value;
  hey_value_release(field);
  return out;
}

HEY_RT_INTERNAL int hey_mkdir_p_cstr(const char *path) {
  if (!path || !*path) return 0;
  char *tmp = hey_strdup(path);
  size_t len = strlen(tmp);
  if (len > 1 && tmp[len - 1] == '/') tmp[len - 1] = '\0';
  for (char *p = tmp + 1; *p; p++) {
    if (*p == '/') {
      *p = '\0';
      if (mkdir(tmp, 0777) != 0 && errno != EEXIST) { free(tmp); return 0; }
      *p = '/';
    }
  }
  if (mkdir(tmp, 0777) != 0 && errno != EEXIST) { free(tmp); return 0; }
  free(tmp);
  return 1;
}

/* HeySha256Ctx is defined in hey_rt_internal.h. */

HeyValue *hey_llvm_command_value(const char *command) {
  return hey_llvm_box_value(hey_command_builtin(hey_sds_value(command)));
}

HeyValue *hey_llvm_command_argv_value(HeyValue *argv) {
  return hey_llvm_box_value(hey_command_argv_builtin(argv ? hey_value_clone(*argv) : hey_json_empty_array()));
}

HeyValue *hey_llvm_command_argv_timeout_value(HeyValue *argv, long timeout_ms) {
  return hey_llvm_box_value(hey_command_argv_timeout_builtin(argv ? hey_value_clone(*argv) : hey_json_empty_array(), hey_int(timeout_ms)));
}

char *hey_llvm_env_executable_path_string(void) {
  HeyValue value = hey_env_executable_path_builtin();
  return hey_sds_take_string(value);
}

char *hey_llvm_env_cwd_string(void) {
  HeyValue value = hey_env_cwd_builtin();
  return hey_sds_take_string(value);
}

/* Declared rows env_os / env_arch (stdlib/HeyMirIntrinsics.hey): the same str shim shape as env_cwd, so Env.os()
 * and Env.arch() lower by their row instead of the retired stdlib sidecar (2026-09-09). */
char *hey_llvm_env_os_string(void) {
  HeyValue value = hey_env_os_builtin();
  return hey_sds_take_string(value);
}

char *hey_llvm_env_arch_string(void) {
  HeyValue value = hey_env_arch_builtin();
  return hey_sds_take_string(value);
}

/* The same checks and answer as hey_env_get_builtin, without making the name a String value and the answer a
 * String value first: the name is read through a borrowed view, and the variable's text is copied once,
 * straight into the SDS String returned. */
char *hey_llvm_env_get_string(const char *name) {
  HeyValue view = hey_string_borrowed_sds(name);
  if (!hey_cstr_value_require(view, "environment name")) return hey_short_string_text[0];
  hey_browser_capability_require("environment inspection");
  const char *value = getenv(name ? name : "");
  return value ? hey_sds_new(value, strlen(value)) : hey_short_string_text[0];
}

long hey_llvm_path_exists_i64(const char *path) {
  if (!path) return 0;

  HeyValue result = hey_path_exists_builtin(hey_sds_value(path));
  long out = hey_truthy(result) ? 1 : 0;
  hey_value_release(result);
  return out;
}

/* Resolved filesystem predicates borrow the tagged input. The language builtin
 * alone validates it and decides stat/symlink behavior; no string coercion here. */
long hey_llvm_value_is_file_i64(HeyValue *path) {
  HeyValue result = hey_path_is_file_builtin(path ? hey_value_clone(*path) : hey_nil());
  long out = hey_truthy(result) ? 1 : 0;
  hey_value_release(result);
  return out;
}

long hey_llvm_value_is_dir_i64(HeyValue *path) {
  HeyValue result = hey_path_is_dir_builtin(path ? hey_value_clone(*path) : hey_nil());
  long out = hey_truthy(result) ? 1 : 0;
  hey_value_release(result);
  return out;
}

/* These ABI entries borrow the caller's boxes. Consuming builtins receive
 * owned clones, so all tag checks and error order remain in their owner. */
HeyValue *hey_llvm_split_boxed_value(HeyValue *text, HeyValue *separator) {
  HeyValue tv = text ? *text : hey_nil();
  HeyValue sv = separator ? *separator : hey_nil();
  if (tv.kind == HEY_STRING && sv.kind == HEY_STRING) {
    HeyStr ts = hey_value_to_heystr_borrowed(&tv);
    HeyStr ss = hey_value_to_heystr_borrowed(&sv);
    return hey_llvm_split_str_value(&ts, &ss);
  }
  return hey_llvm_box_value(hey_split_builtin(text ? hey_value_clone(*text) : hey_nil(),
                                            separator ? hey_value_clone(*separator) : hey_nil()));
}

HeyValue *hey_llvm_split_value_str_value(HeyValue *text, const HeyStr *separator) {
  HeyValue tv = text ? *text : hey_nil();
  if (tv.kind == HEY_STRING && separator) {
    HeyStr ts = hey_value_to_heystr_borrowed(&tv);
    return hey_llvm_split_str_value(&ts, separator);
  }
  HeyValue sep_val = separator ? hey_string_from_str_owned(hey_str_to_owned(separator)) : hey_nil();
  return hey_llvm_box_value(hey_split_builtin(text ? hey_value_clone(*text) : hey_nil(), sep_val));
}

HeyValue *hey_llvm_allocations_value(void) {
  return hey_llvm_box_value(hey_allocations_value());
}

HeyValue *hey_llvm_command_env_argv_value(HeyValue *env, HeyValue *argv) {
  HeyValue env_value = env ? hey_value_clone(*env) : hey_json_empty_object();
  HeyValue argv_value = argv ? hey_value_clone(*argv) : hey_json_empty_array();
  return hey_llvm_box_value(hey_command_env_argv_builtin(env_value, argv_value));
}

HeyValue *hey_llvm_process_exec_env_argv_value(HeyValue *env, HeyValue *argv) {
  HeyValue env_value = env ? hey_value_clone(*env) : hey_json_empty_object();
  HeyValue argv_value = argv ? hey_value_clone(*argv) : hey_json_empty_array();
  return hey_llvm_box_value(hey_process_exec_env_argv_builtin(env_value, argv_value));
}

HeyValue *hey_llvm_process_signal_value(HeyValue *target, HeyValue *sig) {
  return hey_llvm_box_value(hey_process_signal_builtin(target ? hey_value_clone(*target) : hey_nil(),
                                                       sig ? hey_value_clone(*sig) : hey_nil()));
}

/* Async-signal-safe SIGTERM flag hook for graceful Distributed.drain(15_000).
 * The signal handler touches ONLY a lock-free atomic flag (no locks, no heap, no I/O). */
static _Atomic int hey_process_sigterm_flag = 0;
static pthread_mutex_t hey_process_sigterm_mutex = PTHREAD_MUTEX_INITIALIZER;
static int hey_process_sigterm_installed = 0;
#if !defined(_WIN32)
static struct sigaction hey_process_sigterm_prev;
#endif

static void hey_process_sigterm_handler(int sig) {
  (void)sig;
  atomic_store_explicit(&hey_process_sigterm_flag, 1, memory_order_release);
}

long hey_llvm_process_install_sigterm_handler_i64(void) {
  pthread_mutex_lock(&hey_process_sigterm_mutex);
  if (hey_process_sigterm_installed) {
    pthread_mutex_unlock(&hey_process_sigterm_mutex);
    return 1L;
  }
#if defined(_WIN32)
  void (*prev)(int) = signal(SIGTERM, hey_process_sigterm_handler);
  int ok = (prev != SIG_ERR);
#else
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = hey_process_sigterm_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  int ok = (sigaction(SIGTERM, &sa, &hey_process_sigterm_prev) == 0);
#endif
  if (ok) hey_process_sigterm_installed = 1;
  pthread_mutex_unlock(&hey_process_sigterm_mutex);
  return ok ? 1L : 0L;
}

long hey_llvm_process_sigterm_requested_i64(void) {
  return atomic_load_explicit(&hey_process_sigterm_flag, memory_order_acquire) ? 1L : 0L;
}

long hey_llvm_process_clear_sigterm_i64(void) {
  atomic_store_explicit(&hey_process_sigterm_flag, 0, memory_order_release);
  return 1L;
}

long hey_llvm_process_restore_sigterm_handler_i64(void) {
  pthread_mutex_lock(&hey_process_sigterm_mutex);
  if (!hey_process_sigterm_installed) {
    pthread_mutex_unlock(&hey_process_sigterm_mutex);
    return 1L;
  }
#if defined(_WIN32)
  (void)signal(SIGTERM, SIG_DFL);
#else
  (void)sigaction(SIGTERM, &hey_process_sigterm_prev, NULL);
#endif
  hey_process_sigterm_installed = 0;
  pthread_mutex_unlock(&hey_process_sigterm_mutex);
  return 1L;
}



long hey_llvm_now_ns_i64(void) {
  return (long)hey_now_ns();
}

long hey_llvm_unix_ms_i64(void) {
  return hey_unix_ms_now();
}


HeyValue *hey_llvm_process_tree_value(void) {
  return hey_llvm_box_value(hey_process_tree_value());
}

HeyValue *hey_llvm_env_fetch_value(HeyValue *name) { return hey_llvm_box_value(hey_env_fetch_builtin(HEY_F_CLONE(name))); }
HeyStr hey_llvm_env_fetch_str(const HeyStr *name) {
  if (!name) {
    HeyValue fail_res = hey_env_fetch_builtin(hey_nil());
    if (fail_res.kind == HEY_STRING) {
      HeyStr out = hey_value_to_heystr_owned(&fail_res);
      hey_value_release(fail_res);
      return out;
    }
    hey_value_release(fail_res);
    return hey_str_from_bytes("", 0);
  }
  HeyValue res = hey_env_fetch_builtin(hey_string_from_str_owned(hey_str_to_owned(name)));
  if (res.kind == HEY_STRING) {
    HeyStr out = hey_value_to_heystr_owned(&res);
    hey_value_release(res);
    return out;
  }
  hey_value_release(res);
  return hey_str_from_bytes("", 0);
}
HeyStr hey_llvm_env_fetch_boxed_str(HeyValue *name) {
  HeyValue res = hey_env_fetch_builtin(HEY_F_CLONE(name));
  if (res.kind == HEY_STRING) {
    HeyStr out = hey_value_to_heystr_owned(&res);
    hey_value_release(res);
    return out;
  }
  hey_value_release(res);
  return hey_str_from_bytes("", 0);
}
HeyValue *hey_llvm_process_exit_value(HeyValue *status) { return hey_llvm_box_value(hey_process_exit_builtin(HEY_F_CLONE(status))); }
HeyValue *hey_llvm_env_has_value(HeyValue *name) { return hey_llvm_box_value(hey_env_has_builtin(HEY_F_CLONE(name))); }
long hey_llvm_env_has_str_i64(const HeyStr *name) {
  if (!name) return 0L;
  HeyValue res = hey_env_has_builtin(hey_string_from_str_owned(hey_str_to_owned(name)));
  return res.as.bool_value ? 1L : 0L;
}
long hey_llvm_env_has_boxed_i64(HeyValue *name) {
  HeyValue res = hey_env_has_builtin(HEY_F_CLONE(name));
  return res.as.bool_value ? 1L : 0L;
}
