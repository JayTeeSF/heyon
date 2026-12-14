// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"

/* INV-1: the anchor symbol's NAME encodes the abi id, so a mismatch fails at LINK time, deliberately not as a startup check inside a shipped binary. */
JYT_ABI_ID_DEFINE_ANCHOR(JYT_ABI_ID_SYMBOL)
JYT_ABI_ID_KEEP const char jyt_stdlib_archive_abi_id[] = JYT_STDLIB_ARCHIVE_ABI_ID;

/* STACK OVERFLOW & CRASH BACKTRACE. Unbounded recursion faults in the guard below a thread's stack and exits 70
 * with a named message instead of an anonymous SIGSEGV. Running on an alternate signal stack, non-overflow fatal
 * signals restore SIG_DFL and emit an async-signal-safe symbol backtrace before re-faulting. Off under sanitizers. */
#if defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(memory_sanitizer)
#define JYT_STACK_OVERFLOW_OFF 1
#endif
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define JYT_STACK_OVERFLOW_OFF 1
#endif
#if !defined(JYT_RUNTIME_NO_SIGALTSTACK) && !defined(JYT_STACK_OVERFLOW_OFF) && !defined(_WIN32)
#define JYT_STACK_GUARD_REACH ((uintptr_t)1 << 20)
#define JYT_STACK_GUARD_ABOVE ((uintptr_t)64 << 10)
static uintptr_t jyt_stack_main_low;
static volatile sig_atomic_t jyt_overflow_aborting = 0;
static struct sigaction jyt_stack_previous_segv, jyt_stack_previous_bus, jyt_stack_previous_ill, jyt_stack_previous_fpe;
static void jyt_crash_backtrace_emit(int is_overflow);

/* The interrupted stack pointer, or 0 where this platform's signal context is not known here. */
static uintptr_t jyt_stack_fault_sp(void *context) {
  if (!context) return 0;
#if defined(__APPLE__) && defined(__aarch64__)
  return (uintptr_t)((ucontext_t *)context)->uc_mcontext->__ss.__sp;
#elif defined(__APPLE__) && defined(__x86_64__)
  return (uintptr_t)((ucontext_t *)context)->uc_mcontext->__ss.__rsp;
#elif defined(__linux__) && defined(__aarch64__)
  return (uintptr_t)((ucontext_t *)context)->uc_mcontext.sp;
#elif defined(__linux__) && defined(__x86_64__)
  return (uintptr_t)((ucontext_t *)context)->uc_mcontext.gregs[15]; /* REG_RSP */
#else
  return 0;
#endif
}

static int jyt_stack_address_in_guard(uintptr_t address, uintptr_t low) {
  return low && address < low + JYT_STACK_GUARD_ABOVE && address + JYT_STACK_GUARD_REACH >= low;
}

static void jyt_stack_fault_handler(int sig, siginfo_t *info, void *context) {
  if (jyt_overflow_aborting) _exit(70);
  uintptr_t address = info ? (uintptr_t)info->si_addr : 0;
  if ((sig == SIGSEGV || sig == SIGBUS) && address &&
      (jyt_stack_address_in_guard(address, jyt_stack_fault_sp(context)) || jyt_stack_address_in_guard(address, jyt_stack_main_low))) {
    static const char message[] = "hey: stack overflow (recursion too deep): the stack is exhausted\n";
    ssize_t ignored = write(STDERR_FILENO, message, sizeof(message) - 1);
    (void)ignored;
    jyt_overflow_aborting = 1;
    jyt_crash_backtrace_emit(1);
    _exit(70);
  }
  const struct sigaction *prev = sig == SIGBUS ? &jyt_stack_previous_bus : sig == SIGILL ? &jyt_stack_previous_ill : sig == SIGFPE ? &jyt_stack_previous_fpe : &jyt_stack_previous_segv;
  (void)sigaction(sig, prev, NULL);
  if ((prev->sa_flags & SA_SIGINFO) == 0 && prev->sa_handler == SIG_DFL) jyt_crash_backtrace_emit(0);
}

static char *jyt_stack_altstack_buf = NULL;
static void jyt_stack_overflow_install(void) {
  static int installed = 0;
  if (installed) return;
  installed = 1;
#if defined(__APPLE__)
  pthread_t self = pthread_self();
  jyt_stack_main_low = (uintptr_t)pthread_get_stackaddr_np(self) - (uintptr_t)pthread_get_stacksize_np(self);
#else
  struct rlimit limit;
  if (getrlimit(RLIMIT_STACK, &limit) == 0 && limit.rlim_cur != RLIM_INFINITY)
    jyt_stack_main_low = (uintptr_t)__builtin_frame_address(0) - (uintptr_t)limit.rlim_cur;
#endif
  char *altstack = (char *)malloc(64 * 1024);
  if (!altstack) return;
  stack_t ss;
  memset(&ss, 0, sizeof(ss));
  ss.ss_sp = altstack;
  ss.ss_size = 64 * 1024;
  if (sigaltstack(&ss, NULL) != 0) { free(altstack); return; }
  jyt_stack_altstack_buf = altstack;
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = jyt_stack_fault_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
  (void)sigaction(SIGSEGV, &sa, &jyt_stack_previous_segv);
  (void)sigaction(SIGBUS, &sa, &jyt_stack_previous_bus);
  (void)sigaction(SIGILL, &sa, &jyt_stack_previous_ill);
  (void)sigaction(SIGFPE, &sa, &jyt_stack_previous_fpe);
}
static void jyt_stack_overflow_uninstall(void) {
  if (!jyt_stack_altstack_buf) return;
  stack_t ss;
  memset(&ss, 0, sizeof(ss));
  ss.ss_flags = SS_DISABLE;
  (void)sigaltstack(&ss, NULL);
  free(jyt_stack_altstack_buf);
  jyt_stack_altstack_buf = NULL;
}
#else
static void jyt_stack_overflow_install(void) {}
static void jyt_stack_overflow_uninstall(void) {}
#endif

static pthread_once_t jyt_compiler_transport_once = PTHREAD_ONCE_INIT;
static void jyt_clear_inherited_compiler_transport(void) {
  unsetenv("JYT_INTERNAL_COMPILER_EXECUTION_INPUTS");
  unsetenv("JYT_INTERNAL_COMPILER_EXECUTION_INPUTS_SHA256");
  unsetenv("JYT_INTERNAL_COMPILER_EXECUTION_INPUTS_COUNT");
}
JYT_RT_INTERNAL const pthread_attr_t *jyt_default_worker_thread_attr(int is_actor);
void jyt_runtime_init(void) {
  /* Only the actual bootstrap execution owner may publish source observations.
   * A native child must not inherit its parent's source-loaded identity. */
  pthread_once(&jyt_compiler_transport_once, jyt_clear_inherited_compiler_transport);
  jyt_stack_overflow_install();
  jyt_safepoint_thread_start();
  /* Write-once before any worker thread exists: see BOX REUSE. */
  if (!jyt_box_pool_ready) {
    int jyt_box_pool_disabled = 0;
    const char *inserted = getenv("DYLD_INSERT_LIBRARIES");
    if (inserted && strstr(inserted, "libgmalloc")) jyt_box_pool_disabled = 1;
    static const char *const debug_env[] = {"MALLOC_STRICT_SIZE", "MallocScribble", "MallocPreScribble", "MallocGuardEdges"};
    for (size_t i = 0; i < sizeof(debug_env) / sizeof(debug_env[0]); i++) {
      const char *value = getenv(debug_env[i]);
      if (value && value[0] != 0 && strcmp(value, "0") != 0) jyt_box_pool_disabled = 1;
    }
#ifdef JYT_RUNTIME_TEST_HOOKS
    /* A falsification mode (JYT_VIOLATE_*, the gates' build only) commits a lifetime fault on purpose so a
     * detector can be watched firing; a reused cell must not be what absorbs it. */
    for (char **entry = environ; entry && *entry; entry++) {
      if (strncmp(*entry, "JYT_VIOLATE_", 12) != 0) continue;
      const char *value = strchr(*entry, '=');
      if (value && value[1] != 0 && strcmp(value + 1, "0") != 0) jyt_box_pool_disabled = 1;
    }
#endif
    if (!jyt_box_pool_disabled && pthread_key_create(&jyt_box_pool_key, jyt_box_pool_thread_end) == 0) {
      jyt_box_pool_main_thread = pthread_self();
      jyt_box_pool_main.self_id = (uintptr_t)jyt_box_pool_main_thread;
#if JYT_BOX_MAIN_SHORTCUT
      if (pthread_main_np() == 1) {
        jyt_box_main_stack.stack_bytes = (uintptr_t)pthread_get_stacksize_np(jyt_box_pool_main_thread);
        jyt_box_main_stack.low = (uintptr_t)pthread_get_stackaddr_np(jyt_box_pool_main_thread) - jyt_box_main_stack.stack_bytes;
      }
#endif
      jyt_box_pool_ready = 1;
    }
  }
  const char *stats_env = jyt_test_hook_getenv("JYT_STATS");
  jyt_stats_enabled = (stats_env && stats_env[0] != '\0') ? 1 : 0;
#ifdef JYT_RUNTIME_TEST_HOOKS
  /* Write-once before any worker thread exists; the allocation-path counters are opt-in via JYT_ALLOC_STATS=1 */
  { const char *alloc_env = jyt_test_hook_getenv("JYT_ALLOC_STATS");
    jyt_alloc_stats_enabled = (alloc_env && alloc_env[0] != '\0' && alloc_env[0] != '0') ? 1 : 0; }
  /* Write-once before any worker thread exists; JYT_RC_ASSERT is off unless set to something other than "" or "0" */
  {
    const char *rc_env = jyt_test_hook_getenv("JYT_RC_ASSERT");
    jyt_rc_assert_enabled = (rc_env && rc_env[0] != '\0' && rc_env[0] != '0') ? 1 : 0;
  }
#endif
  {
    /* REGIONS: JYT_REGION_STATS=1 prints how many regions opened and how many outlived their scope. */
    const char *region_stats = jyt_test_hook_getenv("JYT_REGION_STATS");
    static int region_stats_registered = 0;
    int want_region_stats = (region_stats && region_stats[0] == '1') ? 1 : 0;
    jyt_region_stats_enable(want_region_stats);
    if (want_region_stats && !region_stats_registered) { region_stats_registered = 1; atexit(jyt_region_stats_report); }
  }
#ifdef JYT_RUNTIME_TEST_HOOKS
  /* Write-once before any worker thread exists: the gates' build only. */
  {
    const char *force_env = getenv("JYT_RC_COW_FORCE_SHARED");
    jyt_rc_cow_force_shared = (force_env && force_env[0] != '\0' && force_env[0] != '0') ? 1 : 0;
    const char *unsafe_env = getenv("JYT_VIOLATE_COW_UNIQUENESS");
    jyt_violate_cow_uniqueness_enabled = (unsafe_env && unsafe_env[0] != '\0' && unsafe_env[0] != '0') ? 1 : 0;
    if (jyt_violate_cow_uniqueness_enabled)
      fprintf(stderr, "hey: JYT_VIOLATE_COW_UNIQUENESS is ON -- the copy-on-write uniqueness "
                      "test is DISABLED and every mutation writes through. This is the "
                      "falsification mode; results are not product behaviour.\n");
  }
#endif
  /* Write-once before any worker thread exists -- never a per-touch getenv, never atomic, never lazy: this is read on every clone */
  {
    const char *force_copy_env = jyt_test_hook_getenv("JYT_RC_STRING_FORCE_COPY");
    jyt_rc_string_force_copy = (force_copy_env && force_copy_env[0] != '\0' && force_copy_env[0] != '0') ? 1 : 0;
    const char *violate_env = jyt_test_hook_getenv("JYT_VIOLATE_STRING_BACKING");
    jyt_violate_string_backing_enabled = (violate_env && violate_env[0] != '\0' && violate_env[0] != '0') ? 1 : 0;
    if (jyt_violate_string_backing_enabled)
      fprintf(stderr, "hey: JYT_VIOLATE_STRING_BACKING is ON -- a shared string backing is freed "
                      "on EVERY release instead of at zero. This is the string stage's "
                      "falsification mode; results are not product behaviour.\n");
    const char *violate_release_env = jyt_test_hook_getenv("JYT_VIOLATE_STRING_RELEASE");
    jyt_violate_string_release_enabled = (violate_release_env && violate_release_env[0] != '\0' && violate_release_env[0] != '0') ? 1 : 0;
    const char *violate_box_isolation_env = jyt_test_hook_getenv("JYT_VIOLATE_BOX_ISOLATION");
    jyt_violate_box_isolation_enabled = (violate_box_isolation_env && violate_box_isolation_env[0] != '\0' && violate_box_isolation_env[0] != '0') ? 1 : 0;
    if (jyt_violate_box_isolation_enabled && !jyt_box_isolation_violation_box) {
      /* Allocated single-threaded so only box_refs races; a racing pointer store would be the report TSAN gave instead. */
      JytValue *box = (JytValue *)jyt_xmalloc(sizeof(JytValue));
      box->box_refs = 0;
      jyt_box_store(box, jyt_nil());
      jyt_box_isolation_violation_box = box;
      fprintf(stderr, "hey: JYT_VIOLATE_BOX_ISOLATION is ON -- one raw box pointer crosses the actor "
                      "mailbox handoff and box_refs is bumped non-atomically on both sides. This is "
                      "R5's falsification mode; results are not product behaviour.\n");
    }
    if (jyt_violate_string_release_enabled)
      fprintf(stderr, "hey: JYT_VIOLATE_STRING_RELEASE is ON -- an owned cstr is never freed, "
                      "restoring the per-iteration leak. This is the owned-string stage's "
                      "falsification mode; results are not product behaviour.\n");
  }
#ifdef JYT_RUNTIME_TEST_HOOKS
  /* Write-once before any worker thread exists; JYT_VIOLATE_VALUE_SEMANTICS is off unless set to something other than "" or "0" */
  {
    const char *violate_env = jyt_test_hook_getenv("JYT_VIOLATE_VALUE_SEMANTICS");
    jyt_violate_value_semantics_enabled = (violate_env && violate_env[0] != '\0' && violate_env[0] != '0') ? 1 : 0;
    if (jyt_violate_value_semantics_enabled) {
      fprintf(stderr, "hey: JYT_VIOLATE_VALUE_SEMANTICS is ON -- value semantics are being "
                      "DELIBERATELY VIOLATED at %d ownership-boundary sites. This is the "
                      "value-semantics guard's falsification mode; results are not product "
                      "behaviour.\n", JYT_VALUE_SEMANTICS_VIOLATION_SITES);
    }
  }
  jyt_array_fast_bypass = (jyt_alloc_stats_enabled || jyt_rc_assert_enabled ||
                           jyt_rc_cow_force_shared || jyt_violate_cow_uniqueness_enabled ||
                           jyt_violate_value_semantics_enabled) ? 1u : 0u;
#else
  jyt_array_fast_bypass = 0u;
#endif
  jyt_allocations_reset();
  atomic_store_explicit(&jyt_error_count_value, 0, memory_order_relaxed);
}

