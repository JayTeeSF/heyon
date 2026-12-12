// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"


/* Unix epoch milliseconds, the one reading both Time.unix_ms entry points share. */
static long jyt_unix_ms_now(void) {
  struct timespec ts;
  if (timespec_get(&ts, TIME_UTC) != TIME_UTC) return (long)time(NULL) * 1000L;
  unsigned long long millis = (unsigned long long)ts.tv_sec * 1000ULL + (unsigned long long)ts.tv_nsec / 1000000ULL;
  return (long)millis;
}

static pthread_once_t jyt_process_sigchld_once = PTHREAD_ONCE_INIT;

/* Inherited SIGCHLD-ignore/SA_NOCLDWAIT auto-reaping makes waitpid report ECHILD, so normalize only those dispositions and keep explicit handlers */
static void jyt_process_normalize_sigchld_once(void) {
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

void jyt_runtime_require_waitable_children(void) {
  (void)pthread_once(&jyt_process_sigchld_once, jyt_process_normalize_sigchld_once);
}

static void jyt_command_free_argv(char **argv) {
  if (!argv) return;
  for (int i = 0; argv[i]; ++i) free(argv[i]);
  free(argv);
}

#if !defined(JYT_RUNTIME_NO_PROCESS_SPAWN)
static int jyt_buffer_append_bytes(char **buffer, size_t *length, const char *chunk, size_t n) {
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
#endif /* !JYT_RUNTIME_NO_PROCESS_SPAWN */

/* command(text) / Process.shell(text) always runs the text through the system shell
 * (/bin/sh -c on POSIX, cmd /c on Windows) (L-CLI-04): there is no hidden switch on metacharacters.
 * A program that must never meet a shell passes an argument list to the always-exec form,
 * Process.exec_command / Process.run_argv / Process.run_env_argv. */
static int jyt_command_run_shell(const char *command, char **buffer, size_t *length) {
#if defined(JYT_RUNTIME_NO_PROCESS_SPAWN)
  /* tvOS/watchOS: posix_spawn and execve are __API_UNAVAILABLE. */
  jyt_turn_flush_sends();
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
      if (!jyt_buffer_append_bytes(buffer, length, chunk, n)) break;
    }
    status = _pclose(pipe);
  }
  return status;
#else
  jyt_runtime_require_waitable_children();
  int status = -1;
  FILE *pipe = popen(command, "r");
  if (pipe) {
    char chunk[4096];
    size_t n = 0;
    while ((n = fread(chunk, 1, sizeof(chunk), pipe)) > 0) {
      if (!jyt_buffer_append_bytes(buffer, length, chunk, n)) break;
    }
    int rc = pclose(pipe);
    if (rc == -1) status = -1;
    else if (WIFEXITED(rc)) status = WEXITSTATUS(rc);
    else status = rc;
  }
  return status;
#endif /* JYT_RUNTIME_NO_PROCESS_SPAWN */
}

JytValue jyt_command_builtin(JytValue command_value) {
  JytFrameCleanup argument_frame; void *argument_slots[]={&command_value};
  jyt_frame_cleanup_push(&argument_frame, argument_slots, "V", 1);
  int command_is_string = command_value.kind == JYT_STRING;
  JytCstrLease command_lease;
  const char *command = command_is_string
    ? jyt_cstr_lease_take(&command_lease, &command_value, "command") : NULL;
  if (command_is_string && !command) { jyt_value_release(command_value); command_value=jyt_nil(); jyt_frame_cleanup_pop(&argument_frame); return jyt_nil(); }
  jyt_browser_capability_require("process execution");
  if (!command) jyt_runtime_error("command expects a command string");
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string("command_result"));
  jyt_json_object_set_take(out, "command", command ? jyt_string(command) : jyt_string(""));
  char *buffer = NULL;
  size_t length = 0;
  int status = -1;
  if (command) {
    status = jyt_command_run_shell(command, &buffer, &length);
  }
  jyt_json_object_set_take(out, "exit", jyt_int(status));
  jyt_json_object_set_take(out, "ok", jyt_bool(status == 0));
  jyt_json_object_set_take(out, "stdout", jyt_string_from_range(buffer ? buffer : "", length));
  free(buffer);
  if (command) jyt_cstr_lease_close(&command_lease);
  jyt_value_release(command_value); command_value=jyt_nil();
  jyt_frame_cleanup_pop(&argument_frame); return jyt_json_value_take(out);
}

static char **jyt_command_argv_from_array(JytValue argv_value, int *argc_out) {
  if (argv_value.kind != JYT_ARRAY) {
    jyt_runtime_error("command_argv expects an array of strings");
    if (argc_out) *argc_out = 0;
    return NULL;
  }
  JytJsonArray *array = argv_value.as.array_value;
  size_t count = array ? array->count : 0;
  /* Validate before allocating the owned output vector: ordinary failure can
   * unwind here without stranding an incompletely assembled malloc array. */
  for (size_t i = 0; i < count; i++) {
    JytValue elem = jyt_json_array_get_elem(array, i);
    if (elem.kind != JYT_STRING) {
      jyt_runtime_error("command_argv expects every arg to be a string");
      if (argc_out) *argc_out = 0;
      return NULL;
    }
    if (!jyt_cstr_value_require(elem, "command argument")) {
      if (argc_out) *argc_out = 0;
      return NULL;
    }
  }
  char **argv = (char **)jyt_xmalloc(sizeof(char *) * (count + 1));
  for (size_t i = 0; i < count; i++) {
    JytValue elem = jyt_json_array_get_elem(array, i);
    size_t length = jyt_string_value_length(&elem);
    argv[i] = (char *)jyt_xmalloc(length + 1);
    memcpy(argv[i], jyt_string_value_data(&elem), length);
    argv[i][length] = 0;
  }
  argv[count] = NULL;
  if (argc_out) *argc_out = (int)count;
  return argv;
}

static int jyt_command_run_direct_argv_capture(char **argv, char **envp,
                                                  long timeout_ms, int enforce_timeout,
                                                  char **stdout_buffer, size_t *stdout_length,
                                                  char **stderr_buffer, size_t *stderr_length,
                                                  int *timed_out);