void jyt_runtime_set_argv(int argc, char **argv) {
  pthread_mutex_lock(&jyt_argv_mutex);
  if (jyt_argv_snapshot) {
    for (int i = 0; i < jyt_argc_snapshot; i++) free(jyt_argv_snapshot[i]);
    free(jyt_argv_snapshot);
  }
  jyt_argc_snapshot = argc > 0 ? argc : 0;
  jyt_argv_snapshot = jyt_argc_snapshot ? (char **)jyt_xmalloc(sizeof(char *) * (size_t)jyt_argc_snapshot) : NULL;
  for (int i = 0; i < jyt_argc_snapshot; i++) jyt_argv_snapshot[i] = jyt_strdup(argv && argv[i] ? argv[i] : "");
  pthread_mutex_unlock(&jyt_argv_mutex);
}

void jyt_runtime_clear_error(void) {
  jyt_runtime_error_buffer_clear();
  atomic_store_explicit(&jyt_error_count_value, 0, memory_order_relaxed);
  jyt_thread_errors.count = 0;
}

int jyt_runtime_error_count(void) {
  return atomic_load_explicit(&jyt_error_count_value, memory_order_relaxed);
}

void jyt_runtime_error_silence_push(void) {
  jyt_runtime_error_silence_depth++;
}

void jyt_runtime_error_silence_pop(void) {
  if (jyt_runtime_error_silence_depth > 0) jyt_runtime_error_silence_depth--;
}

/* Takes the assembly before any recovery longjmp. No caller-owned buffer or
 * post-error cleanup is needed to keep the full diagnostic alive. */
static void jyt_runtime_recovery_jump(JytThreadErrors *errors);
JYT_RT_INTERNAL void jyt_runtime_error_take_range(JytFailureKind kind, char *message, size_t length) {
  jyt_thread_error_kind = kind;
  pthread_once(&jyt_error_key_once, jyt_error_key_initialize);
  if (pthread_setspecific(jyt_error_key, message) != 0) {
    free(message); fputs("hey: could not retain thread error owner\n", stderr); abort();
  }
  free(jyt_thread_error_full);
  jyt_thread_error_full = message;
  jyt_thread_error_length = length;
  size_t preview_length = length < sizeof(jyt_thread_error_message) - 1 ? length : sizeof(jyt_thread_error_message) - 1;
  if (preview_length) memcpy(jyt_thread_error_message, message, preview_length);
  jyt_thread_error_message[preview_length] = '\0';
  if (jyt_runtime_error_silence_depth == 0) {
    jyt_stdout_flush_before_diagnostic();
    fputs("hey error: ", stderr); fwrite(message, 1, length, stderr); fputc('\n', stderr);
  }
  JytThreadErrors *errors = &jyt_thread_errors;
  errors->count++;
  if (errors->probe_depth > 0) return;
  if (errors->recovery && errors->count_errors_unit != errors->recovery) jyt_runtime_recovery_jump(errors);
  atomic_fetch_add_explicit(&jyt_error_count_value, 1, memory_order_relaxed);
  if (!atomic_load_explicit(&jyt_count_errors, memory_order_relaxed)) exit(70);
}

void jyt_runtime_error_range(const char *message, size_t length) {
  if (!message) { message = "runtime error"; length = sizeof("runtime error") - 1; }
  if (length == SIZE_MAX) { fputs("hey: diagnostic length overflow\n", stderr); abort(); }
  char *owned = (char *)jyt_xmalloc(length + 1);
  if (length) memcpy(owned, message, length);
  owned[length] = '\0';
  jyt_runtime_error_take_range(JYT_FAILURE_NATIVE, owned, length);
}

void jyt_runtime_error(const char *message) {
  jyt_runtime_error_range(message, message ? strlen(message) : 0);
}

static const char *const jyt_failure_kind_names[] = {
  "native", "arithmetic", "index", "key", "conversion", "stack_overflow", "budget", "user"
};

const char *jyt_failure_kind_name(JytFailureKind kind) {
  return (unsigned)kind < sizeof(jyt_failure_kind_names) / sizeof(jyt_failure_kind_names[0]) ? jyt_failure_kind_names[kind] : "native";
}

/* A failure of a named kind. The diagnostic reads "<kind>: <message>" except for the native and user kinds,
 * whose message is shown as written. */
void jyt_runtime_fail_range(JytFailureKind kind, const char *message, size_t message_length) {
  if (!message) message_length = 0;
  if (kind == JYT_FAILURE_NATIVE || kind == JYT_FAILURE_USER) {
    if (message_length == SIZE_MAX) { fputs("hey: diagnostic length overflow\n", stderr); abort(); }
    char *owned = (char *)jyt_xmalloc(message_length + 1);
    if (message_length) memcpy(owned, message, message_length);
    owned[message_length] = '\0';
    jyt_runtime_error_take_range(kind, owned, message_length);
    return;
  }
  const char *name = jyt_failure_kind_name(kind);
  size_t name_length = strlen(name);
  if (message_length > SIZE_MAX - name_length - 3) { fputs("hey: diagnostic length overflow\n", stderr); abort(); }
  char *owned = (char *)jyt_xmalloc(name_length + 2 + message_length + 1);
  memcpy(owned, name, name_length);
  memcpy(owned + name_length, ": ", 2);
  if (message_length) memcpy(owned + name_length + 2, message, message_length);
  owned[name_length + 2 + message_length] = '\0';
  jyt_runtime_error_take_range(kind, owned, name_length + 2 + message_length);
}

void jyt_runtime_fail(JytFailureKind kind, const char *message) {
  jyt_runtime_fail_range(kind, message, message ? strlen(message) : 0);
}

JytFailureKind jyt_runtime_last_failure_kind(void) {
  return jyt_thread_error_kind;
}

const char *jyt_runtime_last_error_message(void) {
  return jyt_thread_error_message;
}

/* The reason a failed unit carries to links, monitors and supervisors: "<kind>: <message>" for every kind. The
 * six specific kinds are already named in their message; native and user are named here. Caller frees. */

JYT_RT_INTERNAL char *jyt_runtime_failure_reason(void) {
  const char *message = jyt_thread_error_full ? jyt_thread_error_full : "runtime error";
  size_t length = jyt_thread_error_full ? jyt_thread_error_length : strlen(message);
  JytFailureKind kind = jyt_thread_error_kind;
  const char *prefix = kind == JYT_FAILURE_NATIVE ? "native: " : kind == JYT_FAILURE_USER ? "user: " : "";
  size_t prefix_length = strlen(prefix);
  char *reason = (char *)jyt_xmalloc(prefix_length + length + 1);
  memcpy(reason, prefix, prefix_length);
  memcpy(reason + prefix_length, message, length);
  reason[prefix_length + length] = '\0';
  return reason;
}

/* noinline: cross-worker fiber migration can change OS threads across `sleep`,
 * so ThinLTO must not hoist `&jyt_hot_tls` from push to pop in the caller. */
/* Must stay noinline so LLVM cannot CSE the _Thread_local &jyt_thread_errors address
 * across a fiber yield/sleep that migrates the fiber to a different OS worker thread. */
__attribute__((noinline)) void jyt_frame_cleanup_push(JytFrameCleanup *frame, void *const *slots, const char *kinds, long count) {
  JytThreadErrors *errors = &jyt_thread_errors;
  frame->outer = errors->frames;
  frame->slots = slots;
  frame->kinds = kinds;
  frame->count = count;
  errors->frames = frame;
}

__attribute__((noinline, noreturn)) static void jyt_frame_cleanup_bad_pop(void) {
  fputs("hey: frame cleanup popped out of order\n", stderr);
  abort();
}

__attribute__((noinline)) void jyt_frame_cleanup_pop(JytFrameCleanup *frame) {
  JytThreadErrors *errors = &jyt_thread_errors;
  if (__builtin_expect(errors->frames != frame, 0)) jyt_frame_cleanup_bad_pop();
  errors->frames = frame->outer;
}

/* Release the owner slots of every frame the jump abandons: those pushed after the target unit. */
static void jyt_frame_cleanup_unwind(JytThreadErrors *errors, JytFrameCleanup *stop) {
  while (errors->frames && errors->frames != stop) {
    JytFrameCleanup *frame = errors->frames;
    errors->frames = frame->outer;
    for (long i = 0; i < frame->count; i++) {
      void *slot = frame->slots[i];
      switch (frame->kinds[i]) {
        case 'v': jyt_llvm_release_value_ptr(*(JytValue **)slot); *(JytValue **)slot = NULL; break;
        case 'V': jyt_value_release(*(JytValue *)slot); *(JytValue *)slot = jyt_nil(); break;
        case 's': jyt_llvm_release_string_ptr(*(char **)slot); *(char **)slot = NULL; break;
        case 'S': jyt_str_release((JytStr *)slot); *(JytStr *)slot = jyt_str_empty(); break;
        /* Runtime-private malloc resource; unlike s/S this has no SDS header. */
        case 'f': free(*(void **)slot); *(void **)slot = NULL; break;
        /* Native-only unfinished buffer, with a possible SDS header prefix. */
        case 'b': jyt_buffer_dispose((JytBuffer *)slot); break;
        default: fputs("hey: unknown frame cleanup slot kind\n", stderr); abort();
      }
    }
  }
}

static void jyt_runtime_recovery_jump(JytThreadErrors *errors) {
  jyt_frame_cleanup_unwind(errors, errors->recovery->frames);
  JYT_RUNTIME_RECOVERY_JUMP(errors->recovery);
}

__attribute__((noinline)) void jyt_runtime_recovery_push(JytRuntimeRecovery *recovery) {
  JytThreadErrors *errors = &jyt_thread_errors;
  recovery->outer = errors->recovery;
  recovery->frames = errors->frames;
  recovery->silence_depth = jyt_runtime_error_silence_depth;
  recovery->probe_depth = errors->probe_depth;
  recovery->region = jyt_region_current_opaque();
  errors->recovery = recovery;
}

__attribute__((noinline)) void jyt_runtime_recovery_pop(JytRuntimeRecovery *recovery, int unwound) {
  JytThreadErrors *errors = &jyt_thread_errors;
  if (errors->count_errors_unit == recovery) errors->count_errors_unit = NULL;
  errors->recovery = recovery->outer;
  if (!unwound) return;
  /* The abandoned frames never ran their pops: put back what they had pushed. */
  errors->frames = recovery->frames;
  jyt_runtime_error_silence_depth = recovery->silence_depth;
  errors->probe_depth = recovery->probe_depth;
  jyt_region_unwind_to(recovery->region);
}

void jyt_runtime_recovery_resume_outer(void) {
  JytThreadErrors *errors = &jyt_thread_errors;
  if (errors->recovery && errors->count_errors_unit != errors->recovery) jyt_runtime_recovery_jump(errors);
  atomic_fetch_add_explicit(&jyt_error_count_value, 1, memory_order_relaxed);
  if (!atomic_load_explicit(&jyt_count_errors, memory_order_relaxed)) exit(70);
}

int64_t jyt_runtime_run_entry(int64_t (*entry)(void)) {
  if (!entry || jyt_thread_errors.probe_depth != 0) return 70;
  JytRuntimeRecovery recovery;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    return 70;
  }
  int64_t status = entry();
  jyt_runtime_recovery_pop(&recovery, 0);
  return status;
}

/* ---- Safepoints: the stack-limit reason and the unit failure (owner B's half of the contract) ----
 * Owner G places one MIR `safepoint` at function entries and loop back-edges and lowers it to one compare:
 * frame address < jyt_unit_guard -> jyt_safepoint_slow(site). The guard normally sits JYT_STACK_RESERVE above
 * the bottom of the thread's stack, so a frame below it is a stack about to overflow; G's watchdog flags a
 * unit by setting jyt_unit_reason and then raising the guard to UINTPTR_MAX. The reserve leaves room for the
 * slow path, the diagnostic and the unwind. A thread that never called jyt_safepoint_thread_start keeps a
 * zero guard and never takes the slow path. */
_Thread_local JytHotTls jyt_hot_tls;
_Atomic uintptr_t jyt_fast_unit_guard = 0;
static _Atomic uint32_t jyt_safepoint_thread_count = 0;
_Thread_local _Atomic int jyt_unit_reason = JYT_UNIT_REASON_NONE;
_Atomic uint8_t jyt_safepoint_armed = 0;
static _Thread_local uintptr_t jyt_unit_stack_limit = 0;
/* The limit of the thread's own stack. A pooled turn may run on a fiber stack instead; switching to a
 * fiber installs that stack's limit, and switching back to the root installs this one again. */
static _Thread_local uintptr_t jyt_unit_thread_stack_limit = 0;

#if defined(__linux__)
extern int pthread_getattr_np(pthread_t thread, pthread_attr_t *attr);
#endif

static uintptr_t jyt_thread_stack_low(void) {
#if defined(__APPLE__)
  pthread_t self = pthread_self();
  uintptr_t top = (uintptr_t)pthread_get_stackaddr_np(self);
  size_t size = pthread_get_stacksize_np(self);
  return size < top ? top - size : 0;
#elif defined(__linux__)
  pthread_attr_t attr;
  void *address = NULL;
  size_t size = 0;
  if (pthread_getattr_np(pthread_self(), &attr) != 0) return 0;
  int got = pthread_attr_getstack(&attr, &address, &size);
  pthread_attr_destroy(&attr);
  if (got != 0) return 0;
  if ((pid_t)syscall(SYS_gettid) == getpid()) {
    struct rlimit rl;
    if (getrlimit(RLIMIT_STACK, &rl) == 0) {
      size_t eff = rl.rlim_cur == RLIM_INFINITY ? (size_t)(8 * 1024 * 1024) : (size_t)rl.rlim_cur;
      if (eff > size) {
        uintptr_t top = (uintptr_t)address + size;
        return eff < top ? top - eff : 0;
      }
    }
  }
  return (uintptr_t)address;
#else
  return 0;
#endif
}

void jyt_safepoint_thread_start(void) {
  uintptr_t low = jyt_thread_stack_low();
  jyt_unit_stack_limit = low ? low + JYT_STACK_RESERVE : 0;
  jyt_unit_thread_stack_limit = jyt_unit_stack_limit;
  atomic_store_explicit(&jyt_unit_reason, JYT_UNIT_REASON_NONE, memory_order_relaxed);
  atomic_store_explicit(&jyt_unit_guard, jyt_unit_stack_limit, memory_order_relaxed);
  uint32_t prev = atomic_fetch_add_explicit(&jyt_safepoint_thread_count, 1u, memory_order_acq_rel);
  if (prev == 0u) {
    uintptr_t zero = 0;
    atomic_compare_exchange_strong_explicit(&jyt_fast_unit_guard, &zero, jyt_unit_stack_limit,
                                            memory_order_release, memory_order_relaxed);
  } else {
    atomic_store_explicit(&jyt_fast_unit_guard, UINTPTR_MAX, memory_order_release);
  }
}

/* Ends the running unit as an ordinary runtime error: a unit with a recovery point (an actor turn, a Job
 * attempt, a request) unwinds to it and only that unit ends; with none, the process fails fast. */
/* jyt_unit_failed_reason is declared in jyt_rt_internal.h. */

void jyt_unit_fail_reason(int reason, uint32_t site) {
  char message[96];
  jyt_unit_failed_reason = reason;
  const char *what = "stack overflow";
  JytFailureKind kind = JYT_FAILURE_STACK_OVERFLOW;
  if (reason == JYT_UNIT_REASON_TIMEOUT) { what = "timeout"; kind = JYT_FAILURE_BUDGET; }
  else if (reason == JYT_UNIT_REASON_STOPPED) { what = "stopped"; kind = JYT_FAILURE_NATIVE; }
  else if (reason == JYT_UNIT_REASON_CANCELLED) { what = "cancelled"; kind = JYT_FAILURE_NATIVE; }
  snprintf(message, sizeof(message), "%s (safepoint site %u)", what, (unsigned)site);
  jyt_runtime_fail(kind, message);
}

JYT_RT_INTERNAL void jyt_safepoint_stack_switch_for_fiber(void *fiber_stack, size_t stack_bytes) {
  if (!jyt_unit_thread_stack_limit) return;
  uintptr_t limit;
  if (fiber_stack) {
    size_t page = (size_t)sysconf(_SC_PAGESIZE);
    size_t usable = stack_bytes > page ? (stack_bytes - page) : 0u;
    uintptr_t reserve = usable / 4u;
    if (reserve > JYT_STACK_RESERVE) reserve = JYT_STACK_RESERVE;
    if (reserve < (uintptr_t)16384 && usable >= 32768u) reserve = (uintptr_t)16384;
    limit = (uintptr_t)fiber_stack + (uintptr_t)page + reserve;
  } else {
    limit = jyt_unit_thread_stack_limit;
  }
  atomic_store_explicit(&jyt_fast_unit_guard, UINTPTR_MAX, memory_order_relaxed);
  jyt_unit_stack_limit = limit;
  uintptr_t guard = atomic_load_explicit(&jyt_unit_guard, memory_order_relaxed);
  while (guard != UINTPTR_MAX &&
         !atomic_compare_exchange_weak_explicit(&jyt_unit_guard, &guard, limit, memory_order_relaxed, memory_order_relaxed)) {
  }
}

__attribute__((noinline)) void jyt_safepoint_slow(uint32_t site) {
  int reason = atomic_exchange_explicit(&jyt_unit_reason, JYT_UNIT_REASON_NONE, memory_order_acq_rel);
  atomic_store_explicit(&jyt_unit_guard, jyt_unit_stack_limit, memory_order_relaxed);
  if (reason == JYT_UNIT_REASON_PREEMPT) {
    if (jyt_rt_actor_ops && jyt_rt_actor_ops->fiber_preempt_yield) jyt_rt_actor_ops->fiber_preempt_yield();
    return;
  }
  if (reason != JYT_UNIT_REASON_NONE) {
    jyt_unit_fail_reason(reason, site);
    return;
  }
  uintptr_t frame = (uintptr_t)__builtin_frame_address(0);
  if (jyt_unit_stack_limit && frame < jyt_unit_stack_limit) jyt_unit_fail_reason(JYT_UNIT_REASON_STACK_OVERFLOW, site);
}

__attribute__((noinline)) static void jyt_llvm_safepoint_check_tls_or_slow(uint32_t site, uintptr_t frame) {
  uintptr_t guard = atomic_load_explicit(&jyt_unit_guard, memory_order_relaxed);
  if (__builtin_expect(frame < guard, 0)) jyt_safepoint_slow(site);
}

void jyt_llvm_safepoint_check(uint32_t site) {
  uintptr_t guard = atomic_load_explicit(&jyt_fast_unit_guard, memory_order_relaxed);
  uintptr_t frame = (uintptr_t)__builtin_frame_address(0);
  if (__builtin_expect(frame < guard, 0)) jyt_llvm_safepoint_check_tls_or_slow(site, frame);
}

__attribute__((noinline)) static void jyt_mir_rt_loop_safepoint_slow(uint32_t site) {
  jyt_llvm_safepoint_check(site);
}

void jyt_mir_rt_loop_safepoint(uint32_t site) {
  if (__builtin_expect(atomic_load_explicit(&jyt_safepoint_armed, memory_order_relaxed) != 0, 0)) {
    jyt_mir_rt_loop_safepoint_slow(site);
  }
}

/* ---- The unit watchdog (owner G's half of the safepoint contract) ----
 * One runtime thread holds the deadline of every running unit that has one (a Job attempt with
 * attempt_timeout_ns). When a deadline passes it sets TIMEOUT in the running thread's jyt_unit_reason and then
 * raises that thread's jyt_unit_guard to UINTPTR_MAX, so the unit's next safepoint fails that unit alone through
 * its recovery point (Erlang style: the caller, its siblings and main continue).
 * A unit is flagged only through the thread it runs on now: a turn that parks on a fiber detaches its deadline
 * from the thread (withdrawing a flag already raised there, so the next turn on the thread is never hit), and on
 * resume attaches it again, raising the flag again when the deadline passed while it slept. Every attach,
 * detach and flag happens under one mutex, so a deadline never flags a thread its unit has left. */
typedef struct JytUnitDeadline {
  _Atomic unsigned long long due_ns; /* 0 = disarmed/idle on a persistent TLS slot */
  _Atomic int fired;
  int armed;
  int trigger_reason;
  int in_watch_list;
  int is_tls_slot;
  _Atomic uintptr_t *guard; /* the running thread's; NULL while the unit is parked */
  _Atomic int *reason;
  struct JytUnitDeadline *prev;
  struct JytUnitDeadline *next;
  struct JytUnitDeadline *prev_current; /* stack link for nested deadlines on the same turn */
} JytUnitDeadline;

static pthread_mutex_t jyt_unit_watch_mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t jyt_unit_watch_cond = PTHREAD_COND_INITIALIZER;
static pthread_mutex_t jyt_safepoint_arm_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytUnitDeadline *jyt_unit_watch_list = NULL;
static int jyt_unit_watch_started = 0;
static _Atomic unsigned long long jyt_unit_watch_next_wake_ns = 0;
static int jyt_safepoint_armed_count = 0;
static _Thread_local JytUnitDeadline *jyt_unit_deadline_current = NULL;
static _Thread_local JytUnitDeadline *jyt_unit_deadline_tls_slot = NULL;
static pthread_key_t jyt_unit_slot_key;
static pthread_once_t jyt_unit_slot_key_once = PTHREAD_ONCE_INIT;

JYT_RT_INTERNAL void jyt_unit_deadline_clear_current(void) {
  jyt_unit_deadline_current = NULL;
}

static void jyt_safepoint_armed_inc(void) {
  pthread_mutex_lock(&jyt_safepoint_arm_mutex);
  jyt_safepoint_armed_count += 1;
  atomic_store_explicit(&jyt_safepoint_armed, 1u, memory_order_release);
  pthread_mutex_unlock(&jyt_safepoint_arm_mutex);
}

static void jyt_safepoint_armed_dec(void) {
  pthread_mutex_lock(&jyt_safepoint_arm_mutex);
  jyt_safepoint_armed_count -= 1;
  if (jyt_safepoint_armed_count <= 0) {
    jyt_safepoint_armed_count = 0;
    atomic_store_explicit(&jyt_safepoint_armed, 0u, memory_order_release);
  }
  pthread_mutex_unlock(&jyt_safepoint_arm_mutex);
}

JYT_RT_INTERNAL int jyt_safepoint_preempt_arm(_Atomic uintptr_t *guard, _Atomic int *reason) {
  if (!guard || !reason) return 0;
  int expected = JYT_UNIT_REASON_NONE;
  if (!atomic_compare_exchange_strong_explicit(reason, &expected, JYT_UNIT_REASON_PREEMPT,
                                               memory_order_acq_rel, memory_order_relaxed)) {
    return 0;
  }
  atomic_store_explicit(guard, UINTPTR_MAX, memory_order_release);
  atomic_store_explicit(&jyt_fast_unit_guard, UINTPTR_MAX, memory_order_release);
  jyt_safepoint_armed_inc();
  return 1;
}

JYT_RT_INTERNAL void jyt_safepoint_preempt_disarm(_Atomic uintptr_t *guard, _Atomic int *reason, int clear_flag) {
  if (clear_flag && reason) {
    int expected = JYT_UNIT_REASON_PREEMPT;
    if (atomic_compare_exchange_strong_explicit(reason, &expected, JYT_UNIT_REASON_NONE,
                                                memory_order_acq_rel, memory_order_relaxed) && guard) {
      /* Guard resets on next safepoint or stack switch; do not clobber another thread's stack limit. */
    }
  }
  jyt_safepoint_armed_dec();
}

JYT_RT_INTERNAL int jyt_safepoint_interrupt_arm(_Atomic uintptr_t *guard, _Atomic int *reason, int why) {
  if (!guard || !reason) return 0;
  atomic_store_explicit(reason, why, memory_order_release);
  atomic_store_explicit(guard, UINTPTR_MAX, memory_order_release);
  atomic_store_explicit(&jyt_fast_unit_guard, UINTPTR_MAX, memory_order_release);
  jyt_safepoint_armed_inc();
  return 1;
}