#if !defined(JYT_RUNTIME_NO_PROCESS_SPAWN)
static void jyt_command_drain_fd(int fd, char **buffer, size_t *length, int *open_flag) {
  if (!open_flag || !*open_flag) return;
  char chunk[4096];
  for (;;) {
    ssize_t n = read(fd, chunk, sizeof(chunk));
    if (n > 0) {
      if (!jyt_buffer_append_bytes(buffer, length, chunk, (size_t)n)) {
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
#endif /* !JYT_RUNTIME_NO_PROCESS_SPAWN */

static int jyt_command_wait_status_code(int wait_status) {
  if (wait_status == -1) return -1;
  if (WIFEXITED(wait_status)) return WEXITSTATUS(wait_status);
  if (WIFSIGNALED(wait_status)) return 128 + WTERMSIG(wait_status);
  return wait_status;
}

static int jyt_command_run_direct_argv_capture(char **argv, char **envp,
                                                long timeout_ms, int enforce_timeout,
                                                char **stdout_buffer, size_t *stdout_length,
                                                char **stderr_buffer, size_t *stderr_length,
                                                int *timed_out) {
#if defined(JYT_RUNTIME_NO_PROCESS_SPAWN)
  (void)argv; (void)envp; (void)timeout_ms; (void)enforce_timeout;
  (void)stdout_buffer; (void)stdout_length;
  (void)stderr_buffer; (void)stderr_length;
  if (timed_out) *timed_out = 0;
  errno = ENOTSUP;
  return -1;
#else
  if (timed_out) *timed_out = 0;
  jyt_runtime_require_waitable_children();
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
  unsigned long long started_ns = jyt_now_ns();
  unsigned long long timeout_ns = enforce_timeout
    ? (unsigned long long)timeout_ms * 1000000ULL
    : 0ULL;

  while (!child_done || stdout_open || stderr_open) {
    if (enforce_timeout && !deadline_fired) {
      unsigned long long elapsed_ns = jyt_now_ns() - started_ns;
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
    jyt_command_drain_fd(stdout_fds[0], stdout_buffer, stdout_length, &stdout_open);
    jyt_command_drain_fd(stderr_fds[0], stderr_buffer, stderr_length, &stderr_open);

    if (!child_done) {
      pid_t waited = waitpid(pid, &wait_status, WNOHANG);
      if (waited == pid) child_done = 1;
      else if (waited < 0 && errno == ECHILD) child_done = 1;
    }
  }

  if (stdout_open) close(stdout_fds[0]);
  if (stderr_open) close(stderr_fds[0]);
  return jyt_command_wait_status_code(wait_status);
#endif /* JYT_RUNTIME_NO_PROCESS_SPAWN */
}

static int jyt_command_run_direct_argv_timeout(char **argv, long timeout_ms,
                                                char **stdout_buffer, size_t *stdout_length,
                                                char **stderr_buffer, size_t *stderr_length,
                                                int *timed_out) {
  return jyt_command_run_direct_argv_capture(argv, NULL, timeout_ms, 1,
                                             stdout_buffer, stdout_length,
                                             stderr_buffer, stderr_length,
                                             timed_out);
}

static int jyt_command_run_direct_argv(char **argv,
                                       char **stdout_buffer, size_t *stdout_length,
                                       char **stderr_buffer, size_t *stderr_length) {
  return jyt_command_run_direct_argv_capture(argv, NULL, 0, 0,
                                             stdout_buffer, stdout_length,
                                             stderr_buffer, stderr_length,
                                             NULL);
}

static int jyt_envp_base_entry_is_overridden(const char *entry, JytJsonObject *overrides) {
  if (!entry) return 0;
  const char *eq = strchr(entry, '=');
  size_t key_len = eq ? (size_t)(eq - entry) : strlen(entry);
  JYT_JSON_FOREACH_KV(entry_key, entry_value, overrides) {
    const char *key = entry_key ? entry_key : "";
    if (strlen(key) == key_len && strncmp(entry, key, key_len) == 0) return 1;
  }
  return 0;
}

static int jyt_envp_validate_object(JytJsonObject *overrides) {
  JYT_JSON_FOREACH_KV(entry_key, entry_value, overrides) {
    size_t length = jyt_json_key_length_at(overrides, entry_key__i);
    if (!jyt_cstr_range_require(entry_key, length, "environment key") ||
        (entry_value->kind != JYT_NIL && !jyt_cstr_value_require(*entry_value, "environment value"))) return 0;
    if (!length || memchr(entry_key, '=', length)) {
      jyt_runtime_error("environment key must be nonempty and contain no '='");
      return 0;
    }
  }
  return 1;
}

static char **jyt_envp_from_object(JytValue env_value) {
  if (env_value.kind != JYT_JSON) {
    jyt_runtime_error("command_env_argv expects an env object and an array of strings");
    return NULL;
  }
  JytJsonObject *overrides = env_value.as.json_value;
  /* Validate the full key/value domain before constructing an environment or
   * spawning a child. A rejected environment must not mean 'inherit ambient'. */
  if (!jyt_envp_validate_object(overrides)) return NULL;
  size_t base_count = 0;
  while (environ && environ[base_count]) base_count++;
  size_t extra_count = jyt_json_object_count(overrides);
  char **envp = (char **)jyt_xmalloc(sizeof(char *) * (base_count + extra_count + 1));
  size_t out = 0;
  // Drop base entries whose key is overridden: env lookups return the FIRST match, so a duplicate would let the stale inherited value win
  for (size_t i = 0; i < base_count; i++) {
    if (jyt_envp_base_entry_is_overridden(environ[i], overrides)) continue;
    envp[out++] = jyt_strdup(environ[i]);
  }
  JYT_JSON_FOREACH_KV(entry_key, entry_value, overrides) {
    if (entry_value->kind == JYT_NIL) continue;
    const char *value = entry_value->kind == JYT_STRING ? jyt_string_value_data(entry_value) : "";
    size_t key_len = jyt_json_key_length_at(overrides, entry_key__i);
    size_t value_len = entry_value->kind == JYT_STRING ? jyt_string_length(entry_value) : 0;
    char *entry = (char *)jyt_xmalloc(key_len + value_len + 2);
    memcpy(entry, entry_key ? entry_key : "", key_len);
    entry[key_len] = '=';
    memcpy(entry + key_len + 1, value ? value : "", value_len);
    entry[key_len + value_len + 1] = 0;
    envp[out++] = entry;
  }
  envp[out] = NULL;
  return envp;
}

static void jyt_envp_free(char **envp) {
  if (!envp) return;
  for (size_t i = 0; envp[i]; i++) free(envp[i]);
  free(envp);
}

static int jyt_command_run_direct_argv_env(char **argv, char **envp,
                                           char **stdout_buffer, size_t *stdout_length,
                                           char **stderr_buffer, size_t *stderr_length) {
  return jyt_command_run_direct_argv_capture(argv, envp, 0, 0,
                                             stdout_buffer, stdout_length,
                                             stderr_buffer, stderr_length,
                                             NULL);
}

JytValue jyt_command_argv_builtin(JytValue argv_value) {
  JytFrameCleanup argument_frame; void *argument_slots[]={&argv_value};
  jyt_frame_cleanup_push(&argument_frame, argument_slots, "V", 1);
  jyt_browser_capability_require("process execution");
  int argc = 0;
  char **argv = jyt_command_argv_from_array(argv_value, &argc);
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string("command_result"));
  jyt_json_object_set_take(out, "args", jyt_value_clone(argv_value));
  char *stdout_buffer = NULL;
  char *stderr_buffer = NULL;
  size_t stdout_length = 0;
  size_t stderr_length = 0;
  int status = (argv && argc > 0)
    ? jyt_command_run_direct_argv(argv, &stdout_buffer, &stdout_length, &stderr_buffer, &stderr_length)
    : -1;
  jyt_json_object_set_take(out, "exit", jyt_int(status));
  jyt_json_object_set_take(out, "ok", jyt_bool(status == 0));
  jyt_json_object_set_take(out, "stdout", jyt_string_from_range(stdout_buffer ? stdout_buffer : "", stdout_length));
  jyt_json_object_set_take(out, "stderr", jyt_string_from_range(stderr_buffer ? stderr_buffer : "", stderr_length));
  free(stdout_buffer);
  free(stderr_buffer);
  jyt_command_free_argv(argv);
  jyt_value_release(argv_value); argv_value=jyt_nil();
  jyt_frame_cleanup_pop(&argument_frame); return jyt_json_value_take(out);
}

JytValue jyt_command_argv_timeout_builtin(JytValue argv_value, JytValue timeout_ms_value) {
  JytFrameCleanup argument_frame; void *argument_slots[]={&argv_value,&timeout_ms_value};
  jyt_frame_cleanup_push(&argument_frame, argument_slots, "VV", 2);
  jyt_browser_capability_require("process execution");
  int argc = 0;
  char **argv = jyt_command_argv_from_array(argv_value, &argc);
  long timeout_ms = timeout_ms_value.kind == JYT_INT ? timeout_ms_value.as.int_value : 0;
  if (timeout_ms <= 0) jyt_runtime_error("command_argv_timeout expects a positive timeout in milliseconds");
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string("command_result"));
  jyt_json_object_set_take(out, "args", jyt_value_clone(argv_value));
  jyt_json_object_set_take(out, "timeout_ms", jyt_int(timeout_ms));
  char *stdout_buffer = NULL;
  char *stderr_buffer = NULL;
  size_t stdout_length = 0;
  size_t stderr_length = 0;
  int timed_out = 0;
  int status = (argv && argc > 0 && timeout_ms > 0)
    ? jyt_command_run_direct_argv_timeout(argv, timeout_ms, &stdout_buffer, &stdout_length, &stderr_buffer, &stderr_length, &timed_out)
    : -1;
  jyt_json_object_set_take(out, "exit", jyt_int(status));
  jyt_json_object_set_take(out, "ok", jyt_bool(status == 0 && !timed_out));
  jyt_json_object_set_take(out, "timed_out", jyt_bool(timed_out));
  jyt_json_object_set_take(out, "stdout", jyt_string_from_range(stdout_buffer ? stdout_buffer : "", stdout_length));
  jyt_json_object_set_take(out, "stderr", jyt_string_from_range(stderr_buffer ? stderr_buffer : "", stderr_length));
  free(stdout_buffer);
  free(stderr_buffer);
  jyt_command_free_argv(argv);
  jyt_value_release(timeout_ms_value); timeout_ms_value=jyt_nil();
  jyt_value_release(argv_value); argv_value=jyt_nil();
  jyt_frame_cleanup_pop(&argument_frame); return jyt_json_value_take(out);
}

JytValue jyt_command_env_argv_builtin(JytValue env_value, JytValue argv_value) {
  JytFrameCleanup argument_frame; void *argument_slots[]={&env_value,&argv_value};
  jyt_frame_cleanup_push(&argument_frame, argument_slots, "VV", 2);
  jyt_browser_capability_require("process execution");
  int argc = 0;
  char **argv = jyt_command_argv_from_array(argv_value, &argc);
  char **envp = jyt_envp_from_object(env_value);
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "kind", jyt_string("command_result"));
  jyt_json_object_set_take(out, "env", jyt_value_clone(env_value));
  jyt_json_object_set_take(out, "args", jyt_value_clone(argv_value));
  char *stdout_buffer = NULL;
  char *stderr_buffer = NULL;
  size_t stdout_length = 0;
  size_t stderr_length = 0;
  int status = (argv && argc > 0 && envp)
    ? jyt_command_run_direct_argv_env(argv, envp, &stdout_buffer, &stdout_length, &stderr_buffer, &stderr_length)
    : -1;
  jyt_json_object_set_take(out, "exit", jyt_int(status));
  jyt_json_object_set_take(out, "ok", jyt_bool(status == 0));
  jyt_json_object_set_take(out, "stdout", jyt_string_from_range(stdout_buffer ? stdout_buffer : "", stdout_length));
  jyt_json_object_set_take(out, "stderr", jyt_string_from_range(stderr_buffer ? stderr_buffer : "", stderr_length));
  free(stdout_buffer);
  free(stderr_buffer);
  jyt_envp_free(envp);
  jyt_command_free_argv(argv);
  jyt_value_release(env_value); env_value=jyt_nil();
  jyt_value_release(argv_value); argv_value=jyt_nil();
  jyt_frame_cleanup_pop(&argument_frame); return jyt_json_value_take(out);
}

#if !defined(_WIN32) && !defined(JYT_RUNTIME_NO_PROCESS_SPAWN)
static const char *jyt_envp_last_value(char **envp, const char *name) {
  if (!envp || !name) return NULL;
  size_t name_len = strlen(name);
  const char *value = NULL;
  for (size_t i = 0; envp[i]; i++) {
    if (strncmp(envp[i], name, name_len) == 0 && envp[i][name_len] == '=')
      value = envp[i] + name_len + 1;
  }
  return value;
}
#endif /* !_WIN32 && !JYT_RUNTIME_NO_PROCESS_SPAWN */

#if !defined(_WIN32)
static int jyt_execve_with_path(char **argv, char **envp) {
#if defined(JYT_RUNTIME_NO_PROCESS_SPAWN)
  (void)argv; (void)envp;
  errno = ENOTSUP;
  return -1;
#else
  if (!argv || !argv[0] || !*argv[0]) {
    errno = EINVAL;
    return -1;
  }
  if (strchr(argv[0], '/')) return execve(argv[0], argv, envp ? envp : environ);

  const char *path = jyt_envp_last_value(envp, "PATH");
  if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
  char *copy = jyt_strdup(path);
  int saved = ENOENT;
  char *cursor = copy;
  while (cursor) {
    char *separator = strchr(cursor, ':');
    if (separator) *separator = '\0';
    const char *directory = *cursor ? cursor : ".";
    size_t size = strlen(directory) + strlen(argv[0]) + 2;
    char *candidate = (char *)jyt_xmalloc(size);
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
#endif /* JYT_RUNTIME_NO_PROCESS_SPAWN */
}
#endif

JytValue jyt_process_exec_env_argv_builtin(JytValue env_value, JytValue argv_value) {
  JytFrameCleanup argument_frame; void *argument_slots[]={&env_value,&argv_value};
  jyt_frame_cleanup_push(&argument_frame, argument_slots, "VV", 2);
  jyt_browser_capability_require("process execution");
  int argc = 0;
  char **argv = jyt_command_argv_from_array(argv_value, &argc);
  char **envp = jyt_envp_from_object(env_value);
  if (!argv || !envp || argc <= 0 || !argv[0] || !*argv[0]) {
    jyt_envp_free(envp);
    jyt_command_free_argv(argv);
    jyt_value_release(env_value); env_value=jyt_nil();
    jyt_value_release(argv_value); argv_value=jyt_nil();
    jyt_frame_cleanup_pop(&argument_frame); return jyt_result_error_cstr("process_exec_invalid", "Process.exec_env_argv expects a non-empty argv array");
  }

  fflush(NULL);
#if defined(_WIN32)
  intptr_t status = _spawnvpe(_P_OVERLAY, argv[0], (const char * const *)argv, (const char * const *)envp);
  (void)status;
#else
  (void)jyt_execve_with_path(argv, envp);
#endif
  int error_number = errno;
  char message[512];
  snprintf(message, sizeof(message), "could not execute %s: %s", argv[0], strerror(error_number));
  jyt_envp_free(envp);
  jyt_command_free_argv(argv);
  jyt_value_release(env_value); env_value=jyt_nil();
  jyt_value_release(argv_value); argv_value=jyt_nil();
  jyt_frame_cleanup_pop(&argument_frame); return jyt_result_error_cstr("process_exec_failed", message);
}

JytValue jyt_env_cwd_builtin(void) {
  jyt_browser_capability_require("environment inspection");
  char *cwd = getcwd(NULL, 0);
  if (!cwd) return jyt_string(".");
  JytValue out = jyt_string(cwd);
  free(cwd);
  return out;
}

JytValue jyt_env_pid_builtin(void) {
  jyt_browser_capability_require("environment inspection");
#if defined(_WIN32)
  return jyt_int((long)_getpid());
#else
  return jyt_int((long)getpid());
#endif
}

JytValue jyt_env_executable_path_builtin(void) {
  jyt_browser_capability_require("environment inspection");
#if defined(__APPLE__)
  uint32_t size = 0;
  (void)_NSGetExecutablePath(NULL, &size);
  if (size == 0) return jyt_string("");
  char *buffer = (char *)jyt_xmalloc((size_t)size + 1);
  if (_NSGetExecutablePath(buffer, &size) != 0) {
    free(buffer);
    return jyt_string("");
  }
  buffer[size] = '\0';
  char *canon = realpath(buffer, NULL);
  JytValue out = jyt_string(canon ? canon : buffer);
  free(canon);
  free(buffer);
  return out;
#elif defined(__linux__)
  size_t capacity = 256;
  for (;;) {
    char *buffer = (char *)jyt_xmalloc(capacity + 1);
    ssize_t count = readlink("/proc/self/exe", buffer, capacity);
    if (count < 0) {
      free(buffer);
      return jyt_string("");
    }
    if ((size_t)count < capacity) {
      buffer[count] = '\0';
      JytValue out = jyt_string(buffer);
      free(buffer);
      return out;
    }
    free(buffer);
    capacity *= 2;
    if (capacity > 1024 * 1024) return jyt_string("");
  }
#else
  return jyt_string("");
#endif
}

JytValue jyt_env_os_builtin(void) {
#if defined(__APPLE__)
  return jyt_string("Darwin");
#elif defined(__linux__)
  return jyt_string("Linux");
#else
  return jyt_string("Unknown");
#endif
}

JytValue jyt_env_arch_builtin(void) {
#if defined(__aarch64__) || defined(__arm64__)
  return jyt_string("arm64");
#elif defined(__x86_64__) || defined(_M_X64)
  return jyt_string("x86_64");
#else
  return jyt_string("unknown");
#endif
}

/* Compiler-private execution metadata is supplied only by its live bootstrap
 * owner. Compiled applications have no owner and cannot inherit its authority. */

/* Process.exit(status): flushes stdout and stderr, then ends the whole program with the status, like Go's os.Exit.
 * No further code runs, on any thread, and no cleanup runs, so libraries use `fail` instead. A status that is not an
 * Int from 0 to 255 fails fast. Decided 2026-10-29 by the coordinator. */
JytValue jyt_process_exit_builtin(JytValue status_value) {
  if (status_value.kind != JYT_INT || status_value.as.int_value < 0 || status_value.as.int_value > 255) {
    jyt_value_release(status_value);
    jyt_runtime_error("Process.exit: the status must be an Int from 0 to 255");
    return jyt_nil();
  }
  int status = (int)status_value.as.int_value;
  if (__builtin_expect(jyt_opt_profile_enabled, 0)) jyt_opt_profile_report_once(0);
  pthread_mutex_lock(&jyt_stdout_mutex);
  fflush(NULL);
  _exit(status);
}

/* Env distinguishes an empty variable from an absent one (L-LAN-09). The lookup gives the value and whether the
 * variable exists; Env.get keeps its "absent reads as empty" meaning, and these two say which it was. */
static const char *jyt_env_lookup(const JytValue *name_value, const char *who) {
  if (!jyt_cstr_value_require(*name_value, "environment name")) return NULL;
  jyt_browser_capability_require("environment inspection");
  if (name_value->kind != JYT_STRING || !jyt_string_value_data(name_value)) {
    char message[96];
    snprintf(message, sizeof(message), "%s expects a string name", who);
    jyt_runtime_error(message);
    return NULL;
  }
  JytCstrLease name_lease;
  const char *name = jyt_cstr_lease_open(&name_lease, name_value, "environment name");
  if (!name) return NULL;
  const char *value = getenv(name);
  jyt_cstr_lease_close(&name_lease);
  return value;
}

/* Env.has?(name): true when the variable is set, even to the empty string. */
JytValue jyt_env_has_builtin(JytValue name_value) {
  JytFrameCleanup argument_frame; void *argument_slots[]={&name_value};
  jyt_frame_cleanup_push(&argument_frame, argument_slots, "V", 1);
  const char *value = jyt_env_lookup(&name_value, "Env.has?");
  jyt_value_release(name_value); name_value=jyt_nil();
  jyt_frame_cleanup_pop(&argument_frame); return jyt_bool(value != NULL);
}

/* Env.fetch(name): the value, which may be empty; an absent variable fails fast, naming it (Ruby's ENV.fetch). */
JytValue jyt_env_fetch_builtin(JytValue name_value) {
  JytFrameCleanup argument_frame; void *argument_slots[]={&name_value};
  jyt_frame_cleanup_push(&argument_frame, argument_slots, "V", 1);
  const char *value = jyt_env_lookup(&name_value, "Env.fetch");
  if (!value) {
    char message[256];
    int shown = name_value.kind == JYT_STRING && jyt_string_value_length(&name_value) < 160 ? (int)jyt_string_value_length(&name_value) : 160;
    snprintf(message, sizeof(message), "key: environment variable %.*s is not set", shown,
             name_value.kind == JYT_STRING && jyt_string_value_data(&name_value) ? jyt_string_value_data(&name_value) : "");
    jyt_value_release(name_value); name_value=jyt_nil();
    jyt_runtime_error(message);
    jyt_frame_cleanup_pop(&argument_frame); return jyt_string("");
  }
  JytValue out = jyt_string(value);
  jyt_value_release(name_value); name_value=jyt_nil();
  jyt_frame_cleanup_pop(&argument_frame); return out;
}



static JytIoHandle *jyt_io_process_handle(JytValue value, const char *operation) {
  if (value.kind != JYT_IO_HANDLE || !value.as.io_handle_value || value.as.io_handle_value->io_kind != JYT_IO_PROCESS) {
    char message[160]; snprintf(message, sizeof(message), "%s expects a child process handle", operation);
    jyt_runtime_error(message); return NULL;
  }
  return value.as.io_handle_value;
}

JytValue jyt_pipes_create_builtin(JytValue capacity_value) {
  (void)capacity_value;
  int fds[2];
  if (pipe(fds) != 0) { jyt_value_release(capacity_value); return jyt_io_error("pipe_create_failed", strerror(errno)); }
  JytIoHandle *reader = jyt_io_handle_new(JYT_IO_PIPE_READ, fds[0], NULL, "pipe-reader");
  JytIoHandle *writer = jyt_io_handle_new(JYT_IO_PIPE_WRITE, fds[1], NULL, "pipe-writer");
  JytJsonObject *pair = jyt_json_object_new();
  jyt_json_object_set_take(pair, "reader", jyt_io_handle_value_take(reader));
  jyt_json_object_set_take(pair, "writer", jyt_io_handle_value_take(writer));
  jyt_value_release(capacity_value);
  return jyt_result_ok_take(jyt_json_value_take(pair));
}

#if defined(JYT_RUNTIME_NO_PROCESS_SPAWN) || defined(_WIN32)
JytValue jyt_process_spawn_builtin(JytValue argv_value, JytValue options_value) {
  jyt_value_release(argv_value);
  jyt_value_release(options_value);
  return jyt_io_error("process_spawn_unavailable",
                      "process spawn is unavailable on this platform");
}
#else
enum {
  JYT_SPAWN_STDIO_PIPE = 0,
  JYT_SPAWN_STDIO_INHERIT = 1,
  JYT_SPAWN_STDIO_NULL = 2,
  JYT_SPAWN_STDIO_HANDLE = 3
};

static int jyt_spawn_parse_stdio_opt(JytJsonObject *opts, const char *key, int *mode_out, int *fd_out, FILE **flush_out) {
  *mode_out = JYT_SPAWN_STDIO_PIPE;
  *fd_out = -1;
  *flush_out = NULL;
  if (!opts) return 1;
  JytValue *val = jyt_json_find_value(opts, key);
  if (!val || val->kind == JYT_NIL) return 1;
  if (val->kind == JYT_STRING) {
    if (jyt_string_value_compare_cstr(val, "pipe") == 0) { *mode_out = JYT_SPAWN_STDIO_PIPE; return 1; }
    if (jyt_string_value_compare_cstr(val, "inherit") == 0) { *mode_out = JYT_SPAWN_STDIO_INHERIT; return 1; }
    if (jyt_string_value_compare_cstr(val, "null") == 0) { *mode_out = JYT_SPAWN_STDIO_NULL; return 1; }
    return 0;
  }
  if (val->kind == JYT_IO_HANDLE && val->as.io_handle_value) {
    JytIoHandle *h = val->as.io_handle_value;
    if (h->poisoned || (h->io_kind != JYT_IO_FILE && h->io_kind != JYT_IO_PIPE_READ && h->io_kind != JYT_IO_PIPE_WRITE)) return 0;
    pthread_mutex_lock(&h->mutex);
    int closed = h->closed;
    int fd = h->fd;
    FILE *fp = h->file;
    pthread_mutex_unlock(&h->mutex);
    if (closed || fd < 0) return 0;
    *mode_out = JYT_SPAWN_STDIO_HANDLE;
    *fd_out = fd;
    *flush_out = fp;
    return 1;
  }
  return 0;
}

static void jyt_spawn_close_pipes(int pipe_fds[3][2]) {
  for (int s = 0; s < 3; s++) {
    if (pipe_fds[s][0] >= 0) close(pipe_fds[s][0]);
    if (pipe_fds[s][1] >= 0) close(pipe_fds[s][1]);
  }
}

JytValue jyt_process_spawn_builtin(JytValue argv_value, JytValue options_value) {
  JytFrameCleanup owned_frame;
  void *owned_slots[] = {&argv_value, &options_value};
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  jyt_browser_capability_require("process execution");
  jyt_runtime_require_waitable_children();

  if (options_value.kind != JYT_NIL && (options_value.kind != JYT_JSON || !options_value.as.json_value)) {
    jyt_owned_values_close(&owned_frame);
    return jyt_io_error("process_spawn_invalid", "Process.spawn options must be an object or nil");
  }
  JytJsonObject *opts = options_value.kind == JYT_JSON ? options_value.as.json_value : NULL;
  JytValue *cwd_val = opts ? jyt_json_find_value(opts, "cwd") : NULL;
  if (cwd_val && cwd_val->kind != JYT_NIL) {
    if (!jyt_cstr_value_require(*cwd_val, "Process.spawn cwd")) {
      jyt_owned_values_close(&owned_frame);
      return jyt_nil();
    }
    if (cwd_val->kind != JYT_STRING || jyt_string_length(cwd_val) == 0) {
      jyt_owned_values_close(&owned_frame);
      return jyt_io_error("process_spawn_invalid", "Process.spawn cwd must be a non-empty string");
    }
  }
  int detached = 0;
  JytValue *det_val = opts ? jyt_json_find_value(opts, "detached") : NULL;
  if (det_val && det_val->kind != JYT_NIL) {
    if (det_val->kind != JYT_BOOL) {
      jyt_owned_values_close(&owned_frame);
      return jyt_io_error("process_spawn_invalid", "Process.spawn detached must be a Bool");
    }
    detached = det_val->as.bool_value ? 1 : 0;
  }
  JytValue *env_val = opts ? jyt_json_find_value(opts, "env") : NULL;
  if (env_val && env_val->kind != JYT_NIL) {
    if (env_val->kind != JYT_JSON || !env_val->as.json_value) {
      jyt_owned_values_close(&owned_frame);
      return jyt_io_error("process_spawn_invalid", "Process.spawn env must be an object or nil");
    }
    if (!jyt_envp_validate_object(env_val->as.json_value)) {
      jyt_owned_values_close(&owned_frame);
      return jyt_nil();
    }
  }
  int stdio_mode[3];
  int stdio_hfd[3];
  FILE *stdio_fp[3];
  if (!jyt_spawn_parse_stdio_opt(opts, "stdin", &stdio_mode[0], &stdio_hfd[0], &stdio_fp[0]) ||
      !jyt_spawn_parse_stdio_opt(opts, "stdout", &stdio_mode[1], &stdio_hfd[1], &stdio_fp[1]) ||
      !jyt_spawn_parse_stdio_opt(opts, "stderr", &stdio_mode[2], &stdio_hfd[2], &stdio_fp[2])) {
    jyt_owned_values_close(&owned_frame);
    return jyt_io_error("process_spawn_invalid", "Process.spawn stdio option must be 'pipe', 'inherit', 'null', or an open file/pipe handle");
  }

  int argc = 0;
  char **argv = jyt_command_argv_from_array(argv_value, &argc);
  if (!argv || argc == 0 || !argv[0] || !*argv[0]) {
    jyt_command_free_argv(argv);
    jyt_owned_values_close(&owned_frame);
    return jyt_io_error("process_spawn_invalid", "Process.spawn expects a non-empty argv array");
  }
  char **custom_envp = (env_val && env_val->kind == JYT_JSON) ? jyt_envp_from_object(*env_val) : NULL;
  char *cwd_cstr = (cwd_val && cwd_val->kind == JYT_STRING) ? jyt_value_to_owned_cstr(*cwd_val) : NULL;

  int pipe_fds[3][2] = {{-1, -1}, {-1, -1}, {-1, -1}};
  int errpipe[2] = {-1, -1};
  for (int s = 0; s < 3; s++) {
    if (stdio_mode[s] == JYT_SPAWN_STDIO_PIPE) {
      if (pipe(pipe_fds[s]) != 0) {
        int saved = errno;
        jyt_spawn_close_pipes(pipe_fds);
        free(cwd_cstr); jyt_envp_free(custom_envp); jyt_command_free_argv(argv);
        jyt_owned_values_close(&owned_frame);
        return jyt_io_error("process_pipe_failed", strerror(saved));
      }
      int parent_end = (s == 0) ? pipe_fds[s][1] : pipe_fds[s][0];
      (void)fcntl(parent_end, F_SETFD, FD_CLOEXEC);
    }
    if (stdio_fp[s]) fflush(stdio_fp[s]);
  }
  if (pipe(errpipe) != 0) {
    int saved = errno;
    jyt_spawn_close_pipes(pipe_fds);
    free(cwd_cstr); jyt_envp_free(custom_envp); jyt_command_free_argv(argv);
    jyt_owned_values_close(&owned_frame);
    return jyt_io_error("process_pipe_failed", strerror(saved));
  }
  (void)fcntl(errpipe[0], F_SETFD, FD_CLOEXEC);
  (void)fcntl(errpipe[1], F_SETFD, FD_CLOEXEC);

  pid_t pid = fork();
  if (pid < 0) {
    int saved = errno;
    close(errpipe[0]); close(errpipe[1]);
    jyt_spawn_close_pipes(pipe_fds);
    free(cwd_cstr); jyt_envp_free(custom_envp); jyt_command_free_argv(argv);
    jyt_owned_values_close(&owned_frame);
    return jyt_io_error("process_spawn_failed", strerror(saved));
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
      if (stdio_mode[s] == JYT_SPAWN_STDIO_PIPE) {
        child_src[s] = (s == 0) ? pipe_fds[0][0] : pipe_fds[s][1];
      } else if (stdio_mode[s] == JYT_SPAWN_STDIO_HANDLE) {
        child_src[s] = stdio_hfd[s];
      } else if (stdio_mode[s] == JYT_SPAWN_STDIO_NULL) {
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
  jyt_envp_free(custom_envp);
  jyt_command_free_argv(argv);
  jyt_owned_values_close(&owned_frame);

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
    return jyt_io_error("process_spawn_failed", strerror(saved));
  }

  JytIoHandle *child = jyt_io_handle_new(JYT_IO_PROCESS, -1, NULL, "child-process");
  child->pid = pid;
  JytValue stdin_v = stdio_mode[0] == JYT_SPAWN_STDIO_PIPE
    ? jyt_io_handle_value_take(jyt_io_handle_new(JYT_IO_PIPE_WRITE, pipe_fds[0][1], NULL, "child-stdin"))
    : jyt_nil();
  JytValue stdout_v = stdio_mode[1] == JYT_SPAWN_STDIO_PIPE
    ? jyt_io_handle_value_take(jyt_io_handle_new(JYT_IO_PIPE_READ, pipe_fds[1][0], NULL, "child-stdout"))
    : jyt_nil();
  JytValue stderr_v = stdio_mode[2] == JYT_SPAWN_STDIO_PIPE
    ? jyt_io_handle_value_take(jyt_io_handle_new(JYT_IO_PIPE_READ, pipe_fds[2][0], NULL, "child-stderr"))
    : jyt_nil();
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "child", jyt_io_handle_value_take(child));
  jyt_json_object_set_take(out, "stdin", stdin_v);
  jyt_json_object_set_take(out, "stdout", stdout_v);
  jyt_json_object_set_take(out, "stderr", stderr_v);
  jyt_json_object_set_take(out, "pid", jyt_int((long)pid));
  return jyt_result_ok_take(jyt_json_value_take(out));
}
#endif /* JYT_RUNTIME_NO_PROCESS_SPAWN */

static int jyt_process_refresh(JytIoHandle *handle, int block) {
  jyt_turn_flush_sends();
  if (handle->exited) return 1;
  int status = 0;
  pid_t waited;
  do { waited = waitpid(handle->pid, &status, block ? 0 : WNOHANG); } while (waited < 0 && errno == EINTR);
  if (waited == handle->pid) {
    handle->exited = 1;
    handle->exit_status = jyt_command_wait_status_code(status);
    return 1;
  }
  if (waited < 0 && errno == ECHILD) { handle->exited = 1; handle->exit_status = -1; return 1; }
  return 0;
}

JytValue jyt_child_poll_builtin(JytValue child_value) {
  JytIoHandle *child = jyt_io_process_handle(child_value, "child.poll");
  if (!child) { jyt_value_release(child_value); return jyt_io_error("invalid_child", "poll expects child process handle"); }
  pthread_mutex_lock(&child->mutex);
  int exited = jyt_process_refresh(child, 0);
  long status = child->exit_status;
  pthread_mutex_unlock(&child->mutex);
  jyt_value_release(child_value);
  JytJsonObject *out = jyt_json_object_new();
  jyt_json_object_set_take(out, "exited", jyt_bool(exited));
  jyt_json_object_set_take(out, "running", jyt_bool(!exited));
  jyt_json_object_set_take(out, "exit", exited ? jyt_int(status) : jyt_nil());
  return jyt_result_ok_take(jyt_json_value_take(out));
}

JytValue jyt_child_wait_builtin(JytValue child_value, JytValue timeout_value) {
  JytIoHandle *child = jyt_io_process_handle(child_value, "child.wait");
  long timeout_ms = timeout_value.kind == JYT_INT ? timeout_value.as.int_value : -1;
  if (!child) { jyt_value_release(child_value); jyt_value_release(timeout_value); return jyt_io_error("invalid_child", "wait expects child process handle"); }
  unsigned long long start = jyt_now_ns();
  int exited = 0;
  while (!exited) {
    pthread_mutex_lock(&child->mutex);
    exited = jyt_process_refresh(child, timeout_ms < 0);
    long status = child->exit_status;
    pthread_mutex_unlock(&child->mutex);
    if (exited) {
      jyt_value_release(child_value); jyt_value_release(timeout_value);
      JytJsonObject *out = jyt_json_object_new();
      jyt_json_object_set_take(out, "exit", jyt_int(status));
      jyt_json_object_set_take(out, "ok", jyt_bool(status == 0));
      return jyt_result_ok_take(jyt_json_value_take(out));
    }
    if (timeout_ms == 0 || (timeout_ms > 0 && (jyt_now_ns() - start) / 1000000ULL >= (unsigned long long)timeout_ms)) {
      jyt_value_release(child_value); jyt_value_release(timeout_value);
      return jyt_io_error("process_timeout", "child wait timed out");
    }
    struct timespec pause = {0, 1000000L}; nanosleep(&pause, NULL);
  }
  return jyt_io_error("process_wait_failed", "child wait failed");
}

static JytValue jyt_child_signal(JytValue child_value, int signal_value, const char *operation) {
  JytIoHandle *child = jyt_io_process_handle(child_value, operation);
  int ok = child && !child->exited && kill(child->pid, signal_value) == 0;
  jyt_value_release(child_value);
  return ok ? jyt_result_ok_take(jyt_bool(1)) : jyt_io_error("process_signal_failed", "could not signal child process");
}

JytValue jyt_child_terminate_builtin(JytValue child) { return jyt_child_signal(child, SIGTERM, "child.terminate"); }
JytValue jyt_child_kill_builtin(JytValue child) { return jyt_child_signal(child, SIGKILL, "child.kill"); }
JytValue jyt_child_pid_builtin(JytValue child_value) {
  JytIoHandle *child = jyt_io_process_handle(child_value, "child.pid");
  long pid = child ? (long)child->pid : -1;
  jyt_value_release(child_value);
  return jyt_int(pid);
}

static int jyt_process_parse_signal(JytValue sig_value, int *signum_out) {
  if (sig_value.kind == JYT_INT) {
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
  if (sig_value.kind == JYT_STRING) {
    if (jyt_string_value_compare_cstr(&sig_value, "0") == 0) { *signum_out = 0; return 1; }
    if (jyt_string_value_compare_cstr(&sig_value, "TERM") == 0 || jyt_string_value_compare_cstr(&sig_value, "SIGTERM") == 0) { *signum_out = SIGTERM; return 1; }
    if (jyt_string_value_compare_cstr(&sig_value, "INT") == 0 || jyt_string_value_compare_cstr(&sig_value, "SIGINT") == 0) { *signum_out = SIGINT; return 1; }
#if defined(SIGKILL)
    if (jyt_string_value_compare_cstr(&sig_value, "KILL") == 0 || jyt_string_value_compare_cstr(&sig_value, "SIGKILL") == 0) { *signum_out = SIGKILL; return 1; }
#endif
#if defined(SIGHUP)
    if (jyt_string_value_compare_cstr(&sig_value, "HUP") == 0 || jyt_string_value_compare_cstr(&sig_value, "SIGHUP") == 0) { *signum_out = SIGHUP; return 1; }
#endif
#if defined(SIGUSR1)
    if (jyt_string_value_compare_cstr(&sig_value, "USR1") == 0 || jyt_string_value_compare_cstr(&sig_value, "SIGUSR1") == 0) { *signum_out = SIGUSR1; return 1; }
#endif
#if defined(SIGUSR2)
    if (jyt_string_value_compare_cstr(&sig_value, "USR2") == 0 || jyt_string_value_compare_cstr(&sig_value, "SIGUSR2") == 0) { *signum_out = SIGUSR2; return 1; }
#endif
#if defined(SIGCONT)
    if (jyt_string_value_compare_cstr(&sig_value, "CONT") == 0 || jyt_string_value_compare_cstr(&sig_value, "SIGCONT") == 0) { *signum_out = SIGCONT; return 1; }
#endif
    return 0;
  }
  return 0;
}

JytValue jyt_process_signal_builtin(JytValue target_value, JytValue sig_value) {
  JytFrameCleanup owned_frame;
  void *owned_slots[] = {&target_value, &sig_value};
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VV", 2);
  jyt_browser_capability_require("process execution");

  int signum = -1;
  if (!jyt_process_parse_signal(sig_value, &signum)) {
    jyt_owned_values_close(&owned_frame);
    return jyt_io_error("process_signal_invalid", "Process.signal expects 0 or a supported signal name/number");
  }
#if defined(_WIN32)
  (void)signum;
  jyt_owned_values_close(&owned_frame);
  return jyt_io_error("process_signal_unavailable", "Process.signal is unavailable on Windows");
#else
  pid_t pid = -1;
  int handle_exited = 0;
  if (target_value.kind == JYT_IO_HANDLE && target_value.as.io_handle_value &&
      target_value.as.io_handle_value->io_kind == JYT_IO_PROCESS) {
    JytIoHandle *child = target_value.as.io_handle_value;
    pthread_mutex_lock(&child->mutex);
    handle_exited = (signum == 0) ? jyt_process_refresh(child, 0) : child->exited;
    pid = child->pid;
    pthread_mutex_unlock(&child->mutex);
  } else if (target_value.kind == JYT_INT && target_value.as.int_value > 0 &&
             target_value.as.int_value <= (long)INT_MAX) {
    pid = (pid_t)target_value.as.int_value;
  } else {
    jyt_owned_values_close(&owned_frame);
    return jyt_io_error("process_signal_invalid", "Process.signal expects a positive pid or child process handle");
  }
  jyt_owned_values_close(&owned_frame);

  if (signum == 0) {
    if (handle_exited || pid <= 0) return jyt_result_ok_take(jyt_bool(0));
    errno = 0;
    if (kill(pid, 0) == 0 || errno == EPERM) return jyt_result_ok_take(jyt_bool(1));
    if (errno == ESRCH) return jyt_result_ok_take(jyt_bool(0));
    return jyt_io_error("process_signal_failed", strerror(errno));
  }
  if (handle_exited || pid <= 0) {
    return jyt_io_error("process_signal_failed", "child process has already exited");
  }
  errno = 0;
  if (kill(pid, signum) == 0) return jyt_result_ok_take(jyt_bool(1));
  return jyt_io_error("process_signal_failed", strerror(errno));
#endif
}

/* Fixed-point magnitudes for parse_fixed accumulate unsigned and are checked
 * against the signed 64-bit range of their sign, so the negative end keeps its one extra value. */
#define JYT_FIXED_MAGNITUDE_LIMIT ((unsigned long)LONG_MAX + 1UL)

JYT_RT_INTERNAL int jyt_fixed_digit_push(unsigned long *value, unsigned long digit) {
  if (*value > (JYT_FIXED_MAGNITUDE_LIMIT - digit) / 10) return 0;
  *value = *value * 10 + digit;
  return 1;
}

/* *out = sign * (whole * factor + fraction) when that fits in 64 bits; FRACTION is below FACTOR. */
JYT_RT_INTERNAL int jyt_fixed_compose(unsigned long whole, unsigned long factor, unsigned long fraction, int negative, long *out) {
  unsigned long limit = negative ? JYT_FIXED_MAGNITUDE_LIMIT : (unsigned long)LONG_MAX;
  if (whole > (limit - fraction) / factor) return 0;
  unsigned long magnitude = whole * factor + fraction;
  *out = !negative ? (long)magnitude : magnitude == JYT_FIXED_MAGNITUDE_LIMIT ? LONG_MIN : -(long)magnitude;
  return 1;
}

long jyt_cpu_count_builtin(void) {
#ifdef _SC_NPROCESSORS_ONLN
  long cpus = sysconf(_SC_NPROCESSORS_ONLN);
  if (cpus > 0) return cpus;
#endif
  return 1;
}

static long jyt_bytes_to_long(unsigned long long value) {
  return value > (unsigned long long)LONG_MAX ? LONG_MAX : (long)value;
}

#if defined(__linux__)
static int jyt_read_unsigned_file(const char *path, unsigned long long *value_out) {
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
static int jyt_linux_cgroup_v2_binding(char *binding_dir, size_t dir_len,
                                       unsigned long long *limit_out) {
  const char *self_file = jyt_test_hook_getenv("JYT_CGROUP_SELF_FILE");
  if (!self_file || !self_file[0]) self_file = "/proc/self/cgroup";
  const char *base = jyt_test_hook_getenv("JYT_CGROUP_BASE");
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
    if (jyt_read_unsigned_file(probe, &v) && v > 0 && v < (1ULL << 60)) {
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

static unsigned long long jyt_linux_cgroup_limit_bytes(void) {
  unsigned long long limit = 0;
  char dir[1024];
  if (jyt_linux_cgroup_v2_binding(dir, sizeof(dir), &limit)) return limit;
  /* Legacy v1 root (and any host where the v2 walk found no limit). */
  if (!jyt_read_unsigned_file("/sys/fs/cgroup/memory/memory.limit_in_bytes", &limit)) return 0;
  /* cgroup v1 often reports a huge sentinel instead of an explicit maximum. */
  return limit > 0 && limit < (1ULL << 60) ? limit : 0;
}

static unsigned long long jyt_linux_cgroup_current_bytes(void) {
  unsigned long long limit = 0;
  char dir[1024];
  if (jyt_linux_cgroup_v2_binding(dir, sizeof(dir), &limit)) {
    char probe[1100];
    unsigned long long current = 0;
    snprintf(probe, sizeof(probe), "%s/memory.current", dir);
    if (jyt_read_unsigned_file(probe, &current)) return current;
    return 0;
  }
  {
    unsigned long long current = 0;
    if (jyt_read_unsigned_file("/sys/fs/cgroup/memory/memory.usage_in_bytes", &current)) return current;
  }
  return 0;
}

static unsigned long long jyt_linux_cgroup_available_bytes(void) {
  unsigned long long limit = jyt_linux_cgroup_limit_bytes();
  if (limit == 0) return 0;
  unsigned long long current = jyt_linux_cgroup_current_bytes();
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
unsigned long long jyt_memory_governing_limit_bytes(int *dedicated_out) {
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
  limit = jyt_linux_cgroup_limit_bytes();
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

long jyt_memory_total_bytes_builtin(void) {
  unsigned long long total = 0;
#if defined(__APPLE__)
  uint64_t host_total = 0;
  size_t size = sizeof(host_total);
  if (sysctlbyname("hw.memsize", &host_total, &size, NULL, 0) == 0 && host_total > 0) total = host_total;
#elif defined(__linux__)
  struct sysinfo info;
  if (sysinfo(&info) == 0) total = (unsigned long long)info.totalram * (unsigned long long)info.mem_unit;
  unsigned long long cgroup_limit = jyt_linux_cgroup_limit_bytes();
  if (cgroup_limit > 0 && (total == 0 || cgroup_limit < total)) total = cgroup_limit;
#endif
#if defined(_SC_PHYS_PAGES) && defined(_SC_PAGESIZE)
  if (total == 0) {
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page_size > 0) total = (unsigned long long)pages * (unsigned long long)page_size;
  }
#endif
  return jyt_bytes_to_long(total);
}

long jyt_memory_available_bytes_builtin(void) {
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
  unsigned long long cgroup_available = jyt_linux_cgroup_available_bytes();
  if (cgroup_available > 0 && (available == 0 || cgroup_available < available)) available = cgroup_available;
#endif
  unsigned long long total = (unsigned long long)jyt_memory_total_bytes_builtin();
  if (total > 0 && available > total) available = total;
  return jyt_bytes_to_long(available);
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
long jyt_memory_rss_bytes_builtin(void) {
#if defined(__APPLE__)
  mach_task_basic_info_data_t info;
  mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
  if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) == KERN_SUCCESS) {
    return jyt_bytes_to_long((unsigned long long)info.resident_size);
  }
  return 0;
#elif defined(__linux__)
  FILE *fp = fopen("/proc/self/statm", "r");
  if (fp) {
    unsigned long long total_pages = 0, resident_pages = 0;
    if (fscanf(fp, "%llu %llu", &total_pages, &resident_pages) == 2) {
      fclose(fp);
      long page_size = sysconf(_SC_PAGESIZE);
      if (page_size > 0) return jyt_bytes_to_long(resident_pages * (unsigned long long)page_size);
    } else fclose(fp);
  }
#endif
  struct rusage usage;
  if (getrusage(RUSAGE_SELF, &usage) == 0) {
    return jyt_bytes_to_long((unsigned long long)usage.ru_maxrss * 1024ULL);
  }
  return 0;
}

/* Darwin phys_footprint (resident under-reports 8.5x: 715 vs 6,093 MB); Linux cgroup memory.current when limited else VmRSS+VmSwap; 0 = cannot measure, never RSS. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
long jyt_memory_kill_pressure_bytes_builtin(void) {
#if defined(__APPLE__)
  task_vm_info_data_t info;
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&info, &count) == KERN_SUCCESS &&
      count >= TASK_VM_INFO_REV1_COUNT) {
    /* phys_footprint exists only from task_vm_info revision 1: a short reply is uninitialised stack, so cannot-measure, never a number. */
    return jyt_bytes_to_long((unsigned long long)info.phys_footprint);
  }
  return 0;
#elif defined(__linux__)
  /* (a) cgroup charge, only when a real limit exists, read at the BINDING ancestor so both sides come from one ledger. */
  if (jyt_linux_cgroup_limit_bytes() > 0) {
    unsigned long long current = jyt_linux_cgroup_current_bytes();
    if (current > 0) return jyt_bytes_to_long(current);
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
      if (have_rss) return jyt_bytes_to_long((rss_kb + swap_kb) * 1024ULL);
    }
  }
  return 0;
#else
  /* No implementation and, by contract, no silent resident fallback; jyt_web_monitor_main makes the 0 loud. */
  return 0;
#endif
}

JytValue jyt_path_exists_builtin(JytValue path_value) {
  /* Owned C entry arguments stay visible to ordinary recovery until moved or retired. */
  void *owned_slots[] = {&path_value};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "V", 1);
  if (!jyt_cstr_value_require(path_value, "path_exists path_value")) {
    jyt_value_release(path_value); path_value = jyt_nil();
    { JytValue returned = jyt_nil(); jyt_frame_cleanup_pop(&owned_frame); return returned; }
  }

  jyt_browser_capability_require("filesystem access");
  int exists = 0;
  if (path_value.kind == JYT_STRING) {
    struct stat st;
    JytCstrLease lease;
    const char *path = jyt_cstr_lease_take(&lease, &path_value, "path_exists path");
    if (path) {
      exists = stat(path, &st) == 0;
      jyt_cstr_lease_close(&lease);
    }
  } else {
    jyt_runtime_error("exists expects a path string");
  }
  jyt_value_release(path_value); path_value = jyt_nil();
  { JytValue returned = jyt_bool(exists); jyt_frame_cleanup_pop(&owned_frame); return returned; }
}

/* Only named external metadata fields cross this checked adapter. Unrelated
 * document fields and full binary String payloads retain their counted domain. */
JYT_RT_INTERNAL int jyt_cstr_fields_require(JytValue object,const char *const *fields,size_t count,const char *context) {
  if(object.kind!=JYT_JSON||!object.as.json_value)return 1;
  for(size_t i=0;i<count;i++) {
    JytValue *value=jyt_json_find_value(object.as.json_value,fields[i]);
    if(value&&!jyt_cstr_value_require(*value,context))return 0;
  }
  return 1;
}

JYT_RT_INTERNAL char *jyt_object_field_cstr_dup(JytValue object, const char *key) {
  JytValue field = jyt_json_get_key_borrowed(&object, key);
  char *out = NULL;
  if (field.kind == JYT_STRING) out = jyt_value_to_owned_cstr(field);
  jyt_value_release(field);
  return out;
}

JYT_RT_INTERNAL long jyt_object_field_int(JytValue object, const char *key, long fallback) {
  JytValue field = jyt_json_get_key_borrowed(&object, key);
  long out = fallback;
  if (field.kind == JYT_INT) out = field.as.int_value;
  jyt_value_release(field);
  return out;
}

JYT_RT_INTERNAL int jyt_mkdir_p_cstr(const char *path) {
  if (!path || !*path) return 0;
  char *tmp = jyt_strdup(path);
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

/* JytSha256Ctx is defined in jyt_rt_internal.h. */

JytValue *jyt_llvm_command_value(const char *command) {
  return jyt_llvm_box_value(jyt_command_builtin(jyt_sds_value(command)));
}

JytValue *jyt_llvm_command_argv_value(JytValue *argv) {
  return jyt_llvm_box_value(jyt_command_argv_builtin(argv ? jyt_value_clone(*argv) : jyt_json_empty_array()));
}

JytValue *jyt_llvm_command_argv_timeout_value(JytValue *argv, long timeout_ms) {
  return jyt_llvm_box_value(jyt_command_argv_timeout_builtin(argv ? jyt_value_clone(*argv) : jyt_json_empty_array(), jyt_int(timeout_ms)));
}

char *jyt_llvm_env_executable_path_string(void) {
  JytValue value = jyt_env_executable_path_builtin();
  return jyt_sds_take_string(value);
}

char *jyt_llvm_env_cwd_string(void) {
  JytValue value = jyt_env_cwd_builtin();
  return jyt_sds_take_string(value);
}

/* Declared rows env_os / env_arch (stdlib/JytMirIntrinsics.hey): the same str shim shape as env_cwd, so Env.os()
 * and Env.arch() lower by their row instead of the retired stdlib sidecar (2026-09-09). */
char *jyt_llvm_env_os_string(void) {
  JytValue value = jyt_env_os_builtin();
  return jyt_sds_take_string(value);
}

char *jyt_llvm_env_arch_string(void) {
  JytValue value = jyt_env_arch_builtin();
  return jyt_sds_take_string(value);
}

/* The same checks and answer as jyt_env_get_builtin, without making the name a String value and the answer a
 * String value first: the name is read through a borrowed view, and the variable's text is copied once,
 * straight into the SDS String returned. */
char *jyt_llvm_env_get_string(const char *name) {
  JytValue view = jyt_string_borrowed_sds(name);
  if (!jyt_cstr_value_require(view, "environment name")) return jyt_short_string_text[0];
  jyt_browser_capability_require("environment inspection");
  const char *value = getenv(name ? name : "");
  return value ? jyt_sds_new(value, strlen(value)) : jyt_short_string_text[0];
}

long jyt_llvm_path_exists_i64(const char *path) {
  if (!path) return 0;

  JytValue result = jyt_path_exists_builtin(jyt_sds_value(path));
  long out = jyt_truthy(result) ? 1 : 0;
  jyt_value_release(result);
  return out;
}

/* Resolved filesystem predicates borrow the tagged input. The language builtin
 * alone validates it and decides stat/symlink behavior; no string coercion here. */
long jyt_llvm_value_is_file_i64(JytValue *path) {
  JytValue result = jyt_path_is_file_builtin(path ? jyt_value_clone(*path) : jyt_nil());
  long out = jyt_truthy(result) ? 1 : 0;
  jyt_value_release(result);
  return out;
}

long jyt_llvm_value_is_dir_i64(JytValue *path) {
  JytValue result = jyt_path_is_dir_builtin(path ? jyt_value_clone(*path) : jyt_nil());
  long out = jyt_truthy(result) ? 1 : 0;
  jyt_value_release(result);
  return out;
}

/* These ABI entries borrow the caller's boxes. Consuming builtins receive
 * owned clones, so all tag checks and error order remain in their owner. */
JytValue *jyt_llvm_split_boxed_value(JytValue *text, JytValue *separator) {
  JytValue tv = text ? *text : jyt_nil();
  JytValue sv = separator ? *separator : jyt_nil();
  if (tv.kind == JYT_STRING && sv.kind == JYT_STRING) {
    JytStr ts = jyt_value_to_heystr_borrowed(&tv);
    JytStr ss = jyt_value_to_heystr_borrowed(&sv);
    return jyt_llvm_split_str_value(&ts, &ss);
  }
  return jyt_llvm_box_value(jyt_split_builtin(text ? jyt_value_clone(*text) : jyt_nil(),
                                            separator ? jyt_value_clone(*separator) : jyt_nil()));
}

JytValue *jyt_llvm_split_value_str_value(JytValue *text, const JytStr *separator) {
  JytValue tv = text ? *text : jyt_nil();
  if (tv.kind == JYT_STRING && separator) {
    JytStr ts = jyt_value_to_heystr_borrowed(&tv);
    return jyt_llvm_split_str_value(&ts, separator);
  }
  JytValue sep_val = separator ? jyt_string_from_str_owned(jyt_str_to_owned(separator)) : jyt_nil();
  return jyt_llvm_box_value(jyt_split_builtin(text ? jyt_value_clone(*text) : jyt_nil(), sep_val));
}

JytValue *jyt_llvm_allocations_value(void) {
  return jyt_llvm_box_value(jyt_allocations_value());
}

JytValue *jyt_llvm_command_env_argv_value(JytValue *env, JytValue *argv) {
  JytValue env_value = env ? jyt_value_clone(*env) : jyt_json_empty_object();
  JytValue argv_value = argv ? jyt_value_clone(*argv) : jyt_json_empty_array();
  return jyt_llvm_box_value(jyt_command_env_argv_builtin(env_value, argv_value));
}

JytValue *jyt_llvm_process_exec_env_argv_value(JytValue *env, JytValue *argv) {
  JytValue env_value = env ? jyt_value_clone(*env) : jyt_json_empty_object();
  JytValue argv_value = argv ? jyt_value_clone(*argv) : jyt_json_empty_array();
  return jyt_llvm_box_value(jyt_process_exec_env_argv_builtin(env_value, argv_value));
}

JytValue *jyt_llvm_process_signal_value(JytValue *target, JytValue *sig) {
  return jyt_llvm_box_value(jyt_process_signal_builtin(target ? jyt_value_clone(*target) : jyt_nil(),
                                                       sig ? jyt_value_clone(*sig) : jyt_nil()));
}

/* Async-signal-safe SIGTERM flag hook for graceful Distributed.drain(15_000).
 * The signal handler touches ONLY a lock-free atomic flag (no locks, no heap, no I/O). */
static _Atomic int jyt_process_sigterm_flag = 0;
static pthread_mutex_t jyt_process_sigterm_mutex = PTHREAD_MUTEX_INITIALIZER;
static int jyt_process_sigterm_installed = 0;
#if !defined(_WIN32)
static struct sigaction jyt_process_sigterm_prev;
#endif

static void jyt_process_sigterm_handler(int sig) {
  (void)sig;
  atomic_store_explicit(&jyt_process_sigterm_flag, 1, memory_order_release);
}

long jyt_llvm_process_install_sigterm_handler_i64(void) {
  pthread_mutex_lock(&jyt_process_sigterm_mutex);
  if (jyt_process_sigterm_installed) {
    pthread_mutex_unlock(&jyt_process_sigterm_mutex);
    return 1L;
  }
#if defined(_WIN32)
  void (*prev)(int) = signal(SIGTERM, jyt_process_sigterm_handler);
  int ok = (prev != SIG_ERR);
#else
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = jyt_process_sigterm_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESTART;
  int ok = (sigaction(SIGTERM, &sa, &jyt_process_sigterm_prev) == 0);
#endif
  if (ok) jyt_process_sigterm_installed = 1;
  pthread_mutex_unlock(&jyt_process_sigterm_mutex);
  return ok ? 1L : 0L;
}

long jyt_llvm_process_sigterm_requested_i64(void) {
  return atomic_load_explicit(&jyt_process_sigterm_flag, memory_order_acquire) ? 1L : 0L;
}

long jyt_llvm_process_clear_sigterm_i64(void) {
  atomic_store_explicit(&jyt_process_sigterm_flag, 0, memory_order_release);
  return 1L;
}

long jyt_llvm_process_restore_sigterm_handler_i64(void) {
  pthread_mutex_lock(&jyt_process_sigterm_mutex);
  if (!jyt_process_sigterm_installed) {
    pthread_mutex_unlock(&jyt_process_sigterm_mutex);
    return 1L;
  }
#if defined(_WIN32)
  (void)signal(SIGTERM, SIG_DFL);
#else
  (void)sigaction(SIGTERM, &jyt_process_sigterm_prev, NULL);
#endif
  jyt_process_sigterm_installed = 0;
  pthread_mutex_unlock(&jyt_process_sigterm_mutex);
  return 1L;
}



long jyt_llvm_now_ns_i64(void) {
  return (long)jyt_now_ns();
}

long jyt_llvm_unix_ms_i64(void) {
  return jyt_unix_ms_now();
}


JytValue *jyt_llvm_process_tree_value(void) {
  return jyt_llvm_box_value(jyt_process_tree_value());
}

JytValue *jyt_llvm_env_fetch_value(JytValue *name) { return jyt_llvm_box_value(jyt_env_fetch_builtin(JYT_F_CLONE(name))); }
JytStr jyt_llvm_env_fetch_str(const JytStr *name) {
  if (!name) {
    JytValue fail_res = jyt_env_fetch_builtin(jyt_nil());
    if (fail_res.kind == JYT_STRING) {
      JytStr out = jyt_value_to_heystr_owned(&fail_res);
      jyt_value_release(fail_res);
      return out;
    }
    jyt_value_release(fail_res);
    return jyt_str_from_bytes("", 0);
  }
  JytValue res = jyt_env_fetch_builtin(jyt_string_from_str_owned(jyt_str_to_owned(name)));
  if (res.kind == JYT_STRING) {
    JytStr out = jyt_value_to_heystr_owned(&res);
    jyt_value_release(res);
    return out;
  }
  jyt_value_release(res);
  return jyt_str_from_bytes("", 0);
}
JytStr jyt_llvm_env_fetch_boxed_str(JytValue *name) {
  JytValue res = jyt_env_fetch_builtin(JYT_F_CLONE(name));
  if (res.kind == JYT_STRING) {
    JytStr out = jyt_value_to_heystr_owned(&res);
    jyt_value_release(res);
    return out;
  }
  jyt_value_release(res);
  return jyt_str_from_bytes("", 0);
}
JytValue *jyt_llvm_process_exit_value(JytValue *status) { return jyt_llvm_box_value(jyt_process_exit_builtin(JYT_F_CLONE(status))); }
JytValue *jyt_llvm_env_has_value(JytValue *name) { return jyt_llvm_box_value(jyt_env_has_builtin(JYT_F_CLONE(name))); }
long jyt_llvm_env_has_str_i64(const JytStr *name) {
  if (!name) return 0L;
  JytValue res = jyt_env_has_builtin(jyt_string_from_str_owned(jyt_str_to_owned(name)));
  return res.as.bool_value ? 1L : 0L;
}
long jyt_llvm_env_has_boxed_i64(JytValue *name) {
  JytValue res = jyt_env_has_builtin(JYT_F_CLONE(name));
  return res.as.bool_value ? 1L : 0L;
}