JYT_RT_INTERNAL void jyt_safepoint_interrupt_disarm(_Atomic int *reason, int expected_why, int clear_flag) {
  if (clear_flag && reason) {
    int expected = expected_why;
    (void)atomic_compare_exchange_strong_explicit(reason, &expected, JYT_UNIT_REASON_NONE,
                                                  memory_order_acq_rel, memory_order_relaxed);
  }
  jyt_safepoint_armed_dec();
}

static void jyt_unit_deadline_flag_locked(JytUnitDeadline *deadline) {
  if (!deadline->guard) return;
  int why = deadline->trigger_reason ? deadline->trigger_reason : JYT_UNIT_REASON_TIMEOUT;
  atomic_store_explicit(deadline->reason, why, memory_order_release);
  atomic_store_explicit(deadline->guard, UINTPTR_MAX, memory_order_release);
  atomic_store_explicit(&jyt_fast_unit_guard, UINTPTR_MAX, memory_order_release);
  if (!deadline->armed) {
    deadline->armed = 1;
    jyt_safepoint_armed_inc();
  }
}

static void *jyt_unit_watch_main(void *unused) {
  (void)unused;
  pthread_mutex_lock(&jyt_unit_watch_mutex);
  for (;;) {
    unsigned long long now = jyt_now_ns();
    unsigned long long next_due = 0;
    for (JytUnitDeadline *d = jyt_unit_watch_list; d; d = d->next) {
      if (atomic_load_explicit(&d->fired, memory_order_relaxed)) continue;
      unsigned long long due = atomic_load_explicit(&d->due_ns, memory_order_acquire);
      if (due == 0) continue;
      if (due <= now) {
        if (d->is_tls_slot) {
          /* Claim firing atomically against lock-free jyt_unit_deadline_end(). */
          if (!atomic_compare_exchange_strong_explicit(&d->due_ns, &due, 0,
                                                       memory_order_acq_rel, memory_order_relaxed)) {
            continue;
          }
        }
        atomic_store_explicit(&d->fired, 1, memory_order_release);
        jyt_unit_deadline_flag_locked(d);
      } else if (!next_due || due < next_due) {
        next_due = due;
      }
    }
    /* Publish planned wake time with release, then re-scan TLS slots with acquire.
     * When idle (!next_due) while TLS deadline slots exist, bound the wait to 5 ms so
     * hot request threads can use release/acquire without a seq_cst fence per request. */
    atomic_store_explicit(&jyt_unit_watch_next_wake_ns, next_due, memory_order_release);
    int rescan_changed = 0;
    int has_tls_slots = 0;
    for (JytUnitDeadline *d = jyt_unit_watch_list; d; d = d->next) {
      if (!d->is_tls_slot) continue;
      has_tls_slots = 1;
      unsigned long long due = atomic_load_explicit(&d->due_ns, memory_order_acquire);
      if (due == 0) continue;
      if (due <= now || !next_due || due < next_due) { rescan_changed = 1; break; }
    }
    if (rescan_changed) continue;
    if (!next_due && !has_tls_slots) {
      pthread_cond_wait(&jyt_unit_watch_cond, &jyt_unit_watch_mutex);
    } else {
      struct timespec wake;
      clock_gettime(CLOCK_REALTIME, &wake);
      unsigned long long wait_ns = next_due ? (next_due - now) : 5000000ULL;
      wake.tv_sec += (time_t)(wait_ns / 1000000000ULL);
      wake.tv_nsec += (long)(wait_ns % 1000000000ULL);
      if (wake.tv_nsec >= 1000000000L) { wake.tv_sec += 1; wake.tv_nsec -= 1000000000L; }
      pthread_cond_timedwait(&jyt_unit_watch_cond, &jyt_unit_watch_mutex, &wake);
    }
  }
  return NULL;
}

/* Attaches the unit to the calling thread: from now on the watchdog flags this thread for it. */
static void jyt_unit_deadline_attach_locked(JytUnitDeadline *deadline) {
  deadline->guard = &jyt_unit_guard;
  deadline->reason = &jyt_unit_reason;
  if (atomic_load_explicit(&deadline->fired, memory_order_relaxed)) jyt_unit_deadline_flag_locked(deadline);
}

/* Detaches the unit from the calling thread and withdraws a flag it raised there. */
static void jyt_unit_deadline_detach_locked(JytUnitDeadline *deadline) {
  if (deadline->armed) {
    deadline->armed = 0;
    jyt_safepoint_armed_dec();
  }
  if (atomic_load_explicit(&deadline->fired, memory_order_relaxed) && deadline->guard) {
    int expected = deadline->trigger_reason ? deadline->trigger_reason : JYT_UNIT_REASON_TIMEOUT;
    atomic_compare_exchange_strong_explicit(&jyt_unit_reason, &expected, JYT_UNIT_REASON_NONE,
                                            memory_order_acq_rel, memory_order_relaxed);
    uintptr_t raised = UINTPTR_MAX;
    atomic_compare_exchange_strong_explicit(&jyt_unit_guard, &raised, jyt_unit_stack_limit,
                                            memory_order_relaxed, memory_order_relaxed);
  }
  deadline->guard = NULL;
  deadline->reason = NULL;
}

static void jyt_unit_slot_thread_exit(void *raw) {
  JytUnitDeadline *slot = (JytUnitDeadline *)raw;
  if (!slot) return;
  pthread_mutex_lock(&jyt_unit_watch_mutex);
  jyt_unit_deadline_detach_locked(slot);
  if (slot->in_watch_list) {
    if (slot->prev) slot->prev->next = slot->next;
    else jyt_unit_watch_list = slot->next;
    if (slot->next) slot->next->prev = slot->prev;
    slot->in_watch_list = 0;
  }
  pthread_mutex_unlock(&jyt_unit_watch_mutex);
  free(slot);
}

static void jyt_unit_slot_key_init(void) {
  (void)pthread_key_create(&jyt_unit_slot_key, jyt_unit_slot_thread_exit);
}

static int jyt_unit_watch_ensure_started_locked(void) {
  if (jyt_unit_watch_started) return 1;
  pthread_t thread;
  if (pthread_create(&thread, NULL, jyt_unit_watch_main, NULL) != 0) return 0;
  pthread_detach(thread);
  jyt_unit_watch_started = 1;
  return 1;
}

static JytUnitDeadline *jyt_unit_deadline_ensure_tls_slot(void) {
  if (__builtin_expect(jyt_unit_deadline_tls_slot != NULL, 1)) return jyt_unit_deadline_tls_slot;
  pthread_once(&jyt_unit_slot_key_once, jyt_unit_slot_key_init);
  JytUnitDeadline *slot = (JytUnitDeadline *)calloc(1, sizeof(JytUnitDeadline));
  if (!slot) return NULL;
  atomic_init(&slot->due_ns, 0);
  atomic_init(&slot->fired, 0);
  slot->trigger_reason = JYT_UNIT_REASON_TIMEOUT;
  slot->is_tls_slot = 1;
  pthread_mutex_lock(&jyt_unit_watch_mutex);
  if (!jyt_unit_watch_ensure_started_locked()) {
    pthread_mutex_unlock(&jyt_unit_watch_mutex);
    free(slot);
    return NULL;
  }
  slot->next = jyt_unit_watch_list;
  if (jyt_unit_watch_list) jyt_unit_watch_list->prev = slot;
  jyt_unit_watch_list = slot;
  slot->in_watch_list = 1;
  slot->guard = &jyt_unit_guard;
  slot->reason = &jyt_unit_reason;
  pthread_mutex_unlock(&jyt_unit_watch_mutex);
  (void)pthread_setspecific(jyt_unit_slot_key, slot);
  jyt_unit_deadline_tls_slot = slot;
  return slot;
}

static void *jyt_unit_deadline_begin_internal(unsigned long long timeout_ns, int allow_zero, unsigned long long now_ns) {
  if (timeout_ns == 0 && !allow_zero) return NULL;
  /* Lock-free fast path for non-nested timed units (Web.serve requests, actor turns):
   * reuses the thread's persistent slot with zero malloc, zero free, zero mutex, zero seq_cst, and zero cond_signal. */
  if (__builtin_expect(!allow_zero && jyt_unit_deadline_current == NULL, 1)) {
    JytUnitDeadline *slot = jyt_unit_deadline_ensure_tls_slot();
    if (__builtin_expect(slot != NULL, 1)) {
      unsigned long long now = now_ns ? now_ns : jyt_now_ns();
      unsigned long long due = timeout_ns > ULLONG_MAX - now ? ULLONG_MAX : now + timeout_ns;
      atomic_store_explicit(&slot->fired, 0, memory_order_relaxed);
      atomic_store_explicit(&slot->due_ns, due, memory_order_release);
      unsigned long long wake = atomic_load_explicit(&jyt_unit_watch_next_wake_ns, memory_order_acquire);
      if (__builtin_expect(wake == 0 || due < wake, 0)) {
        pthread_mutex_lock(&jyt_unit_watch_mutex);
        pthread_cond_signal(&jyt_unit_watch_cond);
        pthread_mutex_unlock(&jyt_unit_watch_mutex);
      }
      slot->prev_current = NULL;
      jyt_unit_deadline_current = slot;
      return slot;
    }
  }
  JytUnitDeadline *deadline = (JytUnitDeadline *)jyt_xmalloc(sizeof(JytUnitDeadline));
  memset(deadline, 0, sizeof(*deadline));
  deadline->trigger_reason = JYT_UNIT_REASON_TIMEOUT;
  unsigned long long due = ULLONG_MAX;
  if (timeout_ns > 0) {
    unsigned long long now = now_ns ? now_ns : jyt_now_ns();
    due = timeout_ns > ULLONG_MAX - now ? ULLONG_MAX : now + timeout_ns;
  }
  atomic_init(&deadline->due_ns, due);
  atomic_init(&deadline->fired, 0);
  pthread_mutex_lock(&jyt_unit_watch_mutex);
  if (timeout_ns > 0) {
    if (!jyt_unit_watch_ensure_started_locked()) {
      pthread_mutex_unlock(&jyt_unit_watch_mutex);
      free(deadline);
      jyt_runtime_error("attempt_timeout_ns: the watchdog thread could not start");
      return NULL;
    }
    deadline->next = jyt_unit_watch_list;
    if (jyt_unit_watch_list) jyt_unit_watch_list->prev = deadline;
    jyt_unit_watch_list = deadline;
    deadline->in_watch_list = 1;
    pthread_cond_signal(&jyt_unit_watch_cond);
  }
  jyt_unit_deadline_attach_locked(deadline);
  pthread_mutex_unlock(&jyt_unit_watch_mutex);
  deadline->prev_current = jyt_unit_deadline_current;
  jyt_unit_deadline_current = deadline;
  return deadline;
}

__attribute__((noinline)) void *jyt_unit_deadline_begin(unsigned long long timeout_ns) {
  return jyt_unit_deadline_begin_internal(timeout_ns, 0, 0);
}

JYT_RT_INTERNAL void *jyt_unit_deadline_begin_at(unsigned long long timeout_ns, unsigned long long now_ns) {
  return jyt_unit_deadline_begin_internal(timeout_ns, 0, now_ns);
}

JYT_RT_INTERNAL void *jyt_unit_deadline_begin_cancelable(unsigned long long timeout_ns) {
  return jyt_unit_deadline_begin_internal(timeout_ns, 1, 0);
}

JYT_RT_INTERNAL void jyt_unit_deadline_arm_cancel_after(void *handle, unsigned long long grace_ns, int reason) {
  JytUnitDeadline *deadline = (JytUnitDeadline *)handle;
  if (!deadline) return;
  int why = reason ? reason : JYT_UNIT_REASON_CANCELLED;
  pthread_mutex_lock(&jyt_unit_watch_mutex);
  if (atomic_load_explicit(&deadline->fired, memory_order_relaxed)) {
    pthread_mutex_unlock(&jyt_unit_watch_mutex);
    return;
  }
  deadline->trigger_reason = why;
  if (grace_ns == 0) {
    atomic_store_explicit(&deadline->due_ns, 0, memory_order_release);
    atomic_store_explicit(&deadline->fired, 1, memory_order_release);
    jyt_unit_deadline_flag_locked(deadline);
    pthread_mutex_unlock(&jyt_unit_watch_mutex);
    return;
  }
  unsigned long long now = jyt_now_ns();
  unsigned long long due = grace_ns > ULLONG_MAX - now ? ULLONG_MAX : now + grace_ns;
  unsigned long long cur_due = atomic_load_explicit(&deadline->due_ns, memory_order_relaxed);
  if (cur_due == 0 || due < cur_due) atomic_store_explicit(&deadline->due_ns, due, memory_order_release);
  if (!deadline->in_watch_list && jyt_unit_watch_ensure_started_locked()) {
    deadline->next = jyt_unit_watch_list;
    if (jyt_unit_watch_list) jyt_unit_watch_list->prev = deadline;
    jyt_unit_watch_list = deadline;
    deadline->in_watch_list = 1;
  }
  pthread_cond_signal(&jyt_unit_watch_cond);
  pthread_mutex_unlock(&jyt_unit_watch_mutex);
}

__attribute__((noinline)) void jyt_unit_deadline_end(void *handle) {
  JytUnitDeadline *deadline = (JytUnitDeadline *)handle;
  if (!deadline) return;
  if (__builtin_expect(deadline->is_tls_slot, 1)) {
    unsigned long long prev_due = atomic_exchange_explicit(&deadline->due_ns, 0, memory_order_acq_rel);
    if (__builtin_expect(prev_due == 0 || atomic_load_explicit(&deadline->fired, memory_order_acquire) != 0, 0)) {
      pthread_mutex_lock(&jyt_unit_watch_mutex);
      jyt_unit_deadline_detach_locked(deadline);
      atomic_store_explicit(&deadline->fired, 0, memory_order_release);
      deadline->guard = &jyt_unit_guard;
      deadline->reason = &jyt_unit_reason;
      pthread_mutex_unlock(&jyt_unit_watch_mutex);
    }
    JytUnitDeadline **link = &jyt_unit_deadline_current;
    while (*link && *link != deadline) link = &(*link)->prev_current;
    if (*link == deadline) *link = deadline->prev_current;
    return;
  }
  pthread_mutex_lock(&jyt_unit_watch_mutex);
  jyt_unit_deadline_detach_locked(deadline);
  if (deadline->in_watch_list) {
    if (deadline->prev) deadline->prev->next = deadline->next;
    else jyt_unit_watch_list = deadline->next;
    if (deadline->next) deadline->next->prev = deadline->prev;
    deadline->in_watch_list = 0;
  }
  pthread_mutex_unlock(&jyt_unit_watch_mutex);
  JytUnitDeadline **link = &jyt_unit_deadline_current;
  while (*link && *link != deadline) link = &(*link)->prev_current;
  if (*link == deadline) *link = deadline->prev_current;
  free(deadline);
}

/* A turn parks on a fiber, or resumes: its deadline stack follows the turn, never the thread. */
JYT_RT_INTERNAL void *jyt_unit_deadline_park(void) {
  JytUnitDeadline *head = jyt_unit_deadline_current;
  if (!head) return NULL;
  pthread_mutex_lock(&jyt_unit_watch_mutex);
  for (JytUnitDeadline *d = head; d; d = d->prev_current) {
    if (d->is_tls_slot) {
      d->is_tls_slot = 0;
      if (jyt_unit_deadline_tls_slot == d) {
        jyt_unit_deadline_tls_slot = NULL;
        (void)pthread_setspecific(jyt_unit_slot_key, NULL);
      }
    }
    jyt_unit_deadline_detach_locked(d);
  }
  pthread_mutex_unlock(&jyt_unit_watch_mutex);
  jyt_unit_deadline_current = NULL;
  return head;
}

JYT_RT_INTERNAL void jyt_unit_deadline_resume(void *handle) {
  JytUnitDeadline *head = (JytUnitDeadline *)handle;
  jyt_unit_deadline_current = head;
  if (!head) return;
  pthread_mutex_lock(&jyt_unit_watch_mutex);
  for (JytUnitDeadline *d = head; d; d = d->prev_current) {
    jyt_unit_deadline_attach_locked(d);
  }
  pthread_mutex_unlock(&jyt_unit_watch_mutex);
}

JYT_RT_INTERNAL int jyt_ascii_strncasecmp(const char *a, const char *b, size_t n) {
  for (size_t i = 0; i < n; i++) {
    unsigned char ca = (unsigned char)tolower((unsigned char)(a ? a[i] : 0));
    unsigned char cb = (unsigned char)tolower((unsigned char)(b ? b[i] : 0));
    if (ca != cb) return (int)ca - (int)cb;
    if (ca == 0) return 0;
  }
  return 0;
}

/* jyt_web_*_key* and jyt_json_put_* helpers live in jyt_rt_containers.c (rt_containers). */


static JytValue **jyt_mir_registered_globals = NULL;
static int64_t jyt_mir_registered_globals_count = 0;

void jyt_mir_rt_register_globals(void *slots, int64_t count) {
  jyt_mir_registered_globals = (JytValue **)slots;
  jyt_mir_registered_globals_count = count;
}

static void jyt_mir_drain_registered_globals(void) {
  JytValue **slots = jyt_mir_registered_globals;
  int64_t n = jyt_mir_registered_globals_count;
  jyt_mir_registered_globals = NULL;
  jyt_mir_registered_globals_count = 0;
  if (!slots || n <= 0) return;
  for (int64_t i = 0; i < n; i++) {
    jyt_llvm_global_slot_store(&slots[i], NULL);
  }
}

typedef struct {
  JytRtShutdownHookFn fn;
  int order;
} JytRtShutdownHookEntry;

#define JYT_RT_MAX_SHUTDOWN_HOOKS 32
static pthread_mutex_t jyt_rt_shutdown_hooks_mutex = PTHREAD_MUTEX_INITIALIZER;
static JytRtShutdownHookEntry jyt_rt_shutdown_hooks[JYT_RT_MAX_SHUTDOWN_HOOKS];
static size_t jyt_rt_shutdown_hook_count = 0;

JYT_RT_INTERNAL void jyt_rt_register_shutdown_hook(JytRtShutdownHookFn fn, int order) {
  if (!fn) return;
  pthread_mutex_lock(&jyt_rt_shutdown_hooks_mutex);
  for (size_t i = 0; i < jyt_rt_shutdown_hook_count; i++) {
    if (jyt_rt_shutdown_hooks[i].fn == fn) {
      pthread_mutex_unlock(&jyt_rt_shutdown_hooks_mutex);
      return;
    }
  }
  if (jyt_rt_shutdown_hook_count < JYT_RT_MAX_SHUTDOWN_HOOKS) {
    size_t pos = jyt_rt_shutdown_hook_count++;
    while (pos > 0 && jyt_rt_shutdown_hooks[pos - 1].order > order) {
      jyt_rt_shutdown_hooks[pos] = jyt_rt_shutdown_hooks[pos - 1];
      pos--;
    }
    jyt_rt_shutdown_hooks[pos].fn = fn;
    jyt_rt_shutdown_hooks[pos].order = order;
  }
  pthread_mutex_unlock(&jyt_rt_shutdown_hooks_mutex);
}

static void jyt_rt_run_shutdown_hooks(int min_order, int max_order) {
  JytRtShutdownHookEntry snap[JYT_RT_MAX_SHUTDOWN_HOOKS];
  size_t count = 0;
  pthread_mutex_lock(&jyt_rt_shutdown_hooks_mutex);
  for (size_t i = 0; i < jyt_rt_shutdown_hook_count; i++) {
    if (jyt_rt_shutdown_hooks[i].order >= min_order && jyt_rt_shutdown_hooks[i].order <= max_order) {
      snap[count++] = jyt_rt_shutdown_hooks[i];
    }
  }
  pthread_mutex_unlock(&jyt_rt_shutdown_hooks_mutex);
  for (size_t i = 0; i < count; i++) {
    snap[i].fn();
  }
}

void jyt_runtime_shutdown(void) {
  /* Phase 1: registered subsystem shutdown hooks (workers/jobs, reactor, actors, ffi) */
  jyt_rt_run_shutdown_hooks(0, 54);
  jyt_mir_drain_registered_globals();
  /* Phase 2: const aggregates (order 55..65) */
  jyt_rt_run_shutdown_hooks(55, 65);
  if (jyt_stats_enabled) {
    fprintf(stderr, "JYT_STATS capability_profile_reads=%lu\n",
            atomic_load_explicit(&jyt_browser_capability_profile_reads, memory_order_relaxed));
  }
  const char *alloc_env = jyt_test_hook_getenv("JYT_ALLOC_STATS");
  if (alloc_env && alloc_env[0] != '\0') {
    if (jyt_rt_container_ops && jyt_rt_container_ops->allocations_value) {
      JytValue stats = jyt_rt_container_ops->allocations_value();
      char *text = jyt_value_to_owned_cstr(stats);
      fprintf(stderr, "JYT_ALLOC_STATS %s\n", text);
      free(text);
      jyt_value_release(stats);
    } else {
      unsigned long long boxes_made = jyt_alloc_shard_total(JYT_SHARD_BOXES_MADE);
      unsigned long long boxes_retired = jyt_alloc_shard_total(JYT_SHARD_BOXES_RETIRED);
      long boxes_live = boxes_made > boxes_retired ? (long)(boxes_made - boxes_retired) : 0;
      unsigned long long backings_made = jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_MADE);
      unsigned long long backings_retired = jyt_alloc_shard_total(JYT_SHARD_STRING_BACKINGS_RETIRED);
      long backings_live = backings_made > backings_retired ? (long)(backings_made - backings_retired) : 0;
      fprintf(stderr, "JYT_ALLOC_STATS {\"xmalloc_calls\":%llu,\"xmalloc_bytes\":%llu,\"releases\":%llu,\"clones\":%llu,\"boxes_made\":%llu,\"boxes_retired\":%llu,\"boxes_live\":%ld,\"string_backings_made\":%llu,\"string_backings_retired\":%llu,\"string_backings_live\":%ld}\n",
              jyt_alloc_shard_total(JYT_SHARD_XMALLOC_CALLS),
              jyt_alloc_shard_total(JYT_SHARD_XMALLOC_BYTES),
              jyt_alloc_shard_total(JYT_SHARD_RELEASES),
              jyt_alloc_shard_total(JYT_SHARD_CLONES),
              boxes_made, boxes_retired, boxes_live,
              backings_made, backings_retired, backings_live);
    }
  }
  pthread_mutex_lock(&jyt_argv_mutex);
  if (jyt_argv_snapshot) {
    for (int i = 0; i < jyt_argc_snapshot; i++) free(jyt_argv_snapshot[i]);
    free(jyt_argv_snapshot);
    jyt_argv_snapshot = NULL;
    jyt_argc_snapshot = 0;
  }
  pthread_mutex_unlock(&jyt_argv_mutex);
  /* Phase 3: shape registry, message caches, actor names (order 66..89) */
  jyt_rt_run_shutdown_hooks(66, 89);
  /* The main thread's parked cells go back to malloc (see BOX REUSE); exit runs no thread destructor. */
  jyt_box_pool_drain(jyt_box_pool_current(0));
  /* Phase 4: arena shutdown (order 90..100, only if regions were used) */
  jyt_rt_run_shutdown_hooks(90, 100);
  jyt_runtime_error_buffer_clear();
  jyt_stack_overflow_uninstall();
}

JytValue jyt_nil(void) {
  JytValue value = {0};
  value.kind = JYT_NIL;
  value.as.int_value = 0;
  return value;
}

/* String backing lifecycle mirrors the bytes pattern -- retain relaxed, release acq_rel, NULL-tolerant both ways -- plus the +1 and the suffix rule. */

/* One allocation, not two: the text lives in the tail of the backing's own malloc, so a string still costs exactly one allocation.
 * The `length` bytes at `base` are left for the caller to write; `base[length]` is already the terminator. A primitive that
 * knows its result's size builds the text in place here instead of in a temporary it would then copy or adopt. */
/* The 4 GiB String cap (L-STR-06 and the 607 ruling): a String holds at most UINT32_MAX bytes, the length the frozen
 * 16-byte String value can carry, so 608's representation changes no result. Every String block is born or grown
 * through the three allocators below, and each refuses a longer length first. The error ends the unit of work; if
 * it returns (the REPL), the process stops, because every caller is about to write `length` bytes. */
/* JYT_STRING_MAX_BYTES is defined in jyt_rt_internal.h */

JYT_RT_INTERNAL void jyt_string_cap_require(size_t length) {
  if (length <= JYT_STRING_MAX_BYTES) return;
  jyt_runtime_error("String is too large: a String holds at most 4 GiB (4294967295 bytes)");
  exit(70);
}

void jyt_alloc_note_string_release(int owned) {
  if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), owned ? JYT_SHARD_STRING_RELEASES_OWNED : JYT_SHARD_STRING_RELEASES_UNOWNED, 1);
}

JYT_RT_INTERNAL JytStringBacking *jyt_string_backing_new_uninit(size_t length) {
  jyt_string_cap_require(length);
  /* Round the size to max alignment: under Guard Malloc an unrounded tail allocation misaligns the header and `refs` faults SIGBUS on arm64 (sanitiser gate cell 3). */
  size_t bytes = sizeof(JytStringBacking) + length + 1;
  size_t align = sizeof(void *) * 2;  /* 16 on both supported targets */
  bytes = (bytes + (align - 1)) & ~(align - 1);

  /* Account the payload exactly as jyt_strdup did (calls +1, bytes +length+1) and the header nowhere -- these are shared gate discriminators and break if widened. */
  void *raw = jyt_region_carve_object(bytes);
  size_t region_bit = raw ? JYT_STRING_REGION_MASK : 0;
  if (!raw) raw = jyt_small_take(bytes);
  if (!raw) {
    fprintf(stderr, "hey: out of memory\n");
    abort();
  }
  jyt_alloc_note_strdup(length + 1);
  if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_STRING_BACKINGS_MADE, 1);
  JytStringBacking *backing = (JytStringBacking *)raw;
  atomic_init(&backing->refs, 1);
  backing->cap_origin = region_bit;
  backing->base = (char *)(backing + 1);
  backing->length = length;
  /* Track C: the alignment rounding above already reserved slack past length+1; expose it as capacity so the first in-place append can often avoid a realloc. Accounting (jyt_alloc_note_strdup) stays exactly length+1 -- capacity is the physical buffer, not the accounted payload. */
  jyt_string_backing_set(backing, bytes - sizeof(JytStringBacking) - 1, JYT_STRING_ORIGIN_INLINE);
  backing->base[length] = '\0';  /* ALWAYS, including length == 0 */
  return backing;
}

JYT_RT_INTERNAL JytStringBacking *jyt_string_backing_new_owned(const char *text, size_t length) {
  JytStringBacking *backing = jyt_string_backing_new_uninit(length);
  if (length && text) memcpy(backing->base, text, length);
  return backing;
}

JYT_RT_INTERNAL void jyt_string_backing_retain(JytStringBacking *backing) {
  if (!backing || jyt_string_backing_is_permanent(backing)) return;
  size_t refs = atomic_load_explicit(&backing->refs, memory_order_relaxed);
  if (__builtin_expect((refs & JYT_STR_SHARED_ATOMIC_BIT) == 0u, 1)) {
    atomic_store_explicit(&backing->refs, refs + 1u, memory_order_relaxed);
    return;
  }
  atomic_fetch_add_explicit(&backing->refs, 1u, memory_order_relaxed);
}

JYT_RT_INTERNAL void jyt_string_backing_release(JytStringBacking *backing) {
  if (!backing || jyt_string_backing_is_permanent(backing)) return;
  /* Falsification: free on every release instead of at zero; the alias battery and sanitiser must go red or they are not detectors. */
  if (!jyt_violate_string_backing_enabled) {
    size_t refs = atomic_load_explicit(&backing->refs, memory_order_relaxed);
    if (__builtin_expect(jyt_rc_assert_enabled && (refs & ~JYT_STR_SHARED_ATOMIC_BIT) < 1u, 0)) {
      jyt_rc_assert_fail("string", "jyt_string_backing_release", backing, refs, "refs >= 1 (live header)");
    }
    if (__builtin_expect((refs & JYT_STR_SHARED_ATOMIC_BIT) == 0u, 1)) {
      if (refs > 1u) {
        atomic_store_explicit(&backing->refs, refs - 1u, memory_order_relaxed);
        return;
      }
    } else {
      if ((atomic_fetch_sub_explicit(&backing->refs, 1u, memory_order_acq_rel) & ~JYT_STR_SHARED_ATOMIC_BIT) != 1u) return;
    }
  }
  int adopted = jyt_string_backing_origin(backing) == JYT_STRING_ORIGIN_ADOPTED;
  if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_STRING_BACKINGS_RETIRED, 1);
  if (adopted) free(backing->base);
  if (jyt_string_backing_in_region(backing)) jyt_region_object_died(backing);
  /* An inline backing's block is its header plus capacity and terminator (16-byte rounded at birth and growth). */
  else jyt_small_give(backing, adopted ? sizeof(JytStringBacking) : sizeof(JytStringBacking) + jyt_string_backing_capacity(backing) + 1);
}

/* Track C: grow a SOLE-OWNED backing so capacity >= need, amortized doubling.
   Returns the (possibly relocated) backing -- an INLINE header+payload block moves
   as one realloc, so callers MUST adopt the returned pointer. The caller must hold
   the only reference; growing a shared backing would corrupt other views. */
JYT_RT_INTERNAL JytStringBacking *jyt_string_backing_grow(JytStringBacking *backing, size_t need) {
  jyt_string_cap_require(need);
  if (jyt_string_backing_capacity(backing) >= need) return backing;
  /* Track C: count every actual realloc so the alloc-stats gate can prove growth stays geometric.
     jyt_alloc_note_strdup does NOT see these reallocs, so without this counter an in-place append
     that regressed to per-append growth would be invisible to the instrumentation. */
  if (jyt_alloc_stats_enabled) jyt_alloc_shard_bump(jyt_alloc_shard_local(), JYT_SHARD_STRING_GROWS, 1);
  size_t newcap = jyt_string_backing_capacity(backing) ? jyt_string_backing_capacity(backing) : 8;
  while (newcap < need) newcap <<= 1;
  if (jyt_string_backing_origin(backing) == JYT_STRING_ORIGIN_INLINE && jyt_string_backing_in_region(backing)) {
    /* A region header block cannot move: the text moves out to its own malloc'd buffer instead. */
    char *adopted = (char *)malloc(newcap + 1);
    if (!adopted) { fprintf(stderr, "hey: out of memory\n"); abort(); }
    memcpy(adopted, backing->base, backing->length + 1);
    backing->base = adopted;
    jyt_string_backing_set(backing, newcap, JYT_STRING_ORIGIN_ADOPTED);
    return backing;
  }
  if (jyt_string_backing_origin(backing) == JYT_STRING_ORIGIN_INLINE) {
    size_t bytes = sizeof(JytStringBacking) + newcap + 1;
    size_t align = sizeof(void *) * 2;  /* match jyt_string_backing_new_owned's rounding */
    bytes = (bytes + (align - 1)) & ~(align - 1);
    JytStringBacking *grown;
    if (jyt_small_owns(backing)) {
      /* A small-page block is not a malloc block: move it instead of realloc'ing it. */
      grown = (JytStringBacking *)jyt_small_take(bytes);
      if (!grown) { fprintf(stderr, "hey: out of memory\n"); abort(); }
      memcpy(grown, backing, sizeof(JytStringBacking) + backing->length + 1);
      jyt_small_give(backing, 0);
    } else {
      grown = (JytStringBacking *)realloc(backing, bytes);
      if (!grown) { fprintf(stderr, "hey: out of memory\n"); abort(); }
    }
    grown->base = (char *)(grown + 1);  /* header relocated: recompute the tail pointer */
    jyt_string_backing_set(grown, bytes - sizeof(JytStringBacking) - 1, JYT_STRING_ORIGIN_INLINE);
    return grown;
  }
  /* ADOPTED: `base` is a separate allocation we own outright. */
  char *grown_base = (char *)realloc(backing->base, newcap + 1);
  if (!grown_base) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  backing->base = grown_base;
  jyt_string_backing_set(backing, newcap, JYT_STRING_ORIGIN_ADOPTED);
  return backing;
}

/* jyt_callable_bound_at lives in jyt_rt_callable.c (rt_containers). */

/* A cleanup frame is not a new request unit: native count-and-return mode
 * follows through it, including changes made by the consumer. */
JYT_RT_INTERNAL void jyt_runtime_owner_recovery_push(JytRuntimeRecovery *recovery) {
  int returning = jyt_thread_errors.count_errors_unit == jyt_thread_errors.recovery;
  jyt_runtime_recovery_push(recovery);
  if (returning) jyt_thread_errors.count_errors_unit = recovery;
}

JYT_RT_INTERNAL void jyt_runtime_owner_recovery_pop(JytRuntimeRecovery *recovery) {
  if (jyt_thread_errors.count_errors_unit == recovery) jyt_thread_errors.count_errors_unit = recovery->outer;
  jyt_runtime_recovery_pop(recovery, 0);
}

/* One counted clone (called only when jyt_alloc_stats_enabled): `clones` as before, and in the gates' build the
 * census class. A string is a retain when its clone bumps the backing, a deep copy of its bytes otherwise;
 * containers count as retains here, and jyt_json_object_clone / jyt_json_array_clone count their own copies. */
/* Out of line and cold: with counting off, jyt_value_clone keeps only its one existing flag test. */
__attribute__((noinline, cold)) static void jyt_value_clone_census(JytValue value) {
  JytAllocShard *shard = jyt_alloc_shard_local();
  jyt_alloc_shard_bump(shard, JYT_SHARD_CLONES, 1);
#ifdef JYT_RUNTIME_TEST_HOOKS
  switch (value.kind) {
  case JYT_INT: case JYT_FLOAT: case JYT_BOOL: case JYT_NIL:
    jyt_alloc_shard_bump(shard, JYT_SHARD_SCALAR_COPIES, 1);
    break;
  case JYT_STRING:
#ifdef JYT_VALUE_LAYOUT_COMPACT16
    if (jyt_value_str_is_inline(&value)) {
      jyt_alloc_shard_bump(shard, JYT_SHARD_SCALAR_COPIES, 1);
    } else if (jyt_string_clone_is_bump()) {
      jyt_alloc_shard_bump(shard, JYT_SHARD_RETAINS, 1);
    } else {
      jyt_alloc_shard_bump(shard, JYT_SHARD_DEEP_COPIES, 1);
      jyt_alloc_shard_bump(shard, JYT_SHARD_DEEP_COPY_BYTES, jyt_string_value_length(&value));
    }
#else
    if (jyt_str_class(&value.as.str) == JYT_STR_SHORT) {
      jyt_alloc_shard_bump(shard, JYT_SHARD_SCALAR_COPIES, 1);
    } else if (jyt_str_class(&value.as.str) != JYT_STR_BORROWED && jyt_string_clone_is_bump()) {
      jyt_alloc_shard_bump(shard, JYT_SHARD_RETAINS, 1);
    } else {
      jyt_alloc_shard_bump(shard, JYT_SHARD_DEEP_COPIES, 1);
      jyt_alloc_shard_bump(shard, JYT_SHARD_DEEP_COPY_BYTES, jyt_string_value_length(&value));
    }
#endif
    break;
  default:
    jyt_alloc_shard_bump(shard, JYT_SHARD_RETAINS, 1);
    break;
  }
#else
  (void)value;
#endif
}

JytValue jyt_value_clone(JytValue value) {
  if (jyt_scheduler_profile_enabled) {
    atomic_fetch_add_explicit(&jyt_scheduler_profile.value_clone_calls, 1, memory_order_relaxed);
    /* JYT_STRING is classified by the bump predicate, not by kind: classifying by kind alone reports a bump as a deep clone under FORCE_COPY. */
    if (value.kind == JYT_JSON || value.kind == JYT_ARRAY || (value.kind == JYT_STRING && !jyt_string_clone_is_bump())) atomic_fetch_add_explicit(&jyt_scheduler_profile.deep_value_clones, 1, memory_order_relaxed);
    else if (value.kind == JYT_STRING) atomic_fetch_add_explicit(&jyt_scheduler_profile.refcount_value_clones, 1, memory_order_relaxed);
    else if (value.kind == JYT_BYTES || value.kind == JYT_IO_HANDLE || value.kind == JYT_NATIVE_HANDLE || value.kind == JYT_CALLABLE || value.kind == JYT_ACTOR_DEFINITION) atomic_fetch_add_explicit(&jyt_scheduler_profile.refcount_value_clones, 1, memory_order_relaxed);
  }
  /* Gated by jyt_alloc_stats_enabled: jyt_value_clone runs on every dispatch field read, so an ungated fetch-add was per-request contention on one cacheline. */
  if (jyt_alloc_stats_enabled) jyt_value_clone_census(value);
  switch (value.kind) {
  case JYT_STRING:
#ifdef JYT_VALUE_LAYOUT_COMPACT16
    if (jyt_string_clone_is_bump()) { jyt_value_str_retain(&value); return value; }
    return jyt_string_from_range(jyt_string_value_data(&value), jyt_string_value_length(&value));
#else
    if (jyt_string_clone_is_bump()) return jyt_string_from_str_owned(jyt_str_to_owned(&value.as.str));
    return jyt_string_from_range(jyt_string_value_data(&value), jyt_string_value_length(&value));
#endif
  case JYT_BYTES:
#ifdef JYT_VALUE_LAYOUT_COMPACT16
    jyt_compact_bytes_retain(value.as.bytes_box);
    return value;
#else
    return jyt_bytes_from_backing(value.as.bytes_value.backing,
                                  value.as.bytes_value.backing && value.as.bytes_value.backing->base && value.as.bytes_value.data
                                    ? (size_t)(value.as.bytes_value.data - value.as.bytes_value.backing->base)
                                    : 0,
                                  value.as.bytes_value.length,
                                  1);
#endif
  case JYT_IO_HANDLE:
    if (value.as.io_handle_value) {
      atomic_fetch_add_explicit(&value.as.io_handle_value->refs, 1, memory_order_relaxed);
      if (jyt_io_kind_is_actor_governed(value.as.io_handle_value->io_kind))
        jyt_alloc_stats_add(&jyt_alloc_stats.io_governed_clones, 1);
    }
    return value;
  case JYT_CALLABLE:
  case JYT_ACTOR_DEFINITION:
    if (value.as.callable_value) atomic_fetch_add_explicit(&value.as.callable_value->refs, 1, memory_order_relaxed);
    return value;
  case JYT_INT:
    return jyt_int(value.as.int_value);
  case JYT_BIGINT:
    if (jyt_rt_bigint_ops && jyt_rt_bigint_ops->retain) jyt_rt_bigint_ops->retain(value.as.bigint_value);
    return value;
  case JYT_SECRET:
    if (jyt_rt_secret_ops && jyt_rt_secret_ops->retain) jyt_rt_secret_ops->retain(value.as.secret_value);
    return value;
  case JYT_TENSOR:
    if (jyt_rt_tensor_ops && jyt_rt_tensor_ops->retain) jyt_rt_tensor_ops->retain(value.as.tensor_value);
    return value;
  case JYT_NATIVE_HANDLE:
    if (jyt_rt_native_handle_ops && jyt_rt_native_handle_ops->retain) jyt_rt_native_handle_ops->retain(value.as.native_handle_value);
    return value;
  case JYT_FLOAT:
    return jyt_float(value.as.float_value);
  case JYT_BOOL:
    return jyt_bool(value.as.bool_value);
  case JYT_ACTOR:
    if (jyt_rt_actor_ops && jyt_rt_actor_ops->actor_value) return jyt_rt_actor_ops->actor_value(value.as.actor_value);
    return value;
  /* I5 (b): cloning a backed object/array is a refcount bump (mutators pay a uniqueness test); a NULL backing still deep-copies to a fresh object. */
  case JYT_JSON:
    if (value.as.json_value) {
      if (__atomic_load_n(&value.as.json_value->refs, __ATOMIC_RELAXED) < JYT_IMMORTAL_REFS32) {
        __atomic_fetch_add(&value.as.json_value->refs, 1u, __ATOMIC_RELAXED);
      }
      return value;
    }
    if (jyt_rt_container_ops && jyt_rt_container_ops->clone_object) {
      JytValue out = {0};
      out.kind = JYT_JSON;
      out.as.json_value = jyt_rt_container_ops->clone_object(value.as.json_value);
      return out;
    }
    return jyt_nil();
  case JYT_ARRAY:
    if (value.as.array_value) {
      if (__atomic_load_n(&value.as.array_value->refs, __ATOMIC_RELAXED) < JYT_IMMORTAL_REFS_SZ) {
        __atomic_fetch_add(&value.as.array_value->refs, 1u, __ATOMIC_RELAXED);
      }
      return value;
    }
    if (jyt_rt_container_ops && jyt_rt_container_ops->clone_array) {
      JytValue out = {0};
      out.kind = JYT_ARRAY;
      out.as.array_value = jyt_rt_container_ops->clone_array(value.as.array_value);
      return out;
    }
    return jyt_nil();
  case JYT_STOP:
    return value; /* a stop-kind value carries its payload (stop, or a supervisor child-down notice) */
  case JYT_NIL:
  default:
    return jyt_nil();
  }
}

/* jyt_value_copy_isolated lives in jyt_rt_containers.c (rt_containers). */

/* Actor-owned-IO (v1 RULED model: explicit, top-level, move-only, reject-accidental).
 *
 * Ownership is expressed STRUCTURALLY, not inferred from a raw refcount threshold:
 *   1. Io.into_actor(handle) is intercepted in the interpreter and BORROWS the source binding (no clone), so
 *      refs is exactly the count of live bindings to the atom. Sole ownership == refs==1; a genuine second
 *      live binding (alias) is refs>1 -> hard error. This test is immune to how many incidental temporaries a
 *      call wrapper introduces, because nothing is cloned before it. On success the source is ARMED in place.
 *   2. The committed crossing performs the TAKE (jyt_io_handle_commit_transfer): the single OS-resource atom
 *      (fd + SSL* + timeout + mapping) is MOVED into a fresh sole-owned struct for the receiver and the source
 *      is POISONED. A FAILED enqueue never reaches the take, so the sender keeps a valid, usable socket.
 *   3. An UNARMED governed handle reaching a crossing is REJECTED (the historical silent refcount-share bug).
 * TOP-LEVEL only: a handle nested inside a record/array is not scanned for or moved in v1. */

/* Copy the borrowed value's complete display bytes into an owned assembly. */
JYT_RT_COLD_NOINLINE static JytBuffer jyt_fail_message(JytValue value) {
  JytTextView text = jyt_text_view(&value);
  JytBuffer message; jyt_buffer_init(&message);
  jyt_buffer_append_slice(&message, text.data, text.length);
  free(text.owned);
  return message;
}

JYT_RT_COLD_NOINLINE JYT_RT_INTERNAL JytBuffer jyt_fail_at_message(JytValue value, const char *file, size_t file_length,
                                    long line, long column, const char *function, size_t function_length) {
  JytBuffer message; jyt_buffer_init(&message);
  JytTextView text = {NULL, 0, NULL};
  void *owned_slots[] = {&message, &text.owned};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "bf", 2);
  jyt_buffer_append_slice(&message, file ? file : "<unknown>", file ? file_length : sizeof("<unknown>") - 1);
  char location[64]; snprintf(location, sizeof(location), ":%ld:%ld", line, column);
  jyt_buffer_append(&message, location);
  if (function && function_length) { jyt_buffer_append(&message, " in "); jyt_buffer_append_slice(&message, function, function_length); }
  jyt_buffer_append(&message, ": ");
  text = jyt_text_view(&value);
  jyt_buffer_append_slice(&message, text.data, text.length);
  free(text.owned); text.owned = NULL;
  /* The complete malloc buffer transfers to the diagnostic caller. */
  jyt_frame_cleanup_pop(&owned_frame);
  return message;
}

JYT_RT_COLD_NOINLINE void jyt_fail(JytValue value) {
  JytBuffer message = jyt_fail_message(value);
  jyt_runtime_error_take_range(JYT_FAILURE_USER, message.data, message.length);
}

JytValue jyt_debug_fail_at_builtin(JytValue file, JytValue line, JytValue column, JytValue function_name, JytValue message) {
  void *owned_slots[] = {&file, &line, &column, &function_name, &message};
  JytFrameCleanup owned_frame;
  jyt_frame_cleanup_push(&owned_frame, owned_slots, "VVVVV", 5);
  const char *file_text = file.kind == JYT_STRING && jyt_string_value_data(&file) ? jyt_string_value_data(&file) : "<unknown>";
  size_t file_length = file.kind == JYT_STRING && jyt_string_value_data(&file) ? jyt_string_value_length(&file) : sizeof("<unknown>") - 1;
  const char *function_text = function_name.kind == JYT_STRING && jyt_string_value_data(&function_name) ? jyt_string_value_data(&function_name) : "";
  size_t function_length = function_name.kind == JYT_STRING && jyt_string_value_data(&function_name) ? jyt_string_value_length(&function_name) : 0;
  JytBuffer assembled = jyt_fail_at_message(message, file_text, file_length,
    line.kind == JYT_INT ? line.as.int_value : 0, column.kind == JYT_INT ? column.as.int_value : 0, function_text, function_length);
  jyt_owned_values_close(&owned_frame);
  jyt_runtime_error_take_range(JYT_FAILURE_USER, assembled.data, assembled.length);
  return jyt_nil();
}

/* jyt_fail_diagnostic lives in jyt_rt_containers.c (rt_containers). */

/* MIR's fail operation moves its owned box here. Assemble and release
 * it before reporting: recovery may jump instead of returning. */
JYT_RT_COLD_NOINLINE void jyt_llvm_fail_value(JytValue *value) {
  JytBuffer message = jyt_fail_message(value ? *value : jyt_nil());
  jyt_llvm_release_value_ptr(value);
  jyt_runtime_error_take_range(JYT_FAILURE_USER, message.data, message.length);
}

/* `fail` of a value the failing frame still owns: the message is built here, so no converted copy is left
 * in the frame when recovery jumps. The frame cleanup record releases the value itself. */
JYT_RT_COLD_NOINLINE void jyt_llvm_fail_borrowed_value(JytValue *value) {
  JytBuffer message = jyt_fail_message(value ? *value : jyt_nil());
  jyt_runtime_error_take_range(JYT_FAILURE_USER, message.data, message.length);
}

JYT_RT_COLD_NOINLINE JytValue *jyt_llvm_fail_arithmetic_value(JytValue *message) {
  JytBuffer buf = jyt_fail_message(message ? *message : jyt_nil());
  jyt_runtime_fail_range(JYT_FAILURE_ARITHMETIC, buf.data, buf.length);
  free(buf.data);
  return jyt_llvm_box_value(jyt_nil());
}

/* The message is copied before either the input owner or its frame can go
 * away. Keep the counted String length, including bytes after an embedded NUL.
 * Only an explicitly consumed raw operand is released by this operation. */
#if !defined(JYT_RUNTIME_NO_SIGALTSTACK) && !defined(JYT_STACK_OVERFLOW_OFF) && !defined(_WIN32)
#if (defined(__APPLE__) || defined(__GLIBC__)) && !defined(JYT_RUNTIME_NO_SIGALTSTACK)
#include <execinfo.h>
static void jyt_crash_backtrace_emit(int is_overflow) {
  static volatile sig_atomic_t in_backtrace = 0;
  if (in_backtrace) return;
  in_backtrace = 1;
  if (!is_overflow) {
    static const char header[] = "hey: fatal native crash backtrace:\n";
    ssize_t ignored = write(STDERR_FILENO, header, sizeof(header) - 1);
    (void)ignored;
  }
  void *frames[32];
  int n = backtrace(frames, 32);
  if (n > 0) backtrace_symbols_fd(frames, n, STDERR_FILENO);
}
#else
static void jyt_crash_backtrace_emit(int is_overflow) {
  (void)is_overflow;
}
#endif
#endif

/* ============================================================================
 * Core Formatting, Stream Output & Value-to-String Primitives (rt_core)
 * ============================================================================ */

JYT_RT_INTERNAL int jyt_i64_to_decimal(char *out, int64_t value) {
  static const char pairs[201] =
    "0001020304050607080910111213141516171819"
    "2021222324252627282930313233343536373839"
    "4041424344454647484950515253545556575859"
    "6061626364656667686970717273747576777879"
    "8081828384858687888990919293949596979899";
  char digits[24];
  char *p = digits + sizeof digits;
  uint64_t magnitude = value < 0 ? 0ULL - (uint64_t)value : (uint64_t)value;
  while (magnitude >= 100) {
    uint64_t rest = magnitude / 100;
    uint64_t pair = magnitude - rest * 100;
    p -= 2;
    memcpy(p, pairs + pair * 2, 2);
    magnitude = rest;
  }
  if (magnitude >= 10) {
    p -= 2;
    memcpy(p, pairs + magnitude * 2, 2);
  } else {
    *--p = (char)('0' + magnitude);
  }
  if (value < 0) *--p = '-';
  int length = (int)(digits + sizeof digits - p);
  memcpy(out, p, (size_t)length);
  out[length] = '\0';
  return length;
}

JYT_RT_INTERNAL void jyt_buffer_init(JytBuffer *buffer) {
  buffer->capacity = 128;
  buffer->length = 0;
  buffer->prefix = 0;
  buffer->data = (char *)jyt_xmalloc(buffer->capacity);
  buffer->data[0] = '\0';
}

JYT_RT_INTERNAL void jyt_buffer_reserve(JytBuffer *buffer, size_t extra) {
  if (buffer->length == SIZE_MAX || extra > SIZE_MAX - buffer->length - 1) {
    fprintf(stderr, "hey: string buffer is too large\n"); abort();
  }
  size_t needed = buffer->length + extra + 1;
  if (needed <= buffer->capacity) return;
  while (buffer->capacity < needed) {
    if (buffer->capacity > SIZE_MAX / 2) { buffer->capacity = needed; break; }
    buffer->capacity *= 2;
  }
  char *block = (char *)realloc(buffer->data - buffer->prefix, buffer->prefix + buffer->capacity);
  if (!block) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  buffer->data = block + buffer->prefix;
}

JYT_RT_INTERNAL void jyt_buffer_append_char(JytBuffer *buffer, char c) {
  jyt_buffer_reserve(buffer, 1);
  buffer->data[buffer->length++] = c;
  buffer->data[buffer->length] = '\0';
}

JYT_RT_INTERNAL void jyt_buffer_append(JytBuffer *buffer, const char *text) {
  size_t len = strlen(text);
  jyt_buffer_reserve(buffer, len);
  memcpy(buffer->data + buffer->length, text, len + 1);
  buffer->length += len;
}

JYT_RT_INTERNAL void jyt_buffer_append_slice(JytBuffer *buffer, const char *text, size_t len) {
  if (!text) len = 0;
  jyt_buffer_reserve(buffer, len);
  if (len) memcpy(buffer->data + buffer->length, text, len);
  buffer->length += len;
  buffer->data[buffer->length] = '\0';
}

JYT_RT_INTERNAL void jyt_buffer_append_json_string_range(JytBuffer *buffer, const char *text, size_t length) {
  static const char hex_digits[] = "0123456789abcdef";
  jyt_buffer_reserve(buffer, length + 2u);
  buffer->data[buffer->length++] = '"';
  const unsigned char *p = (const unsigned char *)text;
  size_t i = 0u;
  while (i < length) {
    size_t start = i;
    while (i < length && p[i] >= 32u && p[i] != '"' && p[i] != '\\') i++;
    if (i > start) {
      size_t run = i - start;
      jyt_buffer_reserve(buffer, run);
      memcpy(buffer->data + buffer->length, p + start, run);
      buffer->length += run;
    }
    if (i >= length) break;
    unsigned char c = p[i++];
    jyt_buffer_reserve(buffer, 6u);
    char *dst = buffer->data + buffer->length;
    switch (c) {
    case '"':  dst[0] = '\\'; dst[1] = '"';  buffer->length += 2u; break;
    case '\\': dst[0] = '\\'; dst[1] = '\\'; buffer->length += 2u; break;
    case '\n': dst[0] = '\\'; dst[1] = 'n';  buffer->length += 2u; break;
    case '\r': dst[0] = '\\'; dst[1] = 'r';  buffer->length += 2u; break;
    case '\t': dst[0] = '\\'; dst[1] = 't';  buffer->length += 2u; break;
    default:
      dst[0] = '\\'; dst[1] = 'u'; dst[2] = '0'; dst[3] = '0';
      dst[4] = hex_digits[(c >> 4) & 15u];
      dst[5] = hex_digits[c & 15u];
      buffer->length += 6u;
      break;
    }
  }
  jyt_buffer_reserve(buffer, 1u);
  buffer->data[buffer->length++] = '"';
  buffer->data[buffer->length] = '\0';
}

JYT_RT_INTERNAL void jyt_buffer_append_json_string(JytBuffer *buffer, const char *text) {
  jyt_buffer_append_json_string_range(buffer, text, strlen(text));
}

JYT_RT_INTERNAL void jyt_buffer_dispose(JytBuffer *buffer) {
  if (!buffer || !buffer->data) return;
  free(buffer->data - buffer->prefix);
  buffer->data = NULL;
  buffer->length = 0;
  buffer->capacity = 0;
  buffer->prefix = 0;
}

static uint64_t jyt_double_bits(double value) {
  uint64_t bits = 0;
  memcpy(&bits, &value, sizeof(bits));
  return bits;
}

static void jyt_normalize_float_exponent(char *text) {
  char *exponent = strchr(text, 'e');
  if (!exponent) exponent = strchr(text, 'E');
  if (!exponent) return;
  *exponent = 'e';
  char *source = exponent + 1;
  char *target = exponent + 1;
  if (*source == '+') source++;
  else if (*source == '-') *target++ = *source++;
  while (*source == '0' && source[1] >= '0' && source[1] <= '9') source++;
  memmove(target, source, strlen(source) + 1);
}

JYT_RT_INTERNAL int jyt_format_double_shortest(char *out, size_t out_size, double value) {
  if (!out || out_size == 0 || !isfinite(value)) return 0;
  if (value == 0.0) {
    snprintf(out, out_size, "%s0.0", signbit(value) ? "-" : "");
    return 1;
  }
  char best[128] = "";
  size_t best_length = 0;
  uint64_t expected = jyt_double_bits(value);
  for (int precision = 1; precision <= 17; precision++) {
    char candidate[128];
    snprintf(candidate, sizeof(candidate), "%.*g", precision, value);
    jyt_normalize_float_exponent(candidate);
    if (!strchr(candidate, '.') && !strchr(candidate, 'e')) {
      size_t length = strlen(candidate);
      if (length + 2 >= sizeof(candidate)) continue;
      candidate[length] = '.';
      candidate[length + 1] = '0';
      candidate[length + 2] = '\0';
    }
    char *end = NULL;
    double parsed = strtod(candidate, &end);
    if (!end || *end != '\0' || jyt_double_bits(parsed) != expected) continue;
    size_t length = strlen(candidate);
    if (best_length == 0 || length < best_length) {
      memcpy(best, candidate, length + 1);
      best_length = length;
    }
  }
  if (best_length == 0) {
    snprintf(best, sizeof(best), "%.17g", value);
    jyt_normalize_float_exponent(best);
    if (!strchr(best, '.') && !strchr(best, 'e')) strncat(best, ".0", sizeof(best) - strlen(best) - 1);
  }
  snprintf(out, out_size, "%s", best);
  return 1;
}

static int jyt_double_shortest_digits(double value, char *digits, size_t digits_size, int *decpt) {
  double magnitude = fabs(value);
  uint64_t expected = jyt_double_bits(magnitude);
  for (int precision = 0; precision <= 16; precision++) {
    char candidate[64];
    snprintf(candidate, sizeof(candidate), "%.*e", precision, magnitude);
    if (jyt_double_bits(strtod(candidate, NULL)) != expected) continue;
    char *exponent = strchr(candidate, 'e');
    size_t count = 0;
    for (char *at = candidate; at < exponent && count + 1 < digits_size; at++) {
      if (*at != '.') digits[count++] = *at;
    }
    while (count > 1 && digits[count - 1] == '0') count--;
    digits[count] = '\0';
    *decpt = atoi(exponent + 1) + 1;
    return 1;
  }
  return 0;
}

JYT_RT_INTERNAL int jyt_format_double_display(char *out, size_t out_size, double value) {
  if (!out || out_size < 32 || !isfinite(value)) return 0;
  size_t at = 0;
  if (signbit(value)) out[at++] = '-';
  if (value == 0.0) {
    memcpy(out + at, "0.0", 4);
    return 1;
  }
  char digits[32];
  int decpt = 0;
  if (!jyt_double_shortest_digits(value, digits, sizeof(digits), &decpt)) return 0;
  int count = (int)strlen(digits);
  if ((decpt > 15 && count <= decpt) || decpt <= -4) {
    snprintf(out + at, out_size - at, "%c.%se%+03d", digits[0], count > 1 ? digits + 1 : "0", decpt - 1);
    return 1;
  }
  if (decpt <= 0) {
    out[at++] = '0';
    out[at++] = '.';
    for (int zero = 0; zero < -decpt; zero++) out[at++] = '0';
    memcpy(out + at, digits, (size_t)count + 1);
    return 1;
  }
  for (int i = 0; i < decpt; i++) out[at++] = i < count ? digits[i] : '0';
  out[at++] = '.';
  if (count > decpt) {
    memcpy(out + at, digits + decpt, (size_t)(count - decpt) + 1);
  } else {
    out[at++] = '0';
    out[at] = '\0';
  }
  return 1;
}

static _Thread_local int jyt_display_rendering = 0;
JYT_RT_INTERNAL int jyt_display_rendering_active(void) { return jyt_display_rendering != 0; }

char *jyt_value_to_owned_cstr(JytValue value) {
  char buffer[128];
  switch (value.kind) {
  case JYT_STRING: {
    size_t length = jyt_string_length(&value);
    char *copy = (char *)jyt_xmalloc(length + 1);
    if (length) memcpy(copy, jyt_string_value_data(&value), length);
    copy[length] = '\0';
    return copy;
  }
  case JYT_BYTES: {
    char *hex = jyt_bytes_to_hex(jyt_bytes_value_data(&value), jyt_bytes_value_length(&value));
    size_t needed = strlen(hex) + 10;
    char *out = (char *)jyt_xmalloc(needed);
    snprintf(out, needed, "#<bytes:%s>", hex);
    free(hex);
    return out;
  }
  case JYT_IO_HANDLE: {
    const char *kind = "io";
    if (value.as.io_handle_value) {
      switch (value.as.io_handle_value->io_kind) {
      case JYT_IO_FILE: kind = "file"; break;
      case JYT_IO_MAPPING: kind = "mapping"; break;
      case JYT_IO_PIPE_READ: kind = "pipe-read"; break;
      case JYT_IO_PIPE_WRITE: kind = "pipe-write"; break;
      case JYT_IO_PROCESS: kind = "process"; break;
      case JYT_IO_SOCKET: kind = "socket"; break;
      case JYT_IO_LISTENER: kind = "listener"; break;
      case JYT_IO_UDP: kind = "udp"; break;
      case JYT_IO_CANCEL: kind = "cancel"; break;
      case JYT_IO_TLS: kind = "tls"; break;
      }
    }
    snprintf(buffer, sizeof(buffer), "#<%s:%s%s>", kind, value.as.io_handle_value && value.as.io_handle_value->path ? value.as.io_handle_value->path : "?", value.as.io_handle_value && value.as.io_handle_value->closed ? ":closed" : "");
    return jyt_strdup(buffer);
  }
  case JYT_INT:
    jyt_i64_to_decimal(buffer, value.as.int_value);
    return jyt_strdup(buffer);
  case JYT_BIGINT:
    return (jyt_rt_bigint_ops && jyt_rt_bigint_ops->to_decimal) ? jyt_rt_bigint_ops->to_decimal(value.as.bigint_value) : jyt_strdup("0");
  case JYT_FLOAT:
    if (!jyt_format_double_display(buffer, sizeof(buffer), value.as.float_value)) abort();
    return jyt_strdup(buffer);
  case JYT_BOOL:
    return jyt_strdup(value.as.bool_value ? "true" : "false");
  case JYT_ACTOR:
    snprintf(buffer, sizeof(buffer), "#<actor:%s>", (jyt_rt_actor_ops && jyt_rt_actor_ops->actor_name) ? jyt_rt_actor_ops->actor_name(value.as.actor_value) : "actor");
    return jyt_strdup(buffer);
  case JYT_CALLABLE: {
    const char *cname = (value.as.callable_value && value.as.callable_value->name) ? value.as.callable_value->name : "fn";
    long carity = value.as.callable_value ? value.as.callable_value->arity : 0;
    snprintf(buffer, sizeof(buffer), "#<callable:%s/%ld>", cname, carity);
    return jyt_strdup(buffer);
  }
  case JYT_ACTOR_DEFINITION: {
    const char *cname = (value.as.callable_value && value.as.callable_value->name) ? value.as.callable_value->name : "actor";
    long carity = value.as.callable_value ? value.as.callable_value->arity : 0;
    snprintf(buffer, sizeof(buffer), "#<actor-definition:%s/%ld>", cname, carity);
    return jyt_strdup(buffer);
  }
  case JYT_JSON:
  case JYT_ARRAY: {
    int previous_display = jyt_display_rendering;
    int contained = jyt_thread_errors.recovery != NULL;
    JytRuntimeRecovery recovery;
    if (contained) {
      jyt_runtime_owner_recovery_push(&recovery);
      if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
        jyt_runtime_recovery_pop(&recovery, 1);
        jyt_display_rendering = previous_display;
        jyt_runtime_recovery_resume_outer();
        return jyt_strdup("nil");
      }
    }
    jyt_display_rendering = previous_display + 1;
    char *text = (jyt_rt_container_ops && jyt_rt_container_ops->json_owned_text) ? jyt_rt_container_ops->json_owned_text(value) : jyt_strdup("{}");
    jyt_display_rendering = previous_display;
    if (contained) jyt_runtime_owner_recovery_pop(&recovery);
    return text;
  }
  case JYT_SECRET:
    return jyt_strdup("[secret]");
  case JYT_TENSOR:
    return (jyt_rt_tensor_ops && jyt_rt_tensor_ops->to_cstr) ? jyt_rt_tensor_ops->to_cstr(value.as.tensor_value) : jyt_strdup("#<tensor>");
  case JYT_NATIVE_HANDLE:
    return (jyt_rt_native_handle_ops && jyt_rt_native_handle_ops->to_cstr) ? jyt_rt_native_handle_ops->to_cstr(value.as.native_handle_value) : jyt_strdup("#<native_handle>");
  case JYT_STOP:
    return jyt_strdup("#<stop>");
  case JYT_NIL:
  default:
    return jyt_strdup("nil");
  }
}

JYT_RT_INTERNAL char *jyt_llvm_value_to_string_cstr_raw(JytValue *value) {
  JytValue viewed = value ? *value : jyt_nil();
  if (!jyt_cstr_value_require(viewed, "String C-string ABI")) return NULL;
  return jyt_value_to_owned_cstr(viewed);
}

JYT_RT_INTERNAL void jyt_write_text_to_stream(FILE *stream, const char *text, size_t length, int newline, pthread_mutex_t *mutex) {
  pthread_mutex_lock(mutex);
  if (stream == stderr) jyt_stdout_flush_before_diagnostic();
  if (length) fwrite(text, 1, length, stream);
  if (newline) fputc('\n', stream);
  fflush(stream);
  pthread_mutex_unlock(mutex);
}

void jyt_says(JytValue value) {
  JytTextView text = jyt_text_view(&value);
  jyt_write_text_to_stream(stdout, text.data, text.length, 1, &jyt_stdout_mutex);
  free(text.owned);
}

void jyt_print(JytValue value) {
  JytTextView text = jyt_text_view(&value);
  jyt_write_text_to_stream(stdout, text.data, text.length, 0, &jyt_stdout_mutex);
  free(text.owned);
}

void jyt_warn(JytValue value) {
  JytTextView text = jyt_text_view(&value);
  jyt_write_text_to_stream(stderr, text.data, text.length, 1, &jyt_stdout_mutex);
  free(text.owned);
}

void jyt_llvm_says_value(JytValue *value) {
  jyt_says(value ? *value : jyt_nil());
}

void jyt_llvm_print_value(JytValue *value) {
  jyt_print(value ? *value : jyt_nil());
}

void jyt_llvm_warn_value(JytValue *value) {
  jyt_warn(value ? *value : jyt_nil());
}

JytValue *jyt_llvm_nil_value(void) {
  return jyt_llvm_box_value(jyt_nil());
}

