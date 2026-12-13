// SPDX-License-Identifier: Apache-2.0
#include "jyt_rt_internal.h"
#if !defined(_WIN32)
#include <sys/un.h>
#endif


static JytValue jyt_web_response_value(long status, const char *content_type, const char *body) {
  JytValue headers = jyt_json_empty_object();
  if (content_type && *content_type) headers = jyt_json_put_key(headers, "content-type", jyt_string(content_type));
  JytValue response = jyt_json_empty_object();
  response = jyt_json_put_key(response, "kind", jyt_string("web_response"));
  response = jyt_json_put_key(response, "status", jyt_int(status));
  response = jyt_json_put_key(response, "headers", headers);
  response = jyt_json_put_key(response, "body", jyt_string(body ? body : ""));
  return response;
}

static JytValue jyt_web_error_response_value(long status, const char *error) {
  char json[512];
  snprintf(json, sizeof(json), "{\"error\":\"%s\"}", error ? error : "error");
  return jyt_web_response_value(status, "application/json", json);
}

/* ---------------------------------------------------------------------------------------------
 * The handler watchdog. While Web.serve runs, a runtime thread looks at what each serving thread
 * is running and logs a handler busy past the threshold (JYT_WEB_WATCHDOG_MS, 1000 by default,
 * 0 for none): once past it, again at each doubling, and once more when the handler ends. It only
 * reports; it never stops the handler. Compiled code pays nothing; a dispatch pays one relaxed load
 * when no watchdog runs, and a clock read and a label copy while one does.
 * --------------------------------------------------------------------------------------------- */
#define JYT_WEB_WATCHDOG_DEFAULT_MS 1000ULL

typedef struct JytWebWatchSlot {
  /* `claimed` and `thread_id` are protected by `mutex`. On the request hotpath, the owning
   * worker updates `seq`, `label_words`, `reported`, and `started_ns` with C11 atomics (zero
   * mutex locks, zero snprintf) so the watchdog thread can inspect them lock-free and TSan-cleanly. */
  pthread_mutex_t mutex;
  _Atomic uint64_t seq;               /* even = stable, odd = writer updating label_words */
  _Atomic unsigned long long started_ns; /* 0 while the thread runs no watched handler */
  _Atomic unsigned int reported;      /* thresholds logged for the current handler */
  int claimed;                        /* owned by a live thread */
  unsigned long long thread_id;
  _Atomic uint64_t label_words[16];   /* 128 bytes NUL-terminated label in atomic 64-bit words */
  size_t last_label_len;              /* writer-only cache to skip redundant label copies */
  char last_label_copy[128];
  struct JytWebWatchSlot *next;       /* slots are never freed; a dead thread's slot is reused */
} JytWebWatchSlot;

static _Atomic(JytWebWatchSlot *) jyt_web_watch_slots = NULL;
static _Atomic unsigned long long jyt_web_watch_threshold_ns = 0; /* 0: no watchdog is running */
static _Atomic int jyt_web_watch_stop = 0;
static _Thread_local JytWebWatchSlot *jyt_web_watch_mine = NULL;
static pthread_key_t jyt_web_watch_key;
static pthread_once_t jyt_web_watch_key_once = PTHREAD_ONCE_INIT;

static void jyt_web_watch_write_label(JytWebWatchSlot *slot, const char *p1, size_t n1, const char *p2, size_t n2) {
  char tmp[128];
  size_t cap = sizeof(tmp) - 1u;
  size_t len = 0u;
  if (p1 && n1 > 0u) {
    size_t c1 = n1 < cap ? n1 : cap;
    memcpy(tmp, p1, c1);
    len = c1;
  }
  if (p2) {
    if (len < cap) tmp[len++] = ' ';
    if (n2 > 0u && len < cap) {
      size_t c2 = n2 < (cap - len) ? n2 : (cap - len);
      memcpy(tmp + len, p2, c2);
      len += c2;
    }
  }
  tmp[len] = '\0';
  size_t nwords = (len + 8u) / 8u;
  if (nwords > 16u) nwords = 16u;
  for (size_t i = 0u; i < nwords; i++) {
    uint64_t w = 0u;
    size_t off = i * 8u;
    size_t rem = (len + 1u) > off ? ((len + 1u) - off) : 0u;
    if (rem > 8u) rem = 8u;
    if (rem > 0u) memcpy(&w, tmp + off, rem);
    atomic_store_explicit(&slot->label_words[i], w, memory_order_relaxed);
  }
}

static void jyt_web_watch_read_label(const JytWebWatchSlot *slot, char out[128]) {
  for (size_t i = 0u; i < 16u; i++) {
    uint64_t w = atomic_load_explicit(&slot->label_words[i], memory_order_relaxed);
    memcpy(out + i * 8u, &w, 8u);
  }
  out[127] = '\0';
}

static void jyt_web_watch_release_slot(void *slot) {
  JytWebWatchSlot *s = (JytWebWatchSlot *)slot;
  pthread_mutex_lock(&s->mutex);
  atomic_store_explicit(&s->started_ns, 0, memory_order_release);
  s->last_label_len = 0u;
  s->claimed = 0;
  pthread_mutex_unlock(&s->mutex);
}

static void jyt_web_watch_key_init(void) {
  (void)pthread_key_create(&jyt_web_watch_key, jyt_web_watch_release_slot);
}

/* The operating system's number for the calling thread, as ps, top and debuggers show it. */
static unsigned long long jyt_thread_os_id(void) {
#if defined(__APPLE__)
  uint64_t id = 0;
  (void)pthread_threadid_np(NULL, &id);
  return (unsigned long long)id;
#elif defined(__linux__)
  return (unsigned long long)syscall(SYS_gettid);
#else
  return (unsigned long long)(uintptr_t)pthread_self();
#endif
}

static JytWebWatchSlot *jyt_web_watch_slot_for_thread(void) {
  if (jyt_web_watch_mine) return jyt_web_watch_mine;
  pthread_once(&jyt_web_watch_key_once, jyt_web_watch_key_init);
  JytWebWatchSlot *slot = atomic_load_explicit(&jyt_web_watch_slots, memory_order_acquire);
  for (; slot; slot = slot->next) {
    pthread_mutex_lock(&slot->mutex);
    if (!slot->claimed) {
      slot->claimed = 1;
      slot->thread_id = jyt_thread_os_id();
      pthread_mutex_unlock(&slot->mutex);
      break;
    }
    pthread_mutex_unlock(&slot->mutex);
  }
  if (!slot) {
    slot = (JytWebWatchSlot *)calloc(1, sizeof(JytWebWatchSlot));
    if (!slot) return NULL;
    if (pthread_mutex_init(&slot->mutex, NULL) != 0) { free(slot); return NULL; }
    /* Private until the release-publication below. */
    slot->claimed = 1;
    slot->thread_id = jyt_thread_os_id();
    JytWebWatchSlot *head = atomic_load_explicit(&jyt_web_watch_slots, memory_order_relaxed);
    do { slot->next = head; } while (!atomic_compare_exchange_weak_explicit(&jyt_web_watch_slots, &head, slot, memory_order_release, memory_order_relaxed));
  }
  (void)pthread_setspecific(jyt_web_watch_key, slot);
  jyt_web_watch_mine = slot;
  return slot;
}

static _Thread_local unsigned long long jyt_web_batch_now_ns = 0;

/* `route` is borrowed; only its method and path (or combined label string) are read, and only while a watchdog runs. */
static JytWebWatchSlot *jyt_web_watch_begin_at(JytValue route, unsigned long long now_ns) {
  if (atomic_load_explicit(&jyt_web_watch_threshold_ns, memory_order_relaxed) == 0) return NULL;
  if (route.kind == JYT_STRING) {
    JytWebWatchSlot *slot = jyt_web_watch_slot_for_thread();
    if (!slot) return NULL;
    if (atomic_load_explicit(&slot->started_ns, memory_order_relaxed) != 0) return NULL;
    const char *ldata = jyt_string_value_data(&route);
    size_t llen = jyt_string_value_length(&route);
    size_t clen = llen < sizeof(slot->last_label_copy) ? llen : sizeof(slot->last_label_copy);
    if (__builtin_expect(clen > 0u && clen == slot->last_label_len &&
                         memcmp(slot->last_label_copy, ldata, clen) == 0, 1)) {
      atomic_store_explicit(&slot->reported, 0u, memory_order_relaxed);
      atomic_store_explicit(&slot->started_ns, now_ns ? now_ns : jyt_now_ns(), memory_order_release);
      return slot;
    }
    uint64_t s = atomic_load_explicit(&slot->seq, memory_order_relaxed);
    atomic_store_explicit(&slot->seq, s + 1u, memory_order_release);
    jyt_web_watch_write_label(slot, ldata, llen, NULL, 0u);
    if (clen > 0u) memcpy(slot->last_label_copy, ldata, clen);
    slot->last_label_len = clen;
    atomic_store_explicit(&slot->reported, 0u, memory_order_relaxed);
    atomic_store_explicit(&slot->started_ns, now_ns ? now_ns : jyt_now_ns(), memory_order_release);
    atomic_store_explicit(&slot->seq, s + 2u, memory_order_release);
    return slot;
  }
  char method_scratch[13]; int method_valid;
  const char *method = jyt_web_borrow_string_key(route, "method", method_scratch, &method_valid);
  char path_scratch[13]; int path_valid;
  const char *path = jyt_web_borrow_string_key(route, "path", path_scratch, &path_valid);
  if (!method_valid || !path_valid) return NULL;
  JytWebWatchSlot *slot = jyt_web_watch_slot_for_thread();
  if (!slot) return NULL;
  if (atomic_load_explicit(&slot->started_ns, memory_order_relaxed) != 0) return NULL;
  uint64_t s = atomic_load_explicit(&slot->seq, memory_order_relaxed);
  atomic_store_explicit(&slot->seq, s + 1u, memory_order_release);
  jyt_web_watch_write_label(slot, method ? method : "", method ? strlen(method) : 0u,
                            path ? path : "", path ? strlen(path) : 0u);
  slot->last_label_len = 0u;
  atomic_store_explicit(&slot->reported, 0u, memory_order_relaxed);
  atomic_store_explicit(&slot->started_ns, now_ns ? now_ns : jyt_now_ns(), memory_order_release);
  atomic_store_explicit(&slot->seq, s + 2u, memory_order_release);
  return slot;
}

static JytWebWatchSlot *jyt_web_watch_begin(JytValue route) {
  return jyt_web_watch_begin_at(route, 0);
}

static void jyt_web_watch_seconds(char *out, size_t cap, unsigned long long ns) {
  snprintf(out, cap, "%.3g", (double)ns / 1e9);
}

static void jyt_web_watch_end(JytWebWatchSlot *slot) {
  if (!slot) return;
  unsigned long long started = atomic_exchange_explicit(&slot->started_ns, 0, memory_order_acq_rel);
  if (__builtin_expect(atomic_load_explicit(&slot->reported, memory_order_acquire) == 0u, 1)) return;
  if (started == 0) return;
  char label[128];
  pthread_mutex_lock(&slot->mutex);
  unsigned long long thread_id = slot->thread_id;
  jyt_web_watch_read_label(slot, label);
  pthread_mutex_unlock(&slot->mutex);
  unsigned long long elapsed = jyt_now_ns() - started;
  char seconds[32];
  jyt_web_watch_seconds(seconds, sizeof(seconds), elapsed);
  fprintf(stderr, "hey: web watchdog: handler on %s finished after %s s (thread %llu)\n", label, seconds, thread_id);
  fflush(stderr);
}

static void *jyt_web_watchdog_main(void *arg) {
  (void)arg;
  unsigned long long threshold = atomic_load_explicit(&jyt_web_watch_threshold_ns, memory_order_relaxed);
  unsigned long long tick = threshold / 4;
  if (tick < 10000000ULL) tick = 10000000ULL;
  if (tick > 250000000ULL) tick = 250000000ULL;
  while (!atomic_load_explicit(&jyt_web_watch_stop, memory_order_acquire)) {
    struct timespec req = { (time_t)(tick / 1000000000ULL), (long)(tick % 1000000000ULL) };
    while (nanosleep(&req, &req) == -1 && errno == EINTR) { }
    unsigned long long now = jyt_now_ns();
    for (JytWebWatchSlot *slot = atomic_load_explicit(&jyt_web_watch_slots, memory_order_acquire); slot; slot = slot->next) {
      uint64_t s1 = atomic_load_explicit(&slot->seq, memory_order_acquire);
      if (s1 & 1u) continue;
      unsigned long long started = atomic_load_explicit(&slot->started_ns, memory_order_acquire);
      unsigned int reported = atomic_load_explicit(&slot->reported, memory_order_relaxed);
      if (started == 0 || now <= started || reported >= 20u) continue;
      unsigned long long limit = threshold << reported;
      if (now - started <= limit) continue;
      char label[128];
      jyt_web_watch_read_label(slot, label);
      uint64_t s2 = atomic_load_explicit(&slot->seq, memory_order_acquire);
      if (s1 != s2) continue;
      pthread_mutex_lock(&slot->mutex);
      if (atomic_load_explicit(&slot->started_ns, memory_order_acquire) != started ||
          atomic_load_explicit(&slot->seq, memory_order_acquire) != s1) {
        pthread_mutex_unlock(&slot->mutex);
        continue;
      }
      unsigned long long thread_id = slot->thread_id;
      atomic_store_explicit(&slot->reported, reported + 1u, memory_order_release);
      pthread_mutex_unlock(&slot->mutex);
      char seconds[32];
      jyt_web_watch_seconds(seconds, sizeof(seconds), limit);
      fprintf(stderr, "hey: web watchdog: handler on %s busy for more than %s s (thread %llu)\n", label, seconds, thread_id);
      fflush(stderr);
    }
  }
  return NULL;
}

/* Starts the watchdog for one Web.serve; returns 0 when it is off or another serve already runs one. */
static int jyt_web_watchdog_start(pthread_t *thread) {
  unsigned long long ms = JYT_WEB_WATCHDOG_DEFAULT_MS;
  const char *env = getenv("JYT_WEB_WATCHDOG_MS");
  if (env && *env) {
    char *end = NULL;
    long long parsed = strtoll(env, &end, 10);
    if (end && *end == '\0' && parsed >= 0) ms = (unsigned long long)parsed;
    else fprintf(stderr, "hey: JYT_WEB_WATCHDOG_MS=%s is not a whole number of milliseconds; using %llu\n", env, ms);
  }
  if (ms == 0) return 0;
  unsigned long long expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&jyt_web_watch_threshold_ns, &expected, ms * 1000000ULL, memory_order_acq_rel, memory_order_relaxed)) return 0;
  atomic_store_explicit(&jyt_web_watch_stop, 0, memory_order_release);
  if (pthread_create(thread, NULL, jyt_web_watchdog_main, NULL) != 0) {
    atomic_store_explicit(&jyt_web_watch_threshold_ns, 0, memory_order_release);
    return 0;
  }
  return 1;
}

static void jyt_web_watchdog_stop(pthread_t thread) {
  atomic_store_explicit(&jyt_web_watch_stop, 1, memory_order_release);
  pthread_join(thread, NULL);
  atomic_store_explicit(&jyt_web_watch_threshold_ns, 0, memory_order_release);
}

#define JYT_WEB_REQUEST_BUDGET_DEFAULT_MS 30000L
static _Thread_local long jyt_web_current_request_budget_ms = -1;

static unsigned long long jyt_web_resolve_request_budget_ns(void) {
  if (jyt_web_current_request_budget_ms >= 0) {
    return (unsigned long long)jyt_web_current_request_budget_ms * 1000000ULL;
  }
  const char *env = getenv("JYT_WEB_REQUEST_TIMEOUT_MS");
  if (env && *env) {
    char *end = NULL;
    long parsed = strtol(env, &end, 10);
    if (end && *end == '\0' && parsed >= 0) return (unsigned long long)parsed * 1000000ULL;
  }
  return (unsigned long long)JYT_WEB_REQUEST_BUDGET_DEFAULT_MS * 1000000ULL;
}

/* One route handler (`route` is its route value) or one custom middleware (`route` nil, `name` its
 * name), run as its own unit of work. The request is borrowed, as by any JytWebHandlerFn, so the
 * caller releases it on both paths. Declared in jyt_runtime.h. */
JytValue jyt_web_call_contained(JytWebHandlerFn handler, const char *name, JytValue callable, JytValue request, int *ok,
                                JytValue route, int *failed) {
  /* Read after the jump, so volatile (the setjmp rule); `route` is read through its address, which keeps it in memory. */
  JytWebWatchSlot *volatile watch = route.kind == JYT_NIL ? NULL : jyt_web_watch_begin(route);
  const JytValue *volatile route_ref = &route;
  const char *volatile label_name = name;
  int *volatile failed_out = failed;
  unsigned long long budget_ns = jyt_web_resolve_request_budget_ns();
  void *volatile deadline = budget_ns ? jyt_unit_deadline_begin(budget_ns) : NULL;
  JytRuntimeRecovery recovery;
  jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    jyt_unit_deadline_end(deadline);
    jyt_web_watch_end(watch);
    int timed_out = (jyt_unit_failed_reason == JYT_UNIT_REASON_TIMEOUT);
    if (timed_out) jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
    if (failed_out) *failed_out = 1;
    if (jyt_runtime_error_silence_depth == 0) {
      const char *why = timed_out ? "exceeded request budget" : "stopped by a runtime error";
      if (route_ref->kind == JYT_NIL) {
        fprintf(stderr, "hey: web middleware %s %s; answering 500\n", label_name ? label_name : "", why);
      } else if (route_ref->kind == JYT_STRING) {
        fprintf(stderr, "hey: web handler on %.*s %s; answering 500\n",
                (int)jyt_string_value_length(route_ref), jyt_string_value_data(route_ref), why);
      } else {
        char method_scratch[13]; int method_valid;
        const char *method = jyt_web_report_string_key(*route_ref, "method", method_scratch, &method_valid);
        char path_scratch[13]; int path_valid;
        const char *path = jyt_web_report_string_key(*route_ref, "path", path_scratch, &path_valid);
        if (method_valid && path_valid)
          fprintf(stderr, "hey: web handler on %s %s %s; answering 500\n", method ? method : "", path ? path : "", why);
        else
          fprintf(stderr, "hey: web handler %s; answering 500\n", why);
      }
      fflush(stderr);
    }
    return jyt_web_error_response_value(500, timed_out ? "request_timeout" : "server_error");
  }
  JytValue response = handler(name ? name : "", callable, request, ok);
  jyt_runtime_recovery_pop(&recovery, 0);
  jyt_unit_deadline_end(deadline);
  jyt_web_watch_end(watch);
  return response;
}

JYT_RT_INTERNAL JytValue *jyt_llvm_box_value(JytValue value);
JYT_RT_INTERNAL JytValue jyt_runtime_take_boxed_value(JytValue *boxed, JytValue fallback);

static int jyt_web_compiled_callable_accepts(const JytValue *callable, long arity) {
  return callable && callable->kind == JYT_CALLABLE && callable->as.callable_value &&
    callable->as.callable_value->entry && jyt_callable_arity(*callable) == arity;
}

static JytValue jyt_web_compiled_callable_adapter(const char *name, JytValue callable, JytValue request, int *ok) {
  (void)name;
  if (!jyt_web_compiled_callable_accepts(&callable, 1)) {
    if (ok) *ok = 0;
    return jyt_web_error_response_value(500, "invalid_handler");
  }
  JytValue *req_box = jyt_llvm_box_value(jyt_value_clone(request));
  JytValue *argv[] = {req_box};
  JytValue *boxed = jyt_rt_callable_invoke_owned_argv(&callable, argv, 1);
  if (!boxed || boxed->kind == JYT_NIL) {
    if (boxed) jyt_llvm_release_value_ptr(boxed);
    if (ok) *ok = 0;
    return jyt_web_error_response_value(500, "invalid_handler_result");
  }
  if (ok) *ok = 1;
  return jyt_runtime_take_boxed_value(boxed, jyt_nil());
}

JytValue jyt_web_raw_string_borrowed(JytValue raw) {
  if (raw.kind == JYT_STRING) return jyt_value_clone(raw);
  if (raw.kind == JYT_BYTES)
    return jyt_string_from_range(jyt_bytes_value_data(&raw) ? (const char *)jyt_bytes_value_data(&raw) : "", jyt_bytes_value_length(&raw));
  return jyt_string("");
}

JytValue jyt_web_call_contained_with_handler(JytWebHandlerFn handler, JytValue callable, JytValue request,
                                             JytValue route, JytValue mw_name, JytValue silence) {
  static const char *const jyt_web_contained_keys[3] = {"ok", "failed", "response"};
  char *name_owned = (mw_name.kind == JYT_STRING && jyt_string_value_length(&mw_name) > 0)
                     ? jyt_value_to_owned_cstr(mw_name) : NULL;
  const char *label = (name_owned && *name_owned) ? name_owned : (callable.kind == JYT_CALLABLE ? jyt_callable_name(callable) : "");
  int do_silence = silence.kind == JYT_BOOL && silence.as.bool_value;
  int before_errors = jyt_runtime_error_count();
  if (do_silence) jyt_runtime_error_silence_push();
  int ok = 1, failed = 0;
  JytValue resp = jyt_web_call_contained(handler, label ? label : "", callable, request, &ok, route, &failed);
  if (do_silence) jyt_runtime_error_silence_pop();
  if (failed || jyt_runtime_error_count() != before_errors) {
    ok = 0;
    failed = 1;
    if (do_silence) jyt_runtime_clear_error();
  }
  if ((!ok || resp.kind == JYT_NIL) && resp.kind == JYT_NIL) {
    ok = 0;
    resp = jyt_web_error_response_value(500, failed ? "server_error" : "invalid_handler");
  }
  free(name_owned);
  JytJsonObject *out = jyt_json_shaped_new(jyt_web_contained_keys, 3);
  JytValue *vals = jyt_json_shaped_values(out);
  vals[0] = jyt_bool(ok != 0);
  vals[1] = jyt_bool(failed != 0);
  vals[2] = jyt_value_for_storage(resp);
  return jyt_json_value_take(out);
}
JytValue jyt_web_call_contained_borrowed(JytValue callable, JytValue request, JytValue route, JytValue mw_name, JytValue silence) {
  return jyt_web_call_contained_with_handler(jyt_web_compiled_callable_adapter, callable, request, route, mw_name, silence);
}

static JytValue jyt_web_call_route_direct(JytValue *callable_ptr, JytValue *request_ptr, JytValue *route_ptr, int recover_on) {
  JytValue callable = callable_ptr ? *callable_ptr : jyt_nil();
  JytValue route = route_ptr ? *route_ptr : jyt_nil();
  if (!jyt_web_compiled_callable_accepts(&callable, 1)) {
    return jyt_web_error_response_value(500, recover_on ? "server_error" : "invalid_handler");
  }
  int before_errors = jyt_runtime_error_count();
  if (recover_on) jyt_runtime_error_silence_push();
  unsigned long long now_ns = jyt_web_batch_now_ns;
  jyt_web_batch_now_ns = 0;
  unsigned long long budget_ns = jyt_web_resolve_request_budget_ns();
  int need_watch = (route.kind != JYT_NIL) &&
                   (atomic_load_explicit(&jyt_web_watch_threshold_ns, memory_order_relaxed) != 0);
  if (!now_ns && (need_watch || budget_ns)) now_ns = jyt_now_ns();
  JytWebWatchSlot *volatile watch = need_watch ? jyt_web_watch_begin_at(route, now_ns) : NULL;
  const JytValue *volatile route_ref = &route;
  void *volatile deadline = budget_ns ? jyt_unit_deadline_begin_at(budget_ns, now_ns) : NULL;
  JytRuntimeRecovery recovery;
  jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    jyt_unit_deadline_end(deadline);
    jyt_web_watch_end(watch);
    int timed_out = (jyt_unit_failed_reason == JYT_UNIT_REASON_TIMEOUT);
    if (timed_out) jyt_unit_failed_reason = JYT_UNIT_REASON_NONE;
    if (recover_on) {
      jyt_runtime_error_silence_pop();
      jyt_runtime_clear_error();
      return jyt_web_error_response_value(500, "server_error");
    }
    if (jyt_runtime_error_silence_depth == 0) {
      const char *why = timed_out ? "exceeded request budget" : "stopped by a runtime error";
      if (route_ref->kind == JYT_STRING) {
        fprintf(stderr, "hey: web handler on %.*s %s; answering 500\n",
                (int)jyt_string_value_length(route_ref), jyt_string_value_data(route_ref), why);
      } else {
        fprintf(stderr, "hey: web handler %s; answering 500\n", why);
      }
      fflush(stderr);
    }
    return jyt_web_error_response_value(500, timed_out ? "request_timeout" : "server_error");
  }
  JytValue *req_box = request_ptr ? jyt_llvm_box_retain(request_ptr) : jyt_llvm_box_value(jyt_nil());
  JytValue *argv[] = {req_box};
  JytValue *boxed = jyt_rt_callable_invoke_owned_argv(&callable, argv, 1);
  jyt_runtime_recovery_pop(&recovery, 0);
  jyt_unit_deadline_end(deadline);
  jyt_web_watch_end(watch);
  if (recover_on) jyt_runtime_error_silence_pop();
  int had_err = (jyt_runtime_error_count() != before_errors);
  if (had_err && recover_on) jyt_runtime_clear_error();
  if (!boxed || boxed->kind == JYT_NIL) {
    if (boxed) jyt_llvm_release_value_ptr(boxed);
    return jyt_web_error_response_value(500, recover_on ? "server_error" : (had_err ? "server_error" : "invalid_handler_result"));
  }
  JytValue response = jyt_runtime_take_boxed_value(boxed, jyt_nil());
  if (had_err && recover_on) {
    jyt_value_release(response);
    return jyt_web_error_response_value(500, "server_error");
  }
  return response;
}

JytValue *jyt_llvm_web_call_route_value(JytValue *callable, JytValue *request, JytValue *route, JytValue *recover_on) {
  int rec = recover_on && recover_on->kind == JYT_BOOL && recover_on->as.bool_value;
  return jyt_llvm_box_value(jyt_web_call_route_direct(callable, request, route, rec));
}

/* Single-pass parameterized route matcher + param extractor: zero allocations on mismatch. */
JytValue *jyt_llvm_web_match_extract_params_value(JytValue *pattern_v, JytValue *path_v) {
  if (!pattern_v || ((uintptr_t)pattern_v & 1u) != 0u || pattern_v->kind != JYT_STRING ||
      !path_v || ((uintptr_t)path_v & 1u) != 0u || path_v->kind != JYT_STRING) {
    return jyt_llvm_box_value(jyt_nil());
  }
  const char *pat = jyt_string_value_data(pattern_v);
  size_t plen = jyt_string_value_length(pattern_v);
  const char *path = jyt_string_value_data(path_v);
  size_t rlen = jyt_string_value_length(path_v);
  if (!pat) pat = "";
  if (!path) path = "";

  if (!memchr(pat, ':', plen)) {
    if (plen == rlen && (plen == 0u || memcmp(pat, path, plen) == 0)) {
      return jyt_llvm_box_value(jyt_json_value_take(jyt_json_object_new()));
    }
    return jyt_llvm_box_value(jyt_nil());
  }

  typedef struct {
    const char *k;
    size_t kl;
    const char *v;
    size_t vl;
  } JytWebParamSlice;
  JytWebParamSlice stack_caps[16];
  JytWebParamSlice *caps = stack_caps;
  size_t cap_count = 0u;
  size_t cap_limit = 16u;

  size_t pp = 0u;
  size_t rp = 0u;
  int matched = 0;

  for (;;) {
    size_t ps = pp;
    if (ps < plen && pat[ps] == '/') ps++;
    size_t pe = ps;
    while (pe < plen && pat[pe] != '/') pe++;
    size_t psl = pe - ps;
    int p_has = (psl > 0u) || (pe < plen && pat[pe] == '/');
    size_t p_next = (pe < plen && pat[pe] == '/') ? (pe + 1u) : pe;

    size_t rs = rp;
    if (rs < rlen && path[rs] == '/') rs++;
    size_t re = rs;
    while (re < rlen && path[re] != '/') re++;
    size_t rsl = re - rs;
    int r_has = (rsl > 0u) || (re < rlen && path[re] == '/');
    size_t r_next = (re < rlen && path[re] == '/') ? (re + 1u) : re;

    if (!p_has && !r_has) {
      matched = 1;
      break;
    }
    if (p_has != r_has) {
      matched = 0;
      break;
    }
    if (psl > 0u && pat[ps] == ':') {
      if (rsl == 0u) {
        matched = 0;
        break;
      }
      if (psl > 1u) {
        if (cap_count == cap_limit) {
          size_t new_lim = cap_limit * 2u;
          JytWebParamSlice *nc = (JytWebParamSlice *)jyt_xmalloc(new_lim * sizeof(JytWebParamSlice));
          memcpy(nc, caps, cap_count * sizeof(JytWebParamSlice));
          if (caps != stack_caps) free(caps);
          caps = nc;
          cap_limit = new_lim;
        }
        caps[cap_count].k = pat + ps + 1u;
        caps[cap_count].kl = psl - 1u;
        caps[cap_count].v = path + rs;
        caps[cap_count].vl = rsl;
        cap_count++;
      }
    } else {
      if (psl != rsl || (psl > 0u && memcmp(pat + ps, path + rs, psl) != 0)) {
        matched = 0;
        break;
      }
    }
    pp = p_next;
    rp = r_next;
    if (pp >= plen && rp >= rlen) {
      matched = 1;
      break;
    }
  }

  if (!matched) {
    if (caps != stack_caps) free(caps);
    return jyt_llvm_box_value(jyt_nil());
  }

  JytJsonObject *obj = jyt_json_object_new();
  for (size_t i = 0u; i < cap_count; i++) {
    jyt_json_object_set_take_range(obj, caps[i].k, caps[i].kl, jyt_string_from_range(caps[i].v, caps[i].vl));
  }
  if (caps != stack_caps) free(caps);
  return jyt_llvm_box_value(jyt_json_value_take(obj));
}

static JytValue jyt_web_compiled_serve_invoker(JytValue dispatch_fn, JytValue *armed, JytValue *raw, JytValue *peer) {
  if (dispatch_fn.kind != JYT_CALLABLE || !dispatch_fn.as.callable_value || !dispatch_fn.as.callable_value->entry)
    return jyt_nil();
  JytValue raw_taken = raw ? *raw : jyt_nil();
  if (raw) *raw = jyt_nil();
  JytValue peer_taken = peer ? *peer : jyt_nil();
  if (peer) *peer = jyt_nil();
  JytValue *argv[] = {
    jyt_llvm_box_value(armed ? jyt_value_clone(*armed) : jyt_nil()),
    jyt_llvm_box_value(raw_taken),
    jyt_llvm_box_value(peer_taken),
  };
  JytValue *boxed = jyt_rt_callable_invoke_owned_argv(&dispatch_fn, argv, 3);
  return jyt_runtime_take_boxed_value(boxed, jyt_nil());
}

/* Each hook is its own unit of work. Run it on the serving owner with no pool lock held. */
static int jyt_web_call_resource_hook(JytValue callable, const JytValue *resource, JytValue *opened) {
  JytRuntimeRecovery recovery;
  jyt_runtime_recovery_push(&recovery);
  if (JYT_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    jyt_runtime_recovery_pop(&recovery, 1);
    return 0;
  }
  JytValue *argv[] = {resource ? jyt_llvm_box_value(jyt_value_clone(*resource)) : NULL};
  JytValue *boxed = jyt_rt_callable_invoke_owned_argv(&callable, argv, resource != NULL);
  jyt_runtime_recovery_pop(&recovery, 0);
  JytValue result = jyt_runtime_take_boxed_value(boxed, jyt_nil());
  const JytValue *kind = jyt_web_borrow_key_ref(result, "kind");
  const JytValue *ok = jyt_web_borrow_key_ref(result, "ok");
  const JytValue *value = jyt_web_borrow_key_ref(result, "value");
  int success = kind && kind->kind == JYT_STRING && jyt_string_value_length(kind) == 6 &&
    memcmp(jyt_string_value_data(kind), "result", 6) == 0 &&
    ok && ok->kind == JYT_BOOL && ok->as.bool_value && value;
  if (success && opened) *opened = jyt_value_clone(*value);
  jyt_value_release(result);
  return success;
}

JytValue *jyt_llvm_web_raw_string_value(JytValue *raw) {
  return jyt_llvm_box_value(jyt_web_raw_string_borrowed(raw ? *raw : jyt_nil()));
}

static inline int jyt_web_is_token_byte(unsigned char b) {
  if ((b >= 'a' && b <= 'z') || (b >= 'A' && b <= 'Z') || (b >= '0' && b <= '9')) return 1;
  switch (b) {
    case '-': case '_': case '.': case '!': case '#': case '$': case '%': case '&':
    case '\'': case '*': case '+': case '^': case '`': case '|': case '~':
      return 1;
    default:
      return 0;
  }
}

static inline int jyt_web_is_space_byte(unsigned char b) {
  return b == 32 || (b >= 9 && b <= 13);
}

static inline int jyt_web_scan_hdr_name(const unsigned char *p, size_t start, size_t stop) {
  if (start >= stop) return -1;
  int has_upper = 0;
  int bad_tok = 0;
  for (size_t i = start; i < stop; i++) {
    unsigned char b = p[i];
    if (b == 0) return -2;
    if (b >= 'A' && b <= 'Z') has_upper = 1;
    else if (!jyt_web_is_token_byte(b)) bad_tok = 1;
  }
  if (bad_tok) return -3;
  return has_upper ? 1 : 0;
}

static const char *jyt_web_hdr_name_err(int code) {
  if (code == -2) return "HTTP header name: embedded NUL cannot cross a C-string boundary";
  if (code == -1) return "HTTP header name must be a nonempty token";
  return "HTTP header name contains an invalid token byte";
}

static const char *jyt_web_hdr_val_err(const unsigned char *p, size_t start, size_t stop) {
  int bad_ctl = 0;
  for (size_t i = start; i < stop; i++) {
    unsigned char b = p[i];
    if (b == 0) return "HTTP header value: embedded NUL cannot cross a C-string boundary";
    if ((b < 32 && b != 9) || b == 127) bad_ctl = 1;
  }
  return bad_ctl ? "HTTP header value contains an invalid control byte" : NULL;
}

static const char *jyt_web_path_err(const unsigned char *p, size_t start, size_t stop) {
  int bad_ctl = 0;
  for (size_t i = start; i < stop; i++) {
    unsigned char b = p[i];
    if (b == 0) return "HTTP request path: embedded NUL cannot cross a C-string boundary";
    if (b <= 32 || b == 127) bad_ctl = 1;
  }
  return bad_ctl ? "HTTP request path contains an invalid control byte" : NULL;
}

static JytValue jyt_web_parse_raw_err(const char *msg) {
  static const char *const res_keys[3] = {"ok", "error", "request"};
  JytJsonObject *out = jyt_json_shaped_new_uninit(res_keys, 3u);
  JytValue *f = jyt_json_shaped_values(out);
  f[0] = jyt_bool(0);
  f[1] = jyt_string(msg);
  f[2] = jyt_nil();
  return jyt_json_value_take(out);
}

static inline JytValue jyt_web_str_from_slice(const unsigned char *p, size_t len) {
  if (len == 0) return jyt_string_from_str_owned(jyt_str_empty());
  if (len <= JYT_STR_INLINE_MAX) {
    JytStr s = jyt_str_empty();
    s.length = (uint32_t)len;
    memcpy(s.bytes, p, len);
    return jyt_string_from_str_owned(s);
  }
  return jyt_string_from_range((const char *)p, len);
}

static size_t jyt_web_find_crlf_range(const unsigned char *p, size_t start, size_t stop) {
  size_t i = start;
  while (i + 1 < stop) {
    const unsigned char *cr = (const unsigned char *)memchr(p + i, '\r', stop - 1 - i);
    if (!cr) return stop;
    size_t pos = (size_t)(cr - p);
    if (p[pos + 1] == '\n') return pos;
    i = pos + 1;
  }
  return stop;
}

static size_t jyt_web_find_head_end(const unsigned char *p, size_t n) {
  size_t i = 0;
  while (i + 3 < n) {
    const unsigned char *cr = (const unsigned char *)memchr(p + i, '\r', n - 3 - i);
    if (!cr) return n;
    size_t pos = (size_t)(cr - p);
    if (p[pos + 1] == '\n' && p[pos + 2] == '\r' && p[pos + 3] == '\n') return pos;
    i = pos + 1;
  }
  return n;
}

enum {
  JYT_WEB_CHUNK_INCOMPLETE = 0,
  JYT_WEB_CHUNK_COMPLETE = 1,
  JYT_WEB_CHUNK_BAD = 2,
  JYT_WEB_CHUNK_TOO_LARGE = 3
};

/* RFC 9112 §7.1 chunked transfer-coding scanner & optional decoder.
 * Validates hex chunk-size, optional ;chunk-ext, exact CRLF framing, terminating 0-chunk,
 * and optional RFC 9112 §7.1.2 trailer-section. Enforces max_bytes ceiling on framed request size. */
static int jyt_web_chunked_scan(const unsigned char *buf, size_t len, size_t body_start,
                                size_t max_bytes, size_t *request_len_out,
                                unsigned char *decode_out, size_t *decoded_len_out) {
  size_t pos = body_start;
  size_t decoded = 0;
  for (;;) {
    /* Find CRLF ending chunk-size line; reject bare CR or bare LF. */
    size_t crlf = pos;
    int found_crlf = 0;
    while (crlf < len) {
      unsigned char c = buf[crlf];
      if (c == '\r') {
        if (crlf + 1 >= len) {
          return (len > max_bytes) ? JYT_WEB_CHUNK_TOO_LARGE : JYT_WEB_CHUNK_INCOMPLETE;
        }
        if (buf[crlf + 1] != '\n') return JYT_WEB_CHUNK_BAD;
        found_crlf = 1;
        break;
      }
      if (c == '\n') return JYT_WEB_CHUNK_BAD;
      crlf++;
    }
    if (!found_crlf) {
      return (len > max_bytes) ? JYT_WEB_CHUNK_TOO_LARGE : JYT_WEB_CHUNK_INCOMPLETE;
    }
    if (crlf + 2 > max_bytes) return JYT_WEB_CHUNK_TOO_LARGE;
    /* Parse 1+ ASCII hex digits (no leading whitespace or sign). */
    size_t p = pos;
    unsigned long long chunk_size = 0;
    int digits = 0;
    int huge = 0;
    while (p < crlf) {
      unsigned char c = buf[p];
      unsigned int d;
      if (c >= '0' && c <= '9') d = (unsigned int)(c - '0');
      else if (c >= 'a' && c <= 'f') d = (unsigned int)(c - 'a' + 10);
      else if (c >= 'A' && c <= 'F') d = (unsigned int)(c - 'A' + 10);
      else break;
      digits = 1;
      if (chunk_size > (unsigned long long)max_bytes) huge = 1;
      else chunk_size = (chunk_size << 4) | d;
      p++;
    }
    if (!digits) return JYT_WEB_CHUNK_BAD;
    /* Optional BWS before chunk-ext ';', then chunk-ext until CRLF (no NUL/CTL except HTAB). */
    while (p < crlf && (buf[p] == ' ' || buf[p] == '\t')) p++;
    if (p < crlf) {
      if (buf[p] != ';') return JYT_WEB_CHUNK_BAD;
      for (size_t e = p; e < crlf; e++) {
        unsigned char c = buf[e];
        if ((c < 0x20 && c != '\t') || c == 0x7f) return JYT_WEB_CHUNK_BAD;
      }
    }
    pos = crlf + 2;
    if (chunk_size == 0) {
      /* RFC 9112 §7.1.2 trailer-section: zero or more field-lines followed by CRLF. */
      for (;;) {
        if (pos >= len) {
          return (len > max_bytes) ? JYT_WEB_CHUNK_TOO_LARGE : JYT_WEB_CHUNK_INCOMPLETE;
        }
        if (buf[pos] == '\r') {
          if (pos + 1 >= len) {
            return (len > max_bytes) ? JYT_WEB_CHUNK_TOO_LARGE : JYT_WEB_CHUNK_INCOMPLETE;
          }
          if (buf[pos + 1] != '\n') return JYT_WEB_CHUNK_BAD;
          pos += 2;
          if (pos > max_bytes) return JYT_WEB_CHUNK_TOO_LARGE;
          if (request_len_out) *request_len_out = pos;
          if (decoded_len_out) *decoded_len_out = decoded;
          return JYT_WEB_CHUNK_COMPLETE;
        }
        if (buf[pos] == '\n') return JYT_WEB_CHUNK_BAD;
        size_t tcrlf = pos;
        int tfound = 0;
        while (tcrlf < len) {
          unsigned char c = buf[tcrlf];
          if (c == '\r') {
            if (tcrlf + 1 >= len) {
              return (len > max_bytes) ? JYT_WEB_CHUNK_TOO_LARGE : JYT_WEB_CHUNK_INCOMPLETE;
            }
            if (buf[tcrlf + 1] != '\n') return JYT_WEB_CHUNK_BAD;
            tfound = 1;
            break;
          }
          if (c == '\n') return JYT_WEB_CHUNK_BAD;
          tcrlf++;
        }
        if (!tfound) {
          return (len > max_bytes) ? JYT_WEB_CHUNK_TOO_LARGE : JYT_WEB_CHUNK_INCOMPLETE;
        }
        if (tcrlf + 2 > max_bytes) return JYT_WEB_CHUNK_TOO_LARGE;
        const unsigned char *colon = (const unsigned char *)memchr(buf + pos, ':', tcrlf - pos);
        if (!colon) return JYT_WEB_CHUNK_BAD;
        size_t colon_off = (size_t)(colon - buf);
        if (jyt_web_scan_hdr_name(buf, pos, colon_off) < 0) return JYT_WEB_CHUNK_BAD;
        if (jyt_web_hdr_val_err(buf, colon_off + 1u, tcrlf) != NULL) return JYT_WEB_CHUNK_BAD;
        pos = tcrlf + 2;
      }
    }
    if (huge || chunk_size > (unsigned long long)(max_bytes - pos) ||
        (max_bytes - pos - (size_t)chunk_size) < 2u) {
      return JYT_WEB_CHUNK_TOO_LARGE;
    }
    size_t csz = (size_t)chunk_size;
    if (len < pos + csz + 2u) return JYT_WEB_CHUNK_INCOMPLETE;
    if (buf[pos + csz] != '\r' || buf[pos + csz + 1u] != '\n') return JYT_WEB_CHUNK_BAD;
    if (decode_out) memcpy(decode_out + decoded, buf + pos, csz);
    decoded += csz;
    pos += csz + 2u;
  }
}

/* Interned permanent HTTP method/path/header SDS strings + immortal empty object for zero-alloc parsing. */
enum {
  JYT_WEB_HDR_HOST = 0,
  JYT_WEB_HDR_USER_AGENT,
  JYT_WEB_HDR_ACCEPT,
  JYT_WEB_HDR_CONNECTION,
  JYT_WEB_HDR_CONTENT_TYPE,
  JYT_WEB_HDR_CONTENT_LENGTH,
  JYT_WEB_HDR_ACCEPT_ENCODING,
  JYT_WEB_HDR_ACCEPT_LANGUAGE,
  JYT_WEB_HDR_CACHE_CONTROL,
  JYT_WEB_HDR_AUTHORIZATION,
  JYT_WEB_HDR_COOKIE,
  JYT_WEB_HDR_REFERER,
  JYT_WEB_HDR_ORIGIN,
  JYT_WEB_HDR_X_REQUEST_ID,
  JYT_WEB_HDR_X_FORWARDED_FOR,
  JYT_WEB_HDR_X_FORWARDED_PROTO,
  JYT_WEB_HDR_TRANSFER_ENCODING,
  JYT_WEB_HDR_EXPECT,
  JYT_WEB_HDR_IF_NONE_MATCH,
  JYT_WEB_HDR_IF_MODIFIED_SINCE,
  JYT_WEB_HDR_RANGE,
  JYT_WEB_HDR_PRAGMA,
  JYT_WEB_HDR_TE,
  JYT_WEB_HDR_UPGRADE,
  JYT_WEB_HDR_COUNT
};

static const char *const jyt_web_common_hdr_names[JYT_WEB_HDR_COUNT] = {
  "host", "user-agent", "accept", "connection", "content-type", "content-length",
  "accept-encoding", "accept-language", "cache-control", "authorization", "cookie",
  "referer", "origin", "x-request-id", "x-forwarded-for", "x-forwarded-proto",
  "transfer-encoding", "expect", "if-none-match", "if-modified-since", "range",
  "pragma", "te", "upgrade"
};

enum {
  JYT_WEB_METH_GET = 0,
  JYT_WEB_METH_POST,
  JYT_WEB_METH_PUT,
  JYT_WEB_METH_DELETE,
  JYT_WEB_METH_PATCH,
  JYT_WEB_METH_HEAD,
  JYT_WEB_METH_OPTIONS,
  JYT_WEB_METH_COUNT
};

static const char *const jyt_web_common_methods[JYT_WEB_METH_COUNT] = {
  "GET", "POST", "PUT", "DELETE", "PATCH", "HEAD", "OPTIONS"
};

static pthread_once_t jyt_web_intern_once = PTHREAD_ONCE_INIT;
static char *jyt_web_hdr_sds[JYT_WEB_HDR_COUNT];
static char *jyt_web_meth_sds[JYT_WEB_METH_COUNT];
static JytJsonObject jyt_web_empty_object = {
  .refs = JYT_IMMORTAL_REFS32,
  .count = 0,
  .capacity = 0,
  .shape_id = 0,
  .entries = NULL,
  .index = NULL,
  .keys_borrowed = 0,
  .in_region = 0
};

static char *jyt_web_make_immortal_sds(const char *literal) {
  size_t len = strlen(literal);
  size_t total = sizeof(JytStringBacking) + len + 1u;
  JytStringBacking *b = (JytStringBacking *)malloc(total);
  if (!b) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  atomic_init(&b->refs, JYT_STR_IMMORTAL_REFS);
  char *data = (char *)(b + 1);
  memcpy(data, literal, len + 1u);
  b->base = data;
  b->length = len;
  b->cap_origin = 0;
  jyt_string_backing_set(b, len, JYT_STRING_ORIGIN_INLINE);
  return data;
}

static void jyt_web_intern_init(void) {
  for (int i = 0; i < JYT_WEB_HDR_COUNT; i++) {
    jyt_web_hdr_sds[i] = jyt_web_make_immortal_sds(jyt_web_common_hdr_names[i]);
  }
  for (int i = 0; i < JYT_WEB_METH_COUNT; i++) {
    jyt_web_meth_sds[i] = jyt_web_make_immortal_sds(jyt_web_common_methods[i]);
  }
}

static inline char *jyt_web_match_common_hdr(const unsigned char *p, size_t len) {
  const char *s = (const char *)p;
  switch (len) {
    case 2:
      if (jyt_ascii_strncasecmp(s, "te", 2) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_TE];
      break;
    case 4:
      if (jyt_ascii_strncasecmp(s, "host", 4) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_HOST];
      break;
    case 5:
      if (jyt_ascii_strncasecmp(s, "range", 5) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_RANGE];
      break;
    case 6:
      if (jyt_ascii_strncasecmp(s, "accept", 6) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_ACCEPT];
      if (jyt_ascii_strncasecmp(s, "cookie", 6) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_COOKIE];
      if (jyt_ascii_strncasecmp(s, "origin", 6) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_ORIGIN];
      if (jyt_ascii_strncasecmp(s, "expect", 6) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_EXPECT];
      if (jyt_ascii_strncasecmp(s, "pragma", 6) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_PRAGMA];
      break;
    case 7:
      if (jyt_ascii_strncasecmp(s, "referer", 7) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_REFERER];
      if (jyt_ascii_strncasecmp(s, "upgrade", 7) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_UPGRADE];
      break;
    case 10:
      if (jyt_ascii_strncasecmp(s, "connection", 10) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_CONNECTION];
      if (jyt_ascii_strncasecmp(s, "user-agent", 10) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_USER_AGENT];
      break;
    case 12:
      if (jyt_ascii_strncasecmp(s, "content-type", 12) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_CONTENT_TYPE];
      if (jyt_ascii_strncasecmp(s, "x-request-id", 12) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_X_REQUEST_ID];
      break;
    case 13:
      if (jyt_ascii_strncasecmp(s, "authorization", 13) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_AUTHORIZATION];
      if (jyt_ascii_strncasecmp(s, "cache-control", 13) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_CACHE_CONTROL];
      if (jyt_ascii_strncasecmp(s, "if-none-match", 13) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_IF_NONE_MATCH];
      break;
    case 14:
      if (jyt_ascii_strncasecmp(s, "content-length", 14) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_CONTENT_LENGTH];
      break;
    case 15:
      if (jyt_ascii_strncasecmp(s, "accept-encoding", 15) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_ACCEPT_ENCODING];
      if (jyt_ascii_strncasecmp(s, "accept-language", 15) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_ACCEPT_LANGUAGE];
      if (jyt_ascii_strncasecmp(s, "x-forwarded-for", 15) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_X_FORWARDED_FOR];
      break;
    case 17:
      if (jyt_ascii_strncasecmp(s, "transfer-encoding", 17) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_TRANSFER_ENCODING];
      if (jyt_ascii_strncasecmp(s, "x-forwarded-proto", 17) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_X_FORWARDED_PROTO];
      if (jyt_ascii_strncasecmp(s, "if-modified-since", 17) == 0) return jyt_web_hdr_sds[JYT_WEB_HDR_IF_MODIFIED_SINCE];
      break;
    default:
      break;
  }
  return NULL;
}

static inline JytValue jyt_web_method_value(const unsigned char *p, size_t len) {
  if (len == 3u && memcmp(p, "GET", 3) == 0) return jyt_sds_value(jyt_web_meth_sds[JYT_WEB_METH_GET]);
  if (len == 4u && memcmp(p, "POST", 4) == 0) return jyt_sds_value(jyt_web_meth_sds[JYT_WEB_METH_POST]);
  if (len == 3u && memcmp(p, "PUT", 3) == 0) return jyt_sds_value(jyt_web_meth_sds[JYT_WEB_METH_PUT]);
  if (len == 6u && memcmp(p, "DELETE", 6) == 0) return jyt_sds_value(jyt_web_meth_sds[JYT_WEB_METH_DELETE]);
  if (len == 5u && memcmp(p, "PATCH", 5) == 0) return jyt_sds_value(jyt_web_meth_sds[JYT_WEB_METH_PATCH]);
  if (len == 4u && memcmp(p, "HEAD", 4) == 0) return jyt_sds_value(jyt_web_meth_sds[JYT_WEB_METH_HEAD]);
  if (len == 7u && memcmp(p, "OPTIONS", 7) == 0) return jyt_sds_value(jyt_web_meth_sds[JYT_WEB_METH_OPTIONS]);
  return jyt_web_str_from_slice(p, len);
}

/* Direct zero-copy raw HTTP request parser: reads straight from socket buffer or Hey String,
 * interns common methods/headers, shares immortal empty query/params objects, and slots
 * remote_addr / worker_resource directly into a single shaped record (zero map unshaping). */
static JytValue jyt_web_parse_raw_buf(const unsigned char *p, size_t n,
                                      const char *peer_str, size_t peer_len,
                                      const JytValue *worker_resource,
                                      const char **err_out) {
  static const char *const req_keys_8[8] = {"method", "target", "path", "query", "query_string", "headers", "body", "params"};
  static const char *const req_keys_9_peer[9] = {"method", "target", "path", "query", "query_string", "headers", "body", "params", "remote_addr"};
  static const char *const req_keys_9_res[9] = {"method", "target", "path", "query", "query_string", "headers", "body", "params", "worker_resource"};
  static const char *const req_keys_10[10] = {"method", "target", "path", "query", "query_string", "headers", "body", "params", "remote_addr", "worker_resource"};
  pthread_once(&jyt_web_intern_once, jyt_web_intern_init);
  if (err_out) *err_out = NULL;
  if (!p) { p = (const unsigned char *)""; n = 0; }

  size_t head_end = jyt_web_find_head_end(p, n);
  size_t head_len = head_end;
  size_t body_start = (head_end < n) ? (head_end + 4u) : n;
  size_t line_len = jyt_web_find_crlf_range(p, 0, head_len);

  const unsigned char *method_p = (const unsigned char *)"GET";
  size_t method_len = 3;
  const unsigned char *target_p = (const unsigned char *)"/";
  size_t target_len = 1;
  const unsigned char *sp1 = (const unsigned char *)memchr(p, ' ', line_len);
  if (sp1) {
    size_t sp1_off = (size_t)(sp1 - p);
    int mscan = jyt_web_scan_hdr_name(p, 0, sp1_off);
    if (mscan < 0) {
      if (err_out) *err_out = jyt_web_hdr_name_err(mscan);
      return jyt_nil();
    }
    method_p = p;
    method_len = sp1_off;
    const unsigned char *sp2 = (const unsigned char *)memchr(p + sp1_off + 1u, ' ', line_len - sp1_off - 1u);
    if (sp2) {
      target_p = p + sp1_off + 1u;
      target_len = (size_t)(sp2 - target_p);
    }
  }

  const unsigned char *qmark = (const unsigned char *)memchr(target_p, '?', target_len);
  size_t path_len = qmark ? (size_t)(qmark - target_p) : target_len;
  const unsigned char *query_p = qmark ? (qmark + 1u) : (const unsigned char *)"";
  size_t query_len = qmark ? (target_len - path_len - 1u) : 0u;
  const char *perr = jyt_web_path_err(target_p, 0, path_len);
  if (perr) {
    if (err_out) *err_out = perr;
    return jyt_nil();
  }

  JytJsonObject *headers = jyt_json_object_new();
  int is_chunked = 0;
  size_t pos = (line_len < head_len) ? (line_len + 2u) : head_len;
  while (pos < head_len) {
    size_t end_pos = jyt_web_find_crlf_range(p, pos, head_len);
    const unsigned char *colon = (const unsigned char *)memchr(p + pos, ':', end_pos - pos);
    if (!colon) {
      jyt_json_object_release(headers);
      if (err_out) *err_out = "HTTP header is missing a colon";
      return jyt_nil();
    }
    size_t colon_off = (size_t)(colon - p);
    int nscan = jyt_web_scan_hdr_name(p, pos, colon_off);
    if (nscan < 0) {
      jyt_json_object_release(headers);
      if (err_out) *err_out = jyt_web_hdr_name_err(nscan);
      return jyt_nil();
    }
    size_t vs = colon_off + 1u;
    size_t ve = end_pos;
    const char *verr = jyt_web_hdr_val_err(p, vs, ve);
    if (verr) {
      jyt_json_object_release(headers);
      if (err_out) *err_out = verr;
      return jyt_nil();
    }
    while (vs < ve && jyt_web_is_space_byte(p[vs])) vs++;
    while (ve > vs && jyt_web_is_space_byte(p[ve - 1u])) ve--;
    size_t hlen = colon_off - pos;
    char *common_sds = jyt_web_match_common_hdr(p + pos, hlen);
    if (common_sds == jyt_web_hdr_sds[JYT_WEB_HDR_TRANSFER_ENCODING] &&
        (ve - vs) == 7u && jyt_ascii_strncasecmp((const char *)(p + vs), "chunked", 7) == 0) {
      is_chunked = 1;
    }
    JytValue hval = jyt_web_str_from_slice(p + vs, ve - vs);
    if (common_sds) {
      jyt_json_object_set_take_sds(headers, common_sds, hval);
    } else if (nscan == 1) {
      char lbuf[256];
      char *dst = (hlen <= sizeof(lbuf)) ? lbuf : (char *)jyt_xmalloc(hlen);
      for (size_t i = 0; i < hlen; i++) {
        unsigned char c = p[pos + i];
        dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c;
      }
      jyt_json_object_set_take_range(headers, dst, hlen, hval);
      if (dst != lbuf) free(dst);
    } else {
      jyt_json_object_set_take_range(headers, (const char *)(p + pos), hlen, hval);
    }
    pos = (end_pos < head_len) ? (end_pos + 2u) : head_len;
  }

  JytJsonObject *query_obj = &jyt_web_empty_object;
  if (query_len > 0) {
    query_obj = jyt_json_object_new();
    size_t qs = 0;
    while (qs < query_len) {
      const unsigned char *amp = (const unsigned char *)memchr(query_p + qs, '&', query_len - qs);
      size_t pe = amp ? (size_t)(amp - query_p) : query_len;
      size_t plen = pe - qs;
      if (plen > 0) {
        const unsigned char *eq = (const unsigned char *)memchr(query_p + qs, '=', plen);
        if (!eq) {
          jyt_json_object_set_take_range(query_obj, (const char *)(query_p + qs), plen,
                                         jyt_string_from_str_owned(jyt_str_empty()));
        } else {
          size_t klen = (size_t)(eq - (query_p + qs));
          jyt_json_object_set_take_range(query_obj, (const char *)(query_p + qs), klen,
                                         jyt_web_str_from_slice(eq + 1u, pe - (qs + klen + 1u)));
        }
      }
      qs = amp ? (pe + 1u) : query_len;
    }
  }

  JytValue body_val = jyt_string_from_str_owned(jyt_str_empty());
  if (is_chunked && n > body_start) {
    size_t raw_body_len = n - body_start;
    unsigned char *dec = (unsigned char *)jyt_xmalloc(raw_body_len > 0 ? raw_body_len : 1u);
    size_t req_end = 0;
    size_t dec_len = 0;
    int cst = jyt_web_chunked_scan(p, n, body_start, n + 1u, &req_end, dec, &dec_len);
    if (cst != JYT_WEB_CHUNK_COMPLETE) {
      free(dec);
      jyt_json_object_release(query_obj);
      jyt_json_object_release(headers);
      if (err_out) *err_out = "malformed chunked request body";
      return jyt_nil();
    }
    body_val = jyt_web_str_from_slice(dec, dec_len);
    free(dec);
  } else if (n > body_start) {
    body_val = jyt_web_str_from_slice(p + body_start, n - body_start);
  }

  int has_peer = peer_str && peer_len > 0u;
  int has_res = worker_resource != NULL;
  JytJsonObject *req;
  if (has_peer && has_res) req = jyt_json_shaped_new_uninit(req_keys_10, 10u);
  else if (has_peer) req = jyt_json_shaped_new_uninit(req_keys_9_peer, 9u);
  else if (has_res) req = jyt_json_shaped_new_uninit(req_keys_9_res, 9u);
  else req = jyt_json_shaped_new_uninit(req_keys_8, 8u);
  JytValue *rf = jyt_json_shaped_values(req);
  rf[0] = jyt_web_method_value(method_p, method_len);
  JytValue path_val = jyt_web_str_from_slice(target_p, path_len);
  if (qmark) {
    rf[1] = jyt_web_str_from_slice(target_p, target_len);
    rf[2] = path_val;
  } else {
    rf[1] = jyt_value_clone(path_val);
    rf[2] = path_val;
  }
  rf[3] = jyt_json_value_take(query_obj);
  rf[4] = query_len > 0 ? jyt_web_str_from_slice(query_p, query_len) : jyt_string_from_str_owned(jyt_str_empty());
  rf[5] = jyt_json_value_take(headers);
  rf[6] = body_val;
  rf[7] = jyt_json_value_take(&jyt_web_empty_object);
  if (has_peer && has_res) {
    rf[8] = jyt_string_from_range(peer_str, peer_len);
    rf[9] = jyt_value_for_storage(jyt_value_clone(*worker_resource));
  } else if (has_peer) {
    rf[8] = jyt_string_from_range(peer_str, peer_len);
  } else if (has_res) {
    rf[8] = jyt_value_for_storage(jyt_value_clone(*worker_resource));
  }
  return jyt_json_value_take(req);
}

JytValue *jyt_llvm_web_parse_raw_checked_value(JytValue *raw_in, JytValue *peer_in) {
  static const char *const res_keys[3] = {"ok", "error", "request"};
  JytValue owned_raw = jyt_nil();
  const unsigned char *p = NULL;
  size_t n = 0;
  if (raw_in && raw_in->kind == JYT_STRING) {
    p = (const unsigned char *)jyt_string_value_data(raw_in);
    n = jyt_string_value_length(raw_in);
  } else {
    owned_raw = jyt_web_raw_string_borrowed(raw_in ? *raw_in : jyt_nil());
    if (owned_raw.kind == JYT_STRING) {
      p = (const unsigned char *)jyt_string_value_data(&owned_raw);
      n = jyt_string_value_length(&owned_raw);
    }
  }
  const char *peer_str = NULL;
  size_t peer_len = 0u;
  if (peer_in && peer_in->kind == JYT_STRING) {
    peer_str = jyt_string_value_data(peer_in);
    peer_len = jyt_string_value_length(peer_in);
  }
  const char *err = NULL;
  JytValue req = jyt_web_parse_raw_buf(p, n, peer_str, peer_len, NULL, &err);
  jyt_value_release(owned_raw);
  if (req.kind == JYT_NIL) {
    return jyt_llvm_box_value(jyt_web_parse_raw_err(err ? err : "invalid HTTP request"));
  }
  JytJsonObject *res = jyt_json_shaped_new_uninit(res_keys, 3u);
  JytValue *outf = jyt_json_shaped_values(res);
  outf[0] = jyt_bool(1);
  outf[1] = jyt_string_from_str_owned(jyt_str_empty());
  outf[2] = req;
  return jyt_llvm_box_value(jyt_json_value_take(res));
}

JytValue *jyt_llvm_web_call_contained_value(JytValue *callable, JytValue *request, JytValue *route, JytValue *mw_name, JytValue *silence) {
  return jyt_llvm_box_value(jyt_web_call_contained_borrowed(
    callable ? *callable : jyt_nil(),
    request ? *request : jyt_nil(),
    route ? *route : jyt_nil(),
    mw_name ? *mw_name : jyt_nil(),
    silence ? *silence : jyt_bool(0)));
}
typedef struct {
  int listen_fd;                 /* shared-listener case; per-worker case uses JytWebWorkerArg.listen_fd */
  int close_listener;
  JytValue dispatch_fn;
  JytValue armed;
  JytWebServeDispatchFn invoker;
  const JytValue *resource_open;
  const JytValue *resource_close;
  long max_requests;
  long read_timeout_ms;
  long request_timeout_ms;
  long keepalive_idle_ms;        /* max idle wait for the next request on a kept-alive connection */
  int keepalive_enabled;         /* HTTP/1.1 keep-alive request loop active (stage c) */
  /* Counters are lock-free relaxed atomics: a shared mutex or RMW on the request path measured ~61% throughput loss. */
  _Atomic long accepted;
  _Atomic long completed;
  _Atomic long failed;
  _Atomic long shed_rejected;    /* connections refused 503 by the stage-(d) shed */
  /* Worker liveness for the stage-(d) self-log: touched exactly twice per worker (entry/exit), never on the request path. */
  _Atomic long workers_live;
  long workers_total;
  /* Connection-pool instruments, touched once per connection (not per request); `workers_live` counts acceptor threads, which no longer serve. */
  _Atomic long conns_live;         /* connections currently inside jyt_web_serve_connection */
  _Atomic long conn_threads;       /* pool threads alive (created, not yet retired) */
  _Atomic long conn_threads_peak;  /* high-water mark of conn_threads */
  _Atomic long conn_rejected;      /* 503 refusals at the connection or readiness handler limit */
  long conn_cap;                   /* bounded-pool capacity actually in force */
  struct JytWebConnPool *conn_pool;
  int capture_peer;
  int dispatch_takes_parsed;
  int date_header;
  int is_unix;
  size_t max_request_bytes;
} JytWebServeState;

/* Per-worker argument: each worker may own a distinct SO_REUSEPORT listener fd, which removes the single-listener thundering herd. */
typedef struct {
  JytWebServeState *state;
  int listen_fd;
} JytWebWorkerArg;

/* Stage-(d) longevity, INFINITE serves only (max_requests < 0): monitor thread, shed watermark relative to the governing limit, async-signal-safe fatal handlers. */

#define JYT_WEB_DIAG_SLOT_MAX 384
#define JYT_WEB_MB (1024ULL * 1024ULL)

/* Fixed diagnostics path, written once at startup before any handler can run, then only read. */
static char jyt_web_diag_path[512];
static char jyt_web_bound_unix_path[128];

static void jyt_web_unlink_bound_unix(void) {
#if !defined(_WIN32)
  if (jyt_web_bound_unix_path[0]) {
    (void)unlink(jyt_web_bound_unix_path);
    jyt_web_bound_unix_path[0] = '\0';
  }
#endif
}

/* Double-buffered crash line: the monitor formats into the inactive slot and release-stores the index; handlers acquire-load and write() that slot verbatim. */
static char jyt_web_diag_slot[2][JYT_WEB_DIAG_SLOT_MAX];
static size_t jyt_web_diag_slot_len[2] = {0, 0};
static _Atomic int jyt_web_diag_active = -1;   /* -1 until the first sample */

/* Shed watermark. SINGLE-WRITER: only the monitor thread stores here. */
static _Atomic long jyt_web_shed_active = 0;   /* 0 = admit, 1 = shedding */

/* Async-signal-safe strlen substitute: POSIX does not list strlen itself as async-signal-safe. */
static size_t jyt_web_asig_strlen(const char *s) {
  size_t n = 0;
  while (s && s[n]) n++;
  return n;
}

/* Emit the pre-formatted diagnostic to one fd using raw write() only. */
static void jyt_web_diag_emit_fd(int fd, const char *cause) {
  static const char pre[] = "\nhey: web-runtime FATAL: ";
  static const char mid[] = "\nhey: last-known state: ";
  static const char none[] = "(monitor produced no sample yet)\n";
  ssize_t ignored;
  ignored = write(fd, pre, sizeof(pre) - 1);
  ignored = write(fd, cause, jyt_web_asig_strlen(cause));
  ignored = write(fd, mid, sizeof(mid) - 1);
  int slot = atomic_load_explicit(&jyt_web_diag_active, memory_order_acquire);
  if (slot == 0 || slot == 1) ignored = write(fd, jyt_web_diag_slot[slot], jyt_web_diag_slot_len[slot]);
  else ignored = write(fd, none, sizeof(none) - 1);
  (void)ignored;
}

/* Writes the diagnostic to stderr AND the fixed file; async-signal-safe (write/open/close only, errno saved and restored by the caller). */
static void jyt_web_diag_emit_all(const char *cause) {
  jyt_web_diag_emit_fd(STDERR_FILENO, cause);
  if (jyt_web_diag_path[0]) {
    int fd = open(jyt_web_diag_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) { jyt_web_diag_emit_fd(fd, cause); close(fd); }
  }
}

static void jyt_web_fatal_handler(int sig) {
  int saved_errno = errno;
  /* Cause strings must stay compile-time literals: formatting a live value here would break async-signal-safety. */
  const char *cause;
  switch (sig) {
    case SIGSEGV: cause = "SIGSEGV (invalid memory reference)"; break;
    case SIGBUS:  cause = "SIGBUS (bus error / bad alignment)"; break;
    case SIGABRT: cause = "SIGABRT (abort)"; break;
    case SIGILL:  cause = "SIGILL (illegal instruction)"; break;
    case SIGFPE:  cause = "SIGFPE (arithmetic exception)"; break;
    case SIGTERM: cause = "SIGTERM (external termination: operator, supervisor, or OS memory pressure)"; break;
    case SIGINT:  cause = "SIGINT (interrupt)"; break;
    default:      cause = "unexpected signal"; break;
  }
  jyt_web_diag_emit_all(cause);
  jyt_web_unlink_bound_unix();
  errno = saved_errno;
  /* SA_RESETHAND already restored SIG_DFL for this signal, so the re-raise really terminates -- the diagnostic must never make a fatal signal survivable. */
  raise(sig);
}

JYT_RT_INTERNAL void jyt_web_install_fatal_handlers(void) {
  static int installed = 0;
  if (installed) return;
  installed = 1;
#if !defined(JYT_RUNTIME_NO_SIGALTSTACK)
  /* Dedicated signal stack so a SIGSEGV from stack overflow can still be reported. */
  char *altstack = (char *)malloc(128 * 1024);
  if (altstack) {
    stack_t ss;
    ss.ss_sp = altstack;
    ss.ss_size = 128 * 1024;
    ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL) != 0) free(altstack);
  }
#else
  /* tvOS/watchOS: sigaltstack is __TVOS_PROHIBITED (a compile error), so only the alt stack is skipped -- stack-overflow SIGSEGV is undiagnosable there; gated by test/regression_tvos_prohibited_apis.sh. */
#endif
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = jyt_web_fatal_handler;
  sigemptyset(&sa.sa_mask);
  sa.sa_flags = SA_RESETHAND | SA_ONSTACK;
  (void)sigaction(SIGSEGV, &sa, NULL);
  (void)sigaction(SIGBUS, &sa, NULL);
  (void)sigaction(SIGABRT, &sa, NULL);
  (void)sigaction(SIGILL, &sa, NULL);
  (void)sigaction(SIGFPE, &sa, NULL);
  (void)sigaction(SIGTERM, &sa, NULL);
  (void)sigaction(SIGINT, &sa, NULL);

  /* SIGPIPE must be IGNORED process-wide: SIG_DFL lets one peer's reset kill the whole process and writev has no MSG_NOSIGNAL, so SO_NOSIGPIPE is no substitute. */
  struct sigaction pipe_old;
  memset(&pipe_old, 0, sizeof(pipe_old));
  if (sigaction(SIGPIPE, NULL, &pipe_old) == 0 && pipe_old.sa_handler == SIG_DFL) {
    struct sigaction pipe_sa;
    memset(&pipe_sa, 0, sizeof(pipe_sa));
    pipe_sa.sa_handler = SIG_IGN;
    sigemptyset(&pipe_sa.sa_mask);
    pipe_sa.sa_flags = 0;
    (void)sigaction(SIGPIPE, &pipe_sa, NULL);
  }
}

typedef struct {
  JytWebServeState *state;
  long interval_ms;
  unsigned long long soft_bytes;
  unsigned long long clear_bytes;
  unsigned long long hard_bytes;
  /* thresholds_armed 0 = OBSERVE-ONLY: no governing limit and no override, so soft/clear/hard have no anchor and MUST NOT be acted on. */
  int thresholds_armed;
  _Atomic int stop;
} JytWebMonitorArg;

/* TEST-ONLY sample injection, read once at monitor start: it can only substitute the two sampled values, never move a threshold. */
typedef struct {
  int active;
  long kp_mb;        /* substituted kill-pressure sample, MB; 0 = "unmeasurable" */
  long kp_ticks;     /* apply kp_mb for the first N ticks; <=0 = forever */
  long kp_after_mb;  /* substituted kill-pressure sample after those ticks */
  int rss_active;
  long rss_mb;       /* substituted resident sample, MB */
} JytWebMonitorInject;

static long jyt_web_env_long(const char *name, int *present_out) {
  const char *e = name ? getenv(name) : NULL;  /* NULL: a test hook in the release build */
  if (present_out) *present_out = 0;
  if (!e || !e[0]) return 0;
  char *end = NULL;
  long v = strtol(e, &end, 10);
  if (end == e) return 0;
  if (present_out) *present_out = 1;
  return v;
}

static void jyt_web_monitor_inject_load(JytWebMonitorInject *inj) {
  int present = 0;
  memset(inj, 0, sizeof(*inj));
  long v = jyt_web_env_long(JYT_TEST_HOOK("JYT_WEB_TEST_KP_MB"), &present);
  if (present && v >= 0) { inj->active = 1; inj->kp_mb = v; }
  inj->kp_ticks = jyt_web_env_long(JYT_TEST_HOOK("JYT_WEB_TEST_KP_TICKS"), &present);
  if (!present) inj->kp_ticks = 0;
  inj->kp_after_mb = jyt_web_env_long(JYT_TEST_HOOK("JYT_WEB_TEST_KP_AFTER_MB"), &present);
  if (!present) inj->kp_after_mb = 1;
  v = jyt_web_env_long(JYT_TEST_HOOK("JYT_WEB_TEST_RSS_MB"), &present);
  if (present && v >= 0) { inj->rss_active = 1; inj->rss_mb = v; }
  if (inj->active || inj->rss_active) {
    fprintf(stderr, "hey: web longevity TEST INJECTION ACTIVE -- memory samples are SYNTHETIC "
                    "(kp=%ldMB kp_ticks=%ld kp_after=%ldMB rss=%ldMB, kp_injected=%d rss_injected=%d). "
                    "This must NEVER be set in production: the ceiling is being fed fabricated numbers.\n",
            inj->kp_mb, inj->kp_ticks, inj->kp_after_mb, inj->rss_mb, inj->active, inj->rss_active);
    fflush(stderr);
  }
}

JYT_RT_INTERNAL void *jyt_web_monitor_main(void *arg) {
  JytWebMonitorArg *m = (JytWebMonitorArg *)arg;
  JytWebServeState *state = m->state;
  long elapsed_ms = 0;
  long last_log_ms = 0;
  long ticks = 0;
  int shed = 0;
  /* N=3 consecutive over-hard samples (300 ms at the 100 ms tick) before self-termination; do NOT use a rate-of-change or wait-until-stable test -- Darwin's compressor flattens resident while kill pressure climbs. */
  int over_hard_streak = 0;
  const int JYT_WEB_HARD_CONFIRM_SAMPLES = 3;
  /* Degrade announcements fire on transition and then at most once per self-log interval, never per 100 ms tick. */
  int kp_ok = 1;
  int kp_degraded_announced = 0;
  JytWebMonitorInject inject;
  jyt_web_monitor_inject_load(&inject);
  for (;;) {
    /* 100 ms tick so shutdown join is not delayed by the (default 30 s) log interval and the watermark reacts within a burst. */
    struct timespec ts = {0, 100L * 1000L * 1000L};
    nanosleep(&ts, NULL);
    if (atomic_load_explicit(&m->stop, memory_order_acquire)) break;
    elapsed_ms += 100;
    ticks++;

    /* rss is REPORTING ONLY (self-log `rss=`); shed/ceiling decisions read kp: Darwin resident excludes compressed pages, so a ~13 KB/request leak reads ~715 MB while a 6,144 MB ceiling never fires. */
    unsigned long long rss = (unsigned long long)jyt_memory_rss_bytes_builtin();
    unsigned long long kp  = (unsigned long long)jyt_memory_kill_pressure_bytes_builtin();
    if (inject.rss_active) rss = (unsigned long long)inject.rss_mb * JYT_WEB_MB;
    if (inject.active) {
      long mb = (inject.kp_ticks > 0 && ticks > inject.kp_ticks) ? inject.kp_after_mb : inject.kp_mb;
      kp = (unsigned long long)mb * JYT_WEB_MB;
    }

    /* kp == 0 means unmeasurable: degrade to resident, mark kp_ok=0 loudly, and reset the streak so a blind sample can never contribute to termination. */
    if (kp == 0) {
      kp = rss;
      if (kp_ok) {
        kp_ok = 0;
        kp_degraded_announced = 0;
      }
      if (!kp_degraded_announced) {
        kp_degraded_announced = 1;
        fprintf(stderr, "hey: web longevity DEGRADED -- kill-pressure sample unavailable on this "
                        "platform/kernel; shed and ceiling are falling back to RESIDENT, which "
                        "UNDER-REPORTS (compressed/swapped pages are invisible to it). Self-log "
                        "marks this as kp_ok=0.\n");
        fflush(stderr);
      }
    } else if (!kp_ok) {
      kp_ok = 1;
      fprintf(stderr, "hey: web longevity RECOVERED -- kill-pressure sample readable again "
                      "(kp=%lluMB); shed and ceiling are back on the quantity the OS kills on.\n",
              kp / JYT_WEB_MB);
      fflush(stderr);
    }

    long accepted  = atomic_load_explicit(&state->accepted, memory_order_relaxed);
    long completed = atomic_load_explicit(&state->completed, memory_order_relaxed);
    long failed    = atomic_load_explicit(&state->failed, memory_order_relaxed);
    long rejected  = atomic_load_explicit(&state->shed_rejected, memory_order_relaxed);
    long live      = atomic_load_explicit(&state->workers_live, memory_order_relaxed);
    long serving   = atomic_load_explicit(&state->conns_live, memory_order_relaxed);
    long cthreads  = atomic_load_explicit(&state->conn_threads, memory_order_relaxed);
    long cpeak     = atomic_load_explicit(&state->conn_threads_peak, memory_order_relaxed);
    long crejected = atomic_load_explicit(&state->conn_rejected, memory_order_relaxed);

    /* Republish the pre-formatted crash line into the inactive slot. */
    int cur = atomic_load_explicit(&jyt_web_diag_active, memory_order_relaxed);
    int next = (cur == 0) ? 1 : 0;
    /* Self-log fields are APPENDED, never inserted: every existing field keeps its meaning and position for archived lines and positional parsers. */
    int n = snprintf(jyt_web_diag_slot[next], JYT_WEB_DIAG_SLOT_MAX,
                     "pid=%ld uptime=%lds rss=%lluMB accepted=%ld completed=%ld failed=%ld "
                     "shed_rejected=%ld workers_live=%ld/%ld shed=%d soft=%lluMB hard=%lluMB "
                     "kill_pressure=%lluMB kp_ok=%d serving=%ld conn_threads=%ld/%ld "
                     "conn_peak=%ld conn_rejected=%ld\n",
                     (long)getpid(), elapsed_ms / 1000, rss / JYT_WEB_MB,
                     accepted, completed, failed, rejected, live, state->workers_total,
                     shed, m->soft_bytes / JYT_WEB_MB, m->hard_bytes / JYT_WEB_MB,
                     kp / JYT_WEB_MB, kp_ok, serving, cthreads, state->conn_cap,
                     cpeak, crejected);
    jyt_web_diag_slot_len[next] = (n > 0 && (size_t)n < JYT_WEB_DIAG_SLOT_MAX)
                                    ? (size_t)n : (JYT_WEB_DIAG_SLOT_MAX - 1);
    atomic_store_explicit(&jyt_web_diag_active, next, memory_order_release);

    /* OBSERVE-ONLY short-circuit: with no governing limit and no override there is no threshold, so decisions are skipped while reporting continues. */
    if (m->thresholds_armed) {

    /* Two-threshold hysteresis: enter shed at soft, leave only at clear; a single threshold flaps once per sample. */
    if (!shed && kp >= m->soft_bytes) {
      shed = 1;
      atomic_store_explicit(&jyt_web_shed_active, 1, memory_order_relaxed);
      fprintf(stderr, "hey: web SHED ENGAGED kill_pressure=%lluMB >= soft=%lluMB -- refusing new connections "
                      "with 503 until kill_pressure <= %lluMB (rss=%lluMB kp_ok=%d accepted=%ld completed=%ld)\n",
              kp / JYT_WEB_MB, m->soft_bytes / JYT_WEB_MB, m->clear_bytes / JYT_WEB_MB,
              rss / JYT_WEB_MB, kp_ok, accepted, completed);
      fflush(stderr);
    } else if (shed && kp <= m->clear_bytes) {
      shed = 0;
      atomic_store_explicit(&jyt_web_shed_active, 0, memory_order_relaxed);
      fprintf(stderr, "hey: web SHED CLEARED kill_pressure=%lluMB <= clear=%lluMB -- admitting connections again "
                      "(rss=%lluMB kp_ok=%d shed_rejected=%ld)\n",
              kp / JYT_WEB_MB, m->clear_bytes / JYT_WEB_MB, rss / JYT_WEB_MB, kp_ok, rejected);
      fflush(stderr);
    }

    /* Hard ceiling: keep-alive connections are unbounded so a leak grows THROUGH the soft shed -- self-terminate loudly with a written trace. */
    if (kp >= m->hard_bytes) {
      over_hard_streak++;
    } else {
      over_hard_streak = 0;
    }
    if (!kp_ok) {
      /* Blind (degraded) samples never contribute to termination; the resident-based guard can engage the soft shed but cannot by itself kill the process. */
      over_hard_streak = 0;
    }
    if (over_hard_streak >= JYT_WEB_HARD_CONFIRM_SAMPLES) {
      fprintf(stderr, "hey: web HARD CEILING kill_pressure=%lluMB >= hard=%lluMB for %d consecutive samples "
                      "-- self-terminating LOUDLY (rss=%lluMB accepted=%ld completed=%ld failed=%ld "
                      "shed_rejected=%ld workers_live=%ld/%ld). Diagnostics: %s\n",
              kp / JYT_WEB_MB, m->hard_bytes / JYT_WEB_MB, over_hard_streak, rss / JYT_WEB_MB,
              accepted, completed, failed, rejected,
              live, state->workers_total, jyt_web_diag_path[0] ? jyt_web_diag_path : "(none)");
      fflush(stderr);
      jyt_web_diag_emit_all("HARD CEILING self-termination (kill pressure above the configured hard "
                            "ceiling on consecutive samples)");
      _exit(97);
    }

    }  /* end m->thresholds_armed */

    if (elapsed_ms - last_log_ms >= m->interval_ms) {
      last_log_ms = elapsed_ms;
      JytAllocSelflog alog;
      jyt_alloc_selflog_snapshot(&alog);
      char extra_alloc[192];
      int extra_off = snprintf(extra_alloc, sizeof(extra_alloc),
                               " small_pages_mapped=%zu small_pool_pages=%zu small_return_calls=%zu",
                               alog.small_pages_mapped, alog.small_pool_pages, alog.small_return_calls);
      if (alog.has_mimalloc && extra_off > 0 && (size_t)extra_off < sizeof(extra_alloc)) {
        (void)snprintf(extra_alloc + extra_off, sizeof(extra_alloc) - (size_t)extra_off,
                       " mi_committed=%zuB mi_reserved=%zuB",
                       alog.mi_committed_bytes, alog.mi_reserved_bytes);
      }
      if (jyt_alloc_stats_enabled) {
        /* Attribution build only: these counters cost throughput, are opt-in, and are attribution-only, never acceptance evidence. */
        unsigned long long logical =
          jyt_alloc_shard_total(JYT_SHARD_XMALLOC_BYTES) +
          jyt_alloc_shard_total(JYT_SHARD_STRDUP_BYTES);
        fprintf(stderr, "hey: web-selflog uptime=%lds rss=%lluMB logical_alloc=%lluMB "
                        "xmalloc_calls=%llu accepted=%ld completed=%ld failed=%ld shed_rejected=%ld "
                        "workers_live=%ld/%ld shed=%d kill_pressure=%lluMB kp_ok=%d "
                        "serving=%ld conn_threads=%ld/%ld conn_peak=%ld conn_rejected=%ld%s\n",
                elapsed_ms / 1000, rss / JYT_WEB_MB, logical / JYT_WEB_MB,
                jyt_alloc_shard_total(JYT_SHARD_XMALLOC_CALLS),
                accepted, completed, failed, rejected, live, state->workers_total, shed,
                kp / JYT_WEB_MB, kp_ok, serving, cthreads, state->conn_cap, cpeak, crejected, extra_alloc);
      } else {
        fprintf(stderr, "hey: web-selflog uptime=%lds rss=%lluMB accepted=%ld completed=%ld "
                        "failed=%ld shed_rejected=%ld workers_live=%ld/%ld shed=%d "
                        "kill_pressure=%lluMB kp_ok=%d serving=%ld conn_threads=%ld/%ld "
                        "conn_peak=%ld conn_rejected=%ld%s\n",
                elapsed_ms / 1000, rss / JYT_WEB_MB, accepted, completed, failed, rejected,
                live, state->workers_total, shed, kp / JYT_WEB_MB, kp_ok,
                serving, cthreads, state->conn_cap, cpeak, crejected, extra_alloc);
      }
      /* Re-announce a degraded monitor once per self-log interval, not once per 100 ms tick. */
      if (!kp_ok) kp_degraded_announced = 0;
      fflush(stderr);
    }
  }
  return NULL;
}

static const char *jyt_web_status_text(long status) {
  switch (status) {
    case 200: return "OK";
    case 201: return "Created";
    case 202: return "Accepted";
    case 204: return "No Content";
    case 301: return "Moved Permanently";
    case 302: return "Found";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 422: return "Unprocessable Entity";
    case 500: return "Internal Server Error";
    default: return "OK";
  }
}

/* The Hey-level Web.response_text helper is served by Http.response_text, not this path. */

static const char *jyt_web_header_end(const char *data, size_t length) {
  size_t end = jyt_web_find_head_end((const unsigned char *)data, length);
  return end < length ? (data + end) : NULL;
}


/* One persistent read buffer per LIVE connection: bytes read past a request's end are kept as the head of the next. */
typedef struct {
  char *buf;
  size_t len;   /* valid bytes in buf */
  size_t cap;   /* allocated bytes (buf holds cap+1 for a NUL terminator) */
} JytWebConn;

typedef enum {
  JYT_WEB_REQ_OK = 0,     /* a complete request occupies buf[0 .. *req_len) */
  JYT_WEB_REQ_CLOSED,     /* peer closed / idle timeout with no pending request */
  JYT_WEB_REQ_REFUSED,    /* framing refused; *frame_out says which refusal to send */
} JytWebReqStatus;

/* One request may occupy at most this many bytes, headers included. */
#define JYT_WEB_REQUEST_MAX_BYTES ((size_t)1024 * 1024)

/* How the buffered bytes frame the next request. Only COMPLETE may be dispatched; the three refusals end the
 * connection, because after a framing disagreement no later byte on it can be trusted as a request boundary. */
typedef enum {
  JYT_WEB_FRAME_INCOMPLETE = 0,
  JYT_WEB_FRAME_COMPLETE,
  JYT_WEB_FRAME_BAD,          /* 400: malformed, overflowing or conflicting Content-Length */
  JYT_WEB_FRAME_TOO_LARGE,    /* 413: declared body exceeds the request ceiling */
  JYT_WEB_FRAME_UNSUPPORTED,  /* 501: Transfer-Encoding is not implemented */
} JytWebFrame;

static const char jyt_web_reply_bad_request[] =
  "HTTP/1.1 400 Bad Request\r\ncontent-length: 0\r\nconnection: close\r\n\r\n";
static const char jyt_web_reply_too_large[] =
  "HTTP/1.1 413 Content Too Large\r\ncontent-length: 0\r\nconnection: close\r\n\r\n";
static const char jyt_web_reply_not_implemented[] =
  "HTTP/1.1 501 Not Implemented\r\ncontent-length: 0\r\nconnection: close\r\n\r\n";

static const char *jyt_web_frame_refusal(JytWebFrame frame, size_t *length, int *status) {
  const char *text = jyt_web_reply_bad_request;
  int code = 400;
  if (frame == JYT_WEB_FRAME_TOO_LARGE) { text = jyt_web_reply_too_large; code = 413; }
  else if (frame == JYT_WEB_FRAME_UNSUPPORTED) { text = jyt_web_reply_not_implemented; code = 501; }
  if (length) *length = strlen(text);
  if (status) *status = code;
  return text;
}

/* Single-pass framing + HTTP keep-alive detection: computes both Content-Length framing and
 * Connection keep-alive without scanning headers twice. Uses memchr + single colon lookup
 * + field-length switch so non-framing headers skip in O(1). */
static JytWebFrame jyt_web_conn_frame_limit_ka(const char *buf, size_t len, size_t max_bytes,
                                               size_t *request_len_out, int *keep_alive_out) {
  if (max_bytes == 0) max_bytes = JYT_WEB_REQUEST_MAX_BYTES;
  *request_len_out = 0;
  if (keep_alive_out) *keep_alive_out = 0;
  const char *end = jyt_web_header_end(buf, len);
  if (!end) return JYT_WEB_FRAME_INCOMPLETE;
  size_t header_len = (size_t)(end - buf) + 4;
  if (header_len > max_bytes) return JYT_WEB_FRAME_BAD;
  size_t limit = header_len - 4;
  size_t pos = jyt_web_find_crlf_range((const unsigned char *)buf, 0, limit);
  int decision = 0;
  if (keep_alive_out) {
    if (__builtin_expect(pos >= 8u && memcmp(buf + pos - 8u, "HTTP/1.1", 8) == 0, 1)) {
      decision = 1;
    } else {
      for (size_t i = 0; i + 8 <= pos; i++) {
        if (jyt_ascii_strncasecmp(buf + i, "HTTP/1.1", 8) == 0) { decision = 1; break; }
      }
    }
  }
  pos = pos < limit ? pos + 2 : limit;  /* the request line names no header */
  int bad = 0, transfer_encoding = 0, te_chunked = 0, te_unsupported = 0, have_length = 0, oversized = 0;
  unsigned long long body = 0;
  while (pos < limit) {
    size_t stop = jyt_web_find_crlf_range((const unsigned char *)buf, pos, limit);
    const char *line = buf + pos;
    size_t line_len = stop - pos;
    const char *colon = (const char *)memchr(line, ':', line_len);
    if (colon) {
      size_t field = (size_t)(colon - line);
      size_t trimmed = field;
      while (trimmed > 0 && (line[trimmed - 1] == ' ' || line[trimmed - 1] == '\t')) trimmed--;
      if (trimmed == 14u && jyt_ascii_strncasecmp(line, "content-length", 14) == 0) {
        if (trimmed != field) bad = 1;
        const char *value = colon + 1, *value_end = line + line_len;
        while (value < value_end && (*value == ' ' || *value == '\t')) value++;
        while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t')) value_end--;
        if (value == value_end) bad = 1;
        unsigned long long parsed = 0;
        int huge = 0;
        for (const char *d = value; d < value_end; d++) {
          if (*d < '0' || *d > '9') { bad = 1; break; }
          if (parsed > (unsigned long long)max_bytes) huge = 1;
          else parsed = parsed * 10 + (unsigned long long)(*d - '0');
        }
        if (huge) parsed = (unsigned long long)max_bytes + 1;
        if (have_length && parsed != body) bad = 1;
        have_length = 1;
        body = parsed;
        if (huge || parsed > (unsigned long long)max_bytes) oversized = 1;
      } else if (trimmed == 17u && jyt_ascii_strncasecmp(line, "transfer-encoding", 17) == 0) {
        if (trimmed != field) bad = 1;
        const char *value = colon + 1, *value_end = line + line_len;
        while (value < value_end && (*value == ' ' || *value == '\t')) value++;
        while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t')) value_end--;
        transfer_encoding++;
        if (value == value_end) {
          bad = 1;
        } else if (transfer_encoding == 1 && (size_t)(value_end - value) == 7u &&
                   jyt_ascii_strncasecmp(value, "chunked", 7) == 0) {
          te_chunked = 1;
        } else if ((size_t)(value_end - value) == 7u && jyt_ascii_strncasecmp(value, "chunked", 7) == 0) {
          bad = 1;
        } else {
          te_unsupported = 1;
        }
      } else if (keep_alive_out && trimmed == 10u && field == 10u &&
                 jyt_ascii_strncasecmp(line, "connection", 10) == 0) {
        const char *v = colon + 1;
        const char *e = line + line_len;
        while (v < e && (*v == ' ' || *v == '\t')) v++;
        size_t vlen = (size_t)(e - v);
        if (vlen >= 5 && jyt_ascii_strncasecmp(v, "close", 5) == 0) decision = 0;
        else if (vlen >= 10 && jyt_ascii_strncasecmp(v, "keep-alive", 10) == 0) decision = 1;
      }
    }
    pos = stop < limit ? stop + 2 : limit;
  }
  /* RFC 9112 §6.3: reject messages containing BOTH Transfer-Encoding and Content-Length (smuggling). */
  if (transfer_encoding && have_length) return JYT_WEB_FRAME_BAD;
  if (bad) return JYT_WEB_FRAME_BAD;
  if (te_unsupported) return JYT_WEB_FRAME_UNSUPPORTED;
  if (te_chunked) {
    size_t req_len = 0;
    int cst = jyt_web_chunked_scan((const unsigned char *)buf, len, header_len, max_bytes, &req_len, NULL, NULL);
    if (cst == JYT_WEB_CHUNK_INCOMPLETE) return JYT_WEB_FRAME_INCOMPLETE;
    if (cst == JYT_WEB_CHUNK_TOO_LARGE) return JYT_WEB_FRAME_TOO_LARGE;
    if (cst != JYT_WEB_CHUNK_COMPLETE) return JYT_WEB_FRAME_BAD;
    *request_len_out = req_len;
    if (keep_alive_out) *keep_alive_out = decision;
    return JYT_WEB_FRAME_COMPLETE;
  }
  if (oversized || body > (unsigned long long)(max_bytes - header_len)) return JYT_WEB_FRAME_TOO_LARGE;
  size_t request_len = header_len + (size_t)body;
  if (len < request_len) return JYT_WEB_FRAME_INCOMPLETE;
  *request_len_out = request_len;
  if (keep_alive_out) *keep_alive_out = decision;
  return JYT_WEB_FRAME_COMPLETE;
}

static int jyt_web_conn_reserve_read(JytWebConn *conn) {
  if (conn->len < conn->cap) return 1;
  size_t capacity = conn->cap ? conn->cap * 2 : 4096;
  char *buffer = (char *)realloc(conn->buf, capacity + 1);
  if (!buffer) return 0;
  conn->buf = buffer;
  conn->cap = capacity;
  return 1;
}

/* first_wait_ms bounds the wait for a new request's FIRST byte; body_wait_ms bounds waits once a partial request is buffered; leftovers survive. */
static JytWebReqStatus jyt_web_conn_read_request(int fd, JytWebConn *c, size_t max_bytes, long first_wait_ms,
                                                 long body_wait_ms, size_t *req_len_out, int *keep_alive_out, JytWebFrame *frame_out) {
  if (max_bytes == 0) max_bytes = JYT_WEB_REQUEST_MAX_BYTES;
  for (;;) {
    JytWebFrame frame = jyt_web_conn_frame_limit_ka(c->buf, c->len, max_bytes, req_len_out, keep_alive_out);
    *frame_out = frame;
    if (frame == JYT_WEB_FRAME_COMPLETE) return JYT_WEB_REQ_OK;
    if (frame != JYT_WEB_FRAME_INCOMPLETE) return JYT_WEB_REQ_REFUSED;
    if (!jyt_web_conn_reserve_read(c)) { *frame_out = JYT_WEB_FRAME_BAD; return JYT_WEB_REQ_REFUSED; }
    ssize_t n = read(fd, c->buf + c->len, c->cap - c->len);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      long wait = (c->len == 0) ? first_wait_ms : body_wait_ms;
      if (wait <= 0) wait = 5000;
      int ready = jyt_wait_fd_readable(fd, wait);
      if (ready <= 0) return JYT_WEB_REQ_CLOSED;   /* idle timeout or poll error */
      continue;
    }
    if (n <= 0) return JYT_WEB_REQ_CLOSED;       /* peer closed */
    c->len += (size_t)n;
    c->buf[c->len] = '\0';
    if (c->len > max_bytes) {
      JytWebFrame f = jyt_web_conn_frame_limit_ka(c->buf, c->len, max_bytes, req_len_out, keep_alive_out);
      if (f == JYT_WEB_FRAME_COMPLETE) { *frame_out = f; return JYT_WEB_REQ_OK; }
      *frame_out = (f != JYT_WEB_FRAME_INCOMPLETE) ? f : JYT_WEB_FRAME_BAD;
      return JYT_WEB_REQ_REFUSED;
    }
  }
}

/* Slide any leftover (start of the next pipelined request) to the front so the next read sees it. */
static void jyt_web_conn_consume(JytWebConn *c, size_t consumed) {
  if (consumed >= c->len) { c->len = 0; if (c->buf) c->buf[0] = '\0'; return; }
  memmove(c->buf, c->buf + consumed, c->len - consumed);
  c->len -= consumed;
  c->buf[c->len] = '\0';
}

/* Borrows a value out of a JSON object by key WITHOUT cloning; the result aliases the object and must not be released. */
JYT_RT_INTERNAL JytValue jyt_web_borrow_key(JytValue object, const char *key) {
  if (object.kind == JYT_JSON && object.as.json_value) {
    JytValue *found = jyt_json_find_value(object.as.json_value, key);
    if (found) return *found;
  }
  return jyt_nil();
}

/* Numeric only (NI_NUMERICHOST): no resolver or blocking call on the serving path; returns 0 with `out` empty when the fd has no peer. Once per connection. */
static int jyt_web_peer_address(int fd, char *out, size_t out_len) {
  struct sockaddr_storage address;
  socklen_t length = sizeof(address);
  char host[128];
  if (out_len) out[0] = '\0';
  if (getpeername(fd, (struct sockaddr *)&address, &length) != 0) return 0;
#if !defined(_WIN32)
  if (address.ss_family == AF_UNIX) {
    snprintf(out, out_len, "unix");
    return out[0] != '\0';
  }
#endif
  if (getnameinfo((struct sockaddr *)&address, length, host, sizeof(host), NULL, 0, NI_NUMERICHOST) != 0) return 0;
  snprintf(out, out_len, "%s", host);
  return out[0] != '\0';
}

/* Announced ONCE per process; every later occurrence is already counted in state->failed by jyt_web_serve_connection. */
static _Atomic int jyt_web_writev_stall_announced;

/* Bound on consecutive writev rounds that transfer NOTHING, so a POLLOUT on a socket refusing every byte cannot spin forever. */
#define JYT_WEB_WRITEV_MAX_STALLED_ROUNDS 4096

/* EAGAIN is not failure (macOS accept() inherits listener O_NONBLOCK): returning 0 on EAGAIN truncated a 2 MiB body to 327123 bytes; timeout_ms bounds each wait. */
static int jyt_web_writev_all(int fd, struct iovec *iov, int iovcnt, long timeout_ms) {
  /* A non-positive wait falls back to the same 5000 ms cap jyt_web_conn_read_request uses, so no stall is unbounded. */
  if (timeout_ms <= 0) timeout_ms = 5000;
  int idx = 0;
  int stalled_rounds = 0;
  while (idx < iovcnt) {
    while (idx < iovcnt && iov[idx].iov_len == 0) idx++;
    if (idx >= iovcnt) break;
    ssize_t n = writev(fd, &iov[idx], iovcnt - idx);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        if (++stalled_rounds > JYT_WEB_WRITEV_MAX_STALLED_ROUNDS) {
          if (!atomic_exchange_explicit(&jyt_web_writev_stall_announced, 1, memory_order_relaxed)) {
            fprintf(stderr, "hey: web response abandoned -- the socket reported writable %d times without accepting a byte; the response is TRUNCATED\n",
                    JYT_WEB_WRITEV_MAX_STALLED_ROUNDS);
            fflush(stderr);
          }
          return 0;
        }
        int ready = jyt_wait_fd_writable(fd, timeout_ms);
        if (ready <= 0) {
          if (!atomic_exchange_explicit(&jyt_web_writev_stall_announced, 1, memory_order_relaxed)) {
            fprintf(stderr, "hey: web response abandoned -- peer stopped reading and the socket did not become writable within %ldms (%s); the response is TRUNCATED. This is announced once per process; further occurrences are counted in the self-log's failed=\n",
                    timeout_ms, ready == 0 ? "timeout" : "poll error");
            fflush(stderr);
          }
          return 0;
        }
        continue;
      }
      return 0;
    }
    if (n > 0) stalled_rounds = 0;
    else if (++stalled_rounds > JYT_WEB_WRITEV_MAX_STALLED_ROUNDS) return 0;
    size_t wrote = (size_t)n;
    while (wrote > 0 && idx < iovcnt) {
      if (wrote < iov[idx].iov_len) {
        iov[idx].iov_base = (char *)iov[idx].iov_base + wrote;
        iov[idx].iov_len -= wrote;
        wrote = 0;
      } else {
        wrote -= iov[idx].iov_len;
        iov[idx].iov_len = 0;
        idx++;
      }
    }
  }
  return 1;
}

/* RFC 9110 sections 5.1, 5.5 and 5.6.2: field names are nonempty ASCII
 * tokens; values permit HTAB/SP/VCHAR/obs-text, never CR/LF/NUL/other CTL.
 * Validate counted immutable owners before producing any socket bytes. */
static const uint8_t jyt_web_tchar_table[256] = {
  ['!'] = 1, ['#'] = 1, ['$'] = 1, ['%'] = 1, ['&'] = 1, ['\''] = 1, ['*'] = 1, ['+'] = 1,
  ['-'] = 1, ['.'] = 1, ['^'] = 1, ['_'] = 1, ['`'] = 1, ['|'] = 1, ['~'] = 1,
  ['0'] = 1, ['1'] = 1, ['2'] = 1, ['3'] = 1, ['4'] = 1, ['5'] = 1, ['6'] = 1, ['7'] = 1, ['8'] = 1, ['9'] = 1,
  ['A'] = 1, ['B'] = 1, ['C'] = 1, ['D'] = 1, ['E'] = 1, ['F'] = 1, ['G'] = 1, ['H'] = 1, ['I'] = 1, ['J'] = 1,
  ['K'] = 1, ['L'] = 1, ['M'] = 1, ['N'] = 1, ['O'] = 1, ['P'] = 1, ['Q'] = 1, ['R'] = 1, ['S'] = 1, ['T'] = 1,
  ['U'] = 1, ['V'] = 1, ['W'] = 1, ['X'] = 1, ['Y'] = 1, ['Z'] = 1,
  ['a'] = 1, ['b'] = 1, ['c'] = 1, ['d'] = 1, ['e'] = 1, ['f'] = 1, ['g'] = 1, ['h'] = 1, ['i'] = 1, ['j'] = 1,
  ['k'] = 1, ['l'] = 1, ['m'] = 1, ['n'] = 1, ['o'] = 1, ['p'] = 1, ['q'] = 1, ['r'] = 1, ['s'] = 1, ['t'] = 1,
  ['u'] = 1, ['v'] = 1, ['w'] = 1, ['x'] = 1, ['y'] = 1, ['z'] = 1,
};

static int jyt_web_header_name_require(const char *name, size_t length) {
  if (!jyt_cstr_range_require(name, length, "HTTP header name")) return 0;
  if (!length) { jyt_runtime_error("HTTP header name must be a nonempty token"); return 0; }
  for (size_t i = 0; i < length; i++) {
    if (!jyt_web_tchar_table[(unsigned char)name[i]]) {
      jyt_runtime_error("HTTP header name contains an invalid token byte");
      return 0;
    }
  }
  return 1;
}

/* Cached 1-second RFC 9110 HTTP Date header (opt-in via options.date_header: true). */
static pthread_mutex_t jyt_web_date_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Atomic time_t jyt_web_date_cached_sec = 0;
static char jyt_web_date_cached_line[40] = "date: Thu, 01 Jan 1970 00:00:00 GMT\r\n";

static void jyt_web_get_date_header_line(char out[38]) {
  static const char *const wdays[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char *const mons[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  time_t now = time(NULL);
  if (__builtin_expect(atomic_load_explicit(&jyt_web_date_cached_sec, memory_order_acquire) != now, 0)) {
    pthread_mutex_lock(&jyt_web_date_mutex);
    if (atomic_load_explicit(&jyt_web_date_cached_sec, memory_order_relaxed) != now) {
      struct tm g;
#if defined(_WIN32)
      gmtime_s(&g, &now);
#else
      gmtime_r(&now, &g);
#endif
      snprintf(jyt_web_date_cached_line, sizeof(jyt_web_date_cached_line),
               "date: %s, %02d %s %04d %02d:%02d:%02d GMT\r\n",
               wdays[(unsigned)g.tm_wday % 7u], g.tm_mday, mons[(unsigned)g.tm_mon % 12u],
               g.tm_year + 1900, g.tm_hour, g.tm_min, g.tm_sec);
      atomic_store_explicit(&jyt_web_date_cached_sec, now, memory_order_release);
    }
    memcpy(out, jyt_web_date_cached_line, 37u);
    out[37] = '\0';
    pthread_mutex_unlock(&jyt_web_date_mutex);
    return;
  }
  pthread_mutex_lock(&jyt_web_date_mutex);
  memcpy(out, jyt_web_date_cached_line, 37u);
  out[37] = '\0';
  pthread_mutex_unlock(&jyt_web_date_mutex);
}

typedef struct {
  char *data;
  size_t length;
  size_t capacity;
  char inline_buf[2048];
} JytWebHdrScratch;

static void jyt_web_hdr_scratch_reserve(JytWebHdrScratch *s, size_t extra) {
  size_t needed = s->length + extra + 1u;
  if (__builtin_expect(needed > s->capacity, 0)) {
    size_t next = s->capacity * 2u;
    while (next < needed) next *= 2u;
    if (s->data == s->inline_buf) {
      char *heap = (char *)jyt_xmalloc(next);
      memcpy(heap, s->inline_buf, s->length);
      s->data = heap;
    } else {
      s->data = (char *)jyt_xrealloc(s->data, next);
    }
    s->capacity = next;
  }
}

static void jyt_web_hdr_scratch_append(JytWebHdrScratch *s, const char *bytes, size_t len) {
  if (len == 0) return;
  jyt_web_hdr_scratch_reserve(s, len);
  memcpy(s->data + s->length, bytes, len);
  s->length += len;
  s->data[s->length] = '\0';
}

/* Single-pass header value validation: returns 0 if ok, 1 if NUL byte, 2 if invalid CTL byte. */
static inline int jyt_web_header_value_check(const char *value, size_t length) {
  for (size_t i = 0; i < length; i++) {
    unsigned char ch = (unsigned char)value[i];
    if (__builtin_expect(ch == 0u, 0)) return 1;
    if (__builtin_expect((ch < 32u && ch != '\t') || ch == 127u, 0)) return 2;
  }
  return 0;
}

static int jyt_web_format_response_headers_opts(JytValue response, int keep_alive, int emit_date,
                                                JytWebHdrScratch *hdr,
                                                const char **body_out, size_t *body_len_out) {
  hdr->data = hdr->inline_buf;
  hdr->length = 0;
  hdr->capacity = sizeof(hdr->inline_buf);
  hdr->inline_buf[0] = '\0';
  *body_out = NULL;
  *body_len_out = 0;
  JytValue status_v = jyt_web_borrow_key(response, "status");
  long status = status_v.kind == JYT_INT ? status_v.as.int_value : 200;
  const JytValue *body_v = jyt_web_borrow_key_ref(response, "body");
  const char *body = "";
  size_t body_len = 0;
  if (body_v && body_v->kind == JYT_BYTES && jyt_bytes_value_data(body_v)) {
    body = (const char *)jyt_bytes_value_data(body_v);
    body_len = jyt_bytes_value_length(body_v);
  } else if (body_v && body_v->kind == JYT_STRING && jyt_string_value_data(body_v)) {
    body = jyt_string_value_data(body_v);
    body_len = jyt_string_value_length(body_v);
  }
  JytValue headers = jyt_web_borrow_key(response, "headers");
  switch (status) {
    case 200: jyt_web_hdr_scratch_append(hdr, "HTTP/1.1 200 OK\r\n", 17); break;
    case 201: jyt_web_hdr_scratch_append(hdr, "HTTP/1.1 201 Created\r\n", 22); break;
    case 204: jyt_web_hdr_scratch_append(hdr, "HTTP/1.1 204 No Content\r\n", 25); break;
    case 400: jyt_web_hdr_scratch_append(hdr, "HTTP/1.1 400 Bad Request\r\n", 26); break;
    case 404: jyt_web_hdr_scratch_append(hdr, "HTTP/1.1 404 Not Found\r\n", 24); break;
    case 500: jyt_web_hdr_scratch_append(hdr, "HTTP/1.1 500 Internal Server Error\r\n", 36); break;
    default: {
      char num[24];
      int nlen = jyt_i64_to_decimal(num, (int64_t)status);
      const char *stext = jyt_web_status_text(status);
      size_t slen = strlen(stext);
      jyt_web_hdr_scratch_reserve(hdr, 12u + (size_t)nlen + slen);
      char *p = hdr->data + hdr->length;
      memcpy(p, "HTTP/1.1 ", 9); p += 9;
      memcpy(p, num, (size_t)nlen); p += (size_t)nlen;
      *p++ = ' ';
      memcpy(p, stext, slen); p += slen;
      *p++ = '\r'; *p++ = '\n'; *p = '\0';
      hdr->length = (size_t)(p - hdr->data);
      break;
    }
  }
  int has_content_length = 0;
  int has_date = 0;
  if (headers.kind == JYT_JSON && headers.as.json_value) {
    JYT_JSON_FOREACH_KV(entry_key, entry_value, headers.as.json_value) {
      size_t key_length = jyt_json_key_length_at(headers.as.json_value, entry_key__i);
      if (!jyt_web_header_name_require(entry_key, key_length)) goto refused;
      JytTextView value = jyt_text_view(entry_value);
      int vcheck = jyt_web_header_value_check(value.data, value.length);
      if (__builtin_expect(vcheck != 0, 0)) {
        free(value.owned);
        if (vcheck == 1) jyt_cstr_range_error("HTTP header value");
        else jyt_runtime_error("HTTP header value contains an invalid control byte");
        goto refused;
      }
      if (key_length == 14 && jyt_ascii_strncasecmp(entry_key, "content-length", 14) == 0) has_content_length = 1;
      else if (emit_date && key_length == 4 && jyt_ascii_strncasecmp(entry_key, "date", 4) == 0) has_date = 1;
      jyt_web_hdr_scratch_reserve(hdr, key_length + value.length + 4u);
      char *p = hdr->data + hdr->length;
      memcpy(p, entry_key, key_length); p += key_length;
      *p++ = ':'; *p++ = ' ';
      if (value.length > 0) { memcpy(p, value.data, value.length); p += value.length; }
      *p++ = '\r'; *p++ = '\n'; *p = '\0';
      hdr->length = (size_t)(p - hdr->data);
      free(value.owned);
    }
  }
  if (emit_date && !has_date) {
    char dline[38];
    jyt_web_get_date_header_line(dline);
    jyt_web_hdr_scratch_append(hdr, dline, 37u);
  }
  if (!has_content_length) {
    char num[24];
    int nlen = jyt_i64_to_decimal(num, (int64_t)body_len);
    jyt_web_hdr_scratch_reserve(hdr, 18u + (size_t)nlen);
    char *p = hdr->data + hdr->length;
    memcpy(p, "content-length: ", 16); p += 16;
    memcpy(p, num, (size_t)nlen); p += (size_t)nlen;
    *p++ = '\r'; *p++ = '\n'; *p = '\0';
    hdr->length = (size_t)(p - hdr->data);
  }
  if (keep_alive) jyt_web_hdr_scratch_append(hdr, "connection: keep-alive\r\n\r\n", 26);
  else jyt_web_hdr_scratch_append(hdr, "connection: close\r\n\r\n", 21);
  *body_out = body;
  *body_len_out = body_len;
  return 1;
refused:
  if (hdr->data != hdr->inline_buf) free(hdr->data);
  hdr->data = hdr->inline_buf;
  hdr->length = 0;
  return 0;
}

/* Single-pass serialization: body and string header values are borrowed into writev, never copied; Connection reflects the negotiated keep-alive. */
static int jyt_web_write_response_fd(int fd, JytValue response, int keep_alive, int emit_date, long write_timeout_ms) {
  JytWebHdrScratch hdr;
  const char *body = NULL;
  size_t body_len = 0;
  if (!jyt_web_format_response_headers_opts(response, keep_alive, emit_date, &hdr, &body, &body_len)) return 0;

  int ok;
  if (hdr.data == hdr.inline_buf && hdr.length + body_len <= sizeof(hdr.inline_buf)) {
    if (body_len > 0) memcpy(hdr.inline_buf + hdr.length, body, body_len);
    struct iovec iov[1];
    iov[0].iov_base = hdr.inline_buf;
    iov[0].iov_len = hdr.length + body_len;
    ok = jyt_web_writev_all(fd, iov, 1, write_timeout_ms);
  } else {
    struct iovec iov[2];
    iov[0].iov_base = hdr.data;
    iov[0].iov_len = hdr.length;
    iov[1].iov_base = (void *)body;
    iov[1].iov_len = body_len;
    ok = jyt_web_writev_all(fd, iov, 2, write_timeout_ms);
  }
  if (hdr.data != hdr.inline_buf) free(hdr.data);
  return ok;
}

/* SO_NOSIGPIPE is Darwin-only defence in depth; writev has no MSG_NOSIGNAL, so Linux relies on the process-wide SIGPIPE SIG_IGN in jyt_web_install_fatal_handlers. */
static void jyt_web_socket_suppress_sigpipe(int fd) {
#ifdef SO_NOSIGPIPE
  int on = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#else
  (void)fd;
#endif
}

/* Sockets must be close-on-exec or the sidecar spawn inherits live connections (spec 1212: 4 ESTABLISHED); macOS lacks SOCK_CLOEXEC/accept4, so fcntl(FD_CLOEXEC) follows. */
static int jyt_fd_set_cloexec(int fd) {
  if (fd < 0) return 0;
  int flags = fcntl(fd, F_GETFD, 0);
  if (flags < 0) return 0;
  if (flags & FD_CLOEXEC) return 1;
  return fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

/* socket() that is never inherited across exec; errno is preserved on failure for the caller's diagnostics. */
JYT_RT_INTERNAL int jyt_socket_cloexec(int domain, int type, int protocol) {
#ifdef SOCK_CLOEXEC
  int fd = socket(domain, type | SOCK_CLOEXEC, protocol);
  if (fd >= 0) return fd;
  /* Only an errno meaning the kernel does not know the flag justifies a retry; report every other errno as-is. */
  if (errno != EINVAL && errno != EPROTONOSUPPORT) return -1;
#endif
  int plain = socket(domain, type, protocol);
  if (plain >= 0) (void)jyt_fd_set_cloexec(plain);
  return plain;
}

/* accept() that is never inherited across exec; EINTR and every other error reach the caller untouched. */
JYT_RT_INTERNAL int jyt_accept_cloexec(int listen_fd, struct sockaddr *addr, socklen_t *addr_len) {
  jyt_turn_flush_sends();
#if defined(__linux__) && defined(__USE_GNU) && defined(SOCK_CLOEXEC)
  int fd = accept4(listen_fd, addr, addr_len, SOCK_CLOEXEC);
  if (fd >= 0) return fd;
  /* ENOSYS is the only "this kernel has no accept4" answer; EINTR and the rest belong to the caller. */
  if (errno != ENOSYS) return -1;
#endif
  int plain = accept(listen_fd, addr, addr_len);
  if (plain >= 0) (void)jyt_fd_set_cloexec(plain);
  return plain;
}

/* Serve one accepted connection across successive keep-alive requests; the final response carries "connection: close". */
static void jyt_web_serve_connection(JytWebServeState *state, JytValue *thread_armed, int fd) {
  if (!state->is_unix) {
    int nodelay = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
  }
  JytWebConn conn = { NULL, 0, 0 };
  /* Once per CONNECTION, and only when this service runs an access log. */
  char peer[128];
  peer[0] = '\0';
  size_t peer_len = 0u;
  if (state->capture_peer && jyt_web_peer_address(fd, peer, sizeof(peer))) peer_len = strlen(peer);
  const JytValue *worker_res = state->resource_open ? jyt_web_borrow_key_ref(*thread_armed, "worker_resource") : NULL;
  for (;;) {
    size_t req_len = 0;
    int client_keepalive = 0;
    JytWebFrame frame = JYT_WEB_FRAME_INCOMPLETE;
    JytWebReqStatus st = jyt_web_conn_read_request(fd, &conn, state->max_request_bytes, state->keepalive_idle_ms,
                                                   state->read_timeout_ms, &req_len, &client_keepalive, &frame);
    if (st == JYT_WEB_REQ_CLOSED) break;               /* idle timeout or peer closed: normal */
    if (st == JYT_WEB_REQ_REFUSED) {
      size_t refusal_len = 0;
      const char *refusal = jyt_web_frame_refusal(frame, &refusal_len, NULL);
      (void)jyt_write_all_fd_cstr(fd, refusal, refusal_len);
      atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed);
      break;
    }
    void *req_region = jyt_region_push_turn();
    long prev_budget_ms = jyt_web_current_request_budget_ms;
    jyt_web_current_request_budget_ms = state->request_timeout_ms;
    JytValue response = jyt_nil();
    if (state->dispatch_takes_parsed && state->invoker == jyt_web_compiled_serve_invoker &&
        state->dispatch_fn.kind == JYT_CALLABLE && state->dispatch_fn.as.callable_value &&
        state->dispatch_fn.as.callable_value->entry) {
      JytValue parsed_req = jyt_web_parse_raw_buf((const unsigned char *)conn.buf, req_len,
                                                  peer_len ? peer : NULL, peer_len, worker_res, NULL);
      jyt_web_conn_consume(&conn, req_len);
      if (parsed_req.kind != JYT_NIL) {
        JytValue *argv[] = {
          jyt_llvm_box_value(jyt_value_clone(*thread_armed)),
          jyt_llvm_box_value(parsed_req),
        };
        JytValue *boxed = jyt_rt_callable_invoke_owned_argv(&state->dispatch_fn, argv, 2);
        response = jyt_runtime_take_boxed_value(boxed, jyt_nil());
      }
    } else {
      JytValue raw_val = jyt_string_from_range(conn.buf, req_len);
      jyt_web_conn_consume(&conn, req_len);
      JytValue peer_val = peer_len ? jyt_string_from_range(peer, peer_len) : jyt_nil();
      response = state->invoker ? state->invoker(state->dispatch_fn, thread_armed, &raw_val, &peer_val) : jyt_nil();
      jyt_value_release(raw_val);
      jyt_value_release(peer_val);
    }
    jyt_web_current_request_budget_ms = prev_budget_ms;
    if (response.kind == JYT_NIL) {
      jyt_region_pop_turn(req_region);
      atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed);
      const char *bad = "HTTP/1.1 400 Bad Request\r\ncontent-length: 0\r\nconnection: close\r\n\r\n";
      (void)jyt_write_all_fd_cstr(fd, bad, strlen(bad));
      break;
    }

    int keep = state->keepalive_enabled && client_keepalive;
    if (state->max_requests >= 0) keep = 0;

    int wrote = jyt_web_write_response_fd(fd, response, keep, state->date_header, state->read_timeout_ms);
    jyt_value_release(response);
    jyt_region_pop_turn(req_region);
    if (wrote) atomic_fetch_add_explicit(&state->completed, 1, memory_order_relaxed);
    else { atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed); break; }
    if (!keep) break;
  }
  free(conn.buf);
  close(fd);
}

/* BOUNDED POOL: an fd is queued only when idle > count (evaluated BEFORE the push) or a thread is being created; otherwise it is 503'd and closed, never queued. */

/* The cap is derived, never fixed: lowest of the RLIMIT_NOFILE, RLIMIT_AS and memory anchors wins; explicit option/env override it and the source is reported. */

/* Reserve taken off the top before the fraction (stdio, diagnostics file, listener, runtime slack); per-worker listeners are added at derivation time. */
#define JYT_WEB_CONN_FD_RESERVE 16

/* Fraction of AVAILABLE descriptors a connection flood may consume; the complement is the handlers' descriptor budget. */
#define JYT_WEB_CONN_FD_NUM 1
#define JYT_WEB_CONN_FD_DEN 2

/* Fraction of a FINITE RLIMIT_AS that reserved pool stacks may occupy. */
#define JYT_WEB_CONN_AS_NUM 1
#define JYT_WEB_CONN_AS_DEN 4

/* Fraction of the governing MEMORY limit (cgroup memory.max, else machine RAM) that reserved pool stacks may occupy. */
#define JYT_WEB_CONN_MEM_NUM 1
#define JYT_WEB_CONN_MEM_DEN 8

/* Last resort when NO fd limit can be read from any source; announced as a last resort, never as a derivation. */
#define JYT_WEB_CONN_CAP_LAST_RESORT 64

/* Sanity ceiling applied to EVERY source including explicit ones: 65536 threads at the default 1 MiB stack is 64 GiB of reserved address space. */
#define JYT_WEB_CONN_CAP_MAX     65536

/* Pool-thread stack, set EXPLICITLY rather than inherited; see the attr built in jyt_web_conn_pool_init. */
#define JYT_WEB_CONN_STACK_KB_DEFAULT 1024

/* How long a pool thread stays parked before retiring, so a spike does not leave `cap` threads resident forever. */
#define JYT_WEB_CONN_IDLE_MS_DEFAULT 10000

/* The cap and the reason for the cap must never be reported apart, so they travel as one value. */
typedef struct {
  long cap;             /* connections that may be served simultaneously */
  const char *source;   /* "option" | "env" | "derived" | "last_resort" */
  long limit;           /* the governing limit the derivation read, 0 = none read */
  const char *anchor;   /* which anchor bound it: "rlimit_nofile" | "address_space" | "" */
  long reserve;         /* descriptors held back before the fraction */
  long stack_kb;        /* per-thread stack, so the arithmetic is reproducible */
  int  clamped_max;     /* the sanity ceiling was hit */
} JytWebConnBound;

/* Resolved here rather than inside pool_init because the address-space anchor needs the stack size to size the cap. */
static long jyt_web_conn_stack_kb(void) {
  long stack_kb = JYT_WEB_CONN_STACK_KB_DEFAULT;
  const char *e = getenv("JYT_WEB_CONN_STACK_KB");
  if (e && e[0]) { long v = strtol(e, NULL, 10); if (v > 0) stack_kb = v; }
  return stack_kb;
}

/* Reads RLIMIT_NOFILE then _SC_OPEN_MAX; returns 0 for "could not determine", which the caller must announce rather than paper over. */
static long jyt_web_conn_fd_limit(void) {
  struct rlimit rl;
  if (getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur != RLIM_INFINITY && rl.rlim_cur > 0) {
    /* rlim_cur is the enforced value; Darwin's OPEN_MAX can exceed what a process may actually reach. */
    if (rl.rlim_cur > (rlim_t)LONG_MAX) return LONG_MAX;
    return (long)rl.rlim_cur;
  }
  long sc = sysconf(_SC_OPEN_MAX);
  if (sc > 0) return sc;
  return 0;
}

/* Precedence: explicit option, explicit env, a fraction of the governing limit, then a loudly-labelled last resort. */
static JytWebConnBound jyt_web_conn_resolve_bound(JytValue options, long workers, int evented) {
  JytWebConnBound b;
  memset(&b, 0, sizeof(b));
  b.source = "derived";
  b.anchor = "";
  b.stack_kb = jyt_web_conn_stack_kb();
  /* Read unconditionally so `limit` always means the governing limit AS OBSERVED and 0 means "could not determine", never "did not look". */
  b.limit = jyt_web_conn_fd_limit();

  long explicit_cap = jyt_web_int_key_or(options, "max_connections", 0);
  if (explicit_cap > 0) {
    b.cap = explicit_cap;
    b.source = "option";
  } else {
    const char *e = getenv("JYT_WEB_MAX_CONNECTIONS");
    if (e && e[0]) {
      long v = strtol(e, NULL, 10);
      if (v > 0) { b.cap = v; b.source = "env"; }
    }
  }

  if (b.cap <= 0) {
    /* DERIVED. Reserve comes off the top, then the fraction. */
    long limit = b.limit;
    if (limit <= 0) {
      b.cap = JYT_WEB_CONN_CAP_LAST_RESORT;
      b.source = "last_resort";
      b.anchor = "";
    } else {
      b.reserve = JYT_WEB_CONN_FD_RESERVE + workers;
      long available = limit - b.reserve;
      if (available < 1) available = 1;
      b.cap = (available * JYT_WEB_CONN_FD_NUM) / JYT_WEB_CONN_FD_DEN;
      b.anchor = "rlimit_nofile";
      /* Evented connections occupy ~4 KB of slab state instead of a per-connection thread stack. */
      unsigned long long per_conn = evented ? 4096ull : ((unsigned long long)b.stack_kb * 1024ull);
      /* SECOND ANCHOR: a finite address-space limit; inert when infinite. */
      struct rlimit as;
      if (per_conn > 0 && getrlimit(RLIMIT_AS, &as) == 0 &&
          as.rlim_cur != RLIM_INFINITY && as.rlim_cur > 0) {
        unsigned long long budget =
          ((unsigned long long)as.rlim_cur / JYT_WEB_CONN_AS_DEN) * JYT_WEB_CONN_AS_NUM;
        long as_cap = (long)(budget / per_conn);
        if (as_cap < b.cap) { b.cap = as_cap; b.anchor = "address_space"; }
      }
      /* THIRD ANCHOR: the governing memory limit, the same source the shed thresholds read; this is the anchor that binds on an ordinary box. */
      long mem_total = jyt_memory_total_bytes_builtin();
      if (per_conn > 0 && mem_total > 0) {
        unsigned long long budget =
          ((unsigned long long)mem_total / JYT_WEB_CONN_MEM_DEN) * JYT_WEB_CONN_MEM_NUM;
        long mem_cap = (long)(budget / per_conn);
        if (mem_cap < b.cap) { b.cap = mem_cap; b.anchor = "memory_limit"; }
      }
    }
  }

  if (b.cap > JYT_WEB_CONN_CAP_MAX) { b.cap = JYT_WEB_CONN_CAP_MAX; b.clamped_max = 1; }
  /* A cap of zero is not a policy, so the floor is one served connection. */
  if (b.cap < 1) b.cap = 1;
  return b;
}

typedef struct JytWebConnPool {
  pthread_mutex_t mutex;
  pthread_cond_t  work;        /* an fd was queued, or stop was set */
  pthread_cond_t  drained;     /* live reached 0 */
  int  *fds;                   /* ring buffer of handed-off fds, capacity cap */
  long cap;
  long head;                   /* ring read cursor */
  long count;                  /* fds queued but not yet picked up */
  long idle;                   /* threads parked in cond wait */
  long live;                   /* threads created and not yet exited */
  long idle_ms;
  int  stop;
  int  ready;                  /* init succeeded */
  pthread_attr_t attr;
  JytWebServeState *state;
} JytWebConnPool;

static const char jyt_web_connection_busy[] =
  "HTTP/1.1 503 Service Unavailable\r\ncontent-length: 0\r\nconnection: close\r\nretry-after: 1\r\n\r\n";

static ssize_t jyt_web_send_socket(int fd, const char *data, size_t length) {
  int flags = 0;
#ifdef MSG_NOSIGNAL
  flags = MSG_NOSIGNAL;
#endif
  ssize_t sent;
  do { sent = send(fd, data, length, flags); } while (sent < 0 && errno == EINTR);
  return sent;
}

static void jyt_web_refuse_connection(int fd) {
  size_t sent = 0;
  while (sent < sizeof(jyt_web_connection_busy) - 1) {
    ssize_t n = jyt_web_send_socket(fd, jyt_web_connection_busy + sent, sizeof(jyt_web_connection_busy) - 1 - sent);
    if (n <= 0) break;
    sent += (size_t)n;
  }
  close(fd);
}

/* Each serving worker calls its own isolated copy of the resource hooks. A hook such as bind(open, spec) carries
 * plain-refcount captures, so one callable shared by every worker thread loses refcount updates and frees the
 * captured record under load. */
typedef struct {
  JytValue open;
  JytValue close;
} JytWebWorkerHooks;

static JytWebWorkerHooks jyt_web_worker_hooks_take(const JytWebServeState *state) {
  JytWebWorkerHooks hooks = { jyt_nil(), jyt_nil() };
  if (state->resource_open) hooks.open = jyt_value_copy_isolated(*state->resource_open);
  if (state->resource_close) hooks.close = jyt_value_copy_isolated(*state->resource_close);
  return hooks;
}

static void jyt_web_worker_hooks_release(JytWebWorkerHooks *hooks) {
  jyt_value_release(hooks->open);
  jyt_value_release(hooks->close);
  hooks->open = jyt_nil();
  hooks->close = jyt_nil();
}

static int jyt_web_worker_resource_open(JytWebServeState *state, const JytWebWorkerHooks *hooks, JytValue *armed) {
  JytValue resource = jyt_nil();
  if (!jyt_web_call_resource_hook(hooks->open, NULL, &resource)) {
    fprintf(stderr, "hey: Web.serve worker resource open failed; answering 503\n");
    atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed);
    return 0;
  }
  jyt_json_object_set_take(armed->as.json_value, "worker_resource", resource);
  return 1;
}

static void jyt_web_worker_resource_close(JytWebServeState *state, const JytWebWorkerHooks *hooks, JytValue armed) {
  const JytValue *resource = jyt_web_borrow_key_ref(armed, "worker_resource");
  if (!jyt_web_call_resource_hook(hooks->close, resource, NULL)) {
    fprintf(stderr, "hey: Web.serve worker resource close failed\n");
    atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed);
  }
}

static void *jyt_web_conn_thread_main(void *arg) {
  jyt_safepoint_thread_start();
  JytWebConnPool *pool = (JytWebConnPool *)arg;
  JytWebServeState *state = pool->state;
  jyt_alloc_shard_bind_thread();
  JytValue thread_armed = jyt_value_copy_isolated(state->armed);
  JytWebWorkerHooks hooks = jyt_web_worker_hooks_take(state);
  int resource_opened = 0;
  int idle_collected = 1;
  pthread_mutex_lock(&pool->mutex);
  for (;;) {
    if (pool->count > 0) {
      int fd = pool->fds[pool->head];
      pool->head = (pool->head + 1) % pool->cap;
      pool->count--;
      pthread_mutex_unlock(&pool->mutex);
      if (state->resource_open && !resource_opened) {
        if (!jyt_web_worker_resource_open(state, &hooks, &thread_armed)) {
          jyt_web_refuse_connection(fd);
          pthread_mutex_lock(&pool->mutex);
          break;
        }
        resource_opened = 1;
      }
      atomic_fetch_add_explicit(&state->conns_live, 1, memory_order_relaxed);
      jyt_web_serve_connection(state, &thread_armed, fd);
      atomic_fetch_sub_explicit(&state->conns_live, 1, memory_order_relaxed);
      idle_collected = 0;
      pthread_mutex_lock(&pool->mutex);
      continue;
    }
    if (pool->stop) break;
    if (!idle_collected) {
      idle_collected = 1;
      pthread_mutex_unlock(&pool->mutex);
      jyt_thread_idle_collect();
      pthread_mutex_lock(&pool->mutex);
      continue;
    }
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_sec  += (time_t)(pool->idle_ms / 1000);
    ts.tv_nsec += (long)(pool->idle_ms % 1000) * 1000000L;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_nsec -= 1000000000L; ts.tv_sec += 1; }
    pool->idle++;
    int rc = pthread_cond_timedwait(&pool->work, &pool->mutex, &ts);
    pool->idle--;
    if (rc == ETIMEDOUT && pool->count == 0 && !pool->stop) break;
  }
  if (resource_opened) {
    /* Count the retiring owner against the cap until close finishes. */
    pthread_mutex_unlock(&pool->mutex);
    jyt_web_worker_resource_close(state, &hooks, thread_armed);
    jyt_value_release(thread_armed);
    pthread_mutex_lock(&pool->mutex);
  }
  pool->live--;
  atomic_store_explicit(&state->conn_threads, pool->live, memory_order_relaxed);
  if (pool->live == 0) pthread_cond_broadcast(&pool->drained);
  pthread_mutex_unlock(&pool->mutex);
  if (!resource_opened) jyt_value_release(thread_armed);
  jyt_web_worker_hooks_release(&hooks);
  return NULL;
}

/* Returns 1 when the pool has taken ownership of fd, 0 when the caller must refuse it (503 + close). */
static int jyt_web_conn_pool_submit(JytWebConnPool *pool, int fd) {
  if (!pool || !pool->ready) return 0;
  pthread_mutex_lock(&pool->mutex);
  if (pool->stop) { pthread_mutex_unlock(&pool->mutex); return 0; }
  /* Queue invariant on the PRE-push count: a parked thread not already spoken for by an earlier queued fd. */
  int have_waiter = (pool->idle > pool->count);
  if (!have_waiter && pool->live >= pool->cap) {
    pthread_mutex_unlock(&pool->mutex);
    return 0;                                   /* AT CAP: refuse loudly */
  }
  if (pool->count >= pool->cap) {               /* ring full; unreachable given the invariant */
    pthread_mutex_unlock(&pool->mutex);
    return 0;
  }
  pool->fds[(pool->head + pool->count) % pool->cap] = fd;
  pool->count++;
  if (have_waiter) {
    pthread_cond_signal(&pool->work);
    pthread_mutex_unlock(&pool->mutex);
    return 1;
  }
  pool->live++;
  atomic_store_explicit(&pool->state->conn_threads, pool->live, memory_order_relaxed);
  if (pool->live > atomic_load_explicit(&pool->state->conn_threads_peak, memory_order_relaxed))
    atomic_store_explicit(&pool->state->conn_threads_peak, pool->live, memory_order_relaxed);
  pthread_t th;
  atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
  int rc = pthread_create(&th, &pool->attr, jyt_web_conn_thread_main, pool);
  if (rc != 0) {
    /* The push and this undo happen under one unbroken hold of the mutex, so nothing can have consumed the fd. */
    pool->count--;
    pool->live--;
    atomic_store_explicit(&pool->state->conn_threads, pool->live, memory_order_relaxed);
    pthread_mutex_unlock(&pool->mutex);
    return 0;
  }
  pthread_mutex_unlock(&pool->mutex);
  return 1;
}

static int jyt_web_conn_pool_init(JytWebConnPool *pool, JytWebServeState *state,
                                  long cap, long stack_kb) {
  memset(pool, 0, sizeof(*pool));
  pool->state = state;
  pool->cap = cap;
  pool->idle_ms = JYT_WEB_CONN_IDLE_MS_DEFAULT;
  { const char *e = getenv("JYT_WEB_CONN_IDLE_MS");
    if (e && e[0]) { long v = strtol(e, NULL, 10); if (v >= 100) pool->idle_ms = v; } }
  pool->fds = (int *)calloc((size_t)cap, sizeof(int));
  if (!pool->fds) return 0;
  if (pthread_mutex_init(&pool->mutex, NULL) != 0) { free(pool->fds); pool->fds = NULL; return 0; }
  if (pthread_cond_init(&pool->work, NULL) != 0) { pthread_mutex_destroy(&pool->mutex); free(pool->fds); pool->fds = NULL; return 0; }
  if (pthread_cond_init(&pool->drained, NULL) != 0) { pthread_cond_destroy(&pool->work); pthread_mutex_destroy(&pool->mutex); free(pool->fds); pool->fds = NULL; return 0; }
  pthread_attr_init(&pool->attr);
  /* Threads are DETACHED (any may retire on its idle timeout), so shutdown waits on `drained` until live reaches 0 instead of joining. */
  pthread_attr_setdetachstate(&pool->attr, PTHREAD_CREATE_DETACHED);
  /* Stack is set explicitly, never inherited: at cap 1024 an inherited 64 MB RLIMIT_STACK reserves 64 GB, so 1 MiB is pinned (override JYT_WEB_CONN_STACK_KB). */
  size_t stack_bytes = (size_t)stack_kb * 1024u;
  if (stack_bytes < (size_t)PTHREAD_STACK_MIN) stack_bytes = (size_t)PTHREAD_STACK_MIN;
  if (pthread_attr_setstacksize(&pool->attr, stack_bytes) != 0) {
    /* Announce a rejected stack size loudly: threads then run on the inherited default and the cap no longer bounds address space. */
    fprintf(stderr, "hey: web connection pool could not set a %zu-byte thread stack; "
                    "falling back to the platform default (set JYT_WEB_CONN_STACK_KB to a "
                    "page-aligned value the platform accepts)\n", stack_bytes);
    fflush(stderr);
  }
  pool->ready = 1;
  return 1;
}

/* Stop admitting, drain in-flight connections, and wait for every pool thread; called after the acceptors joined, so no submit can race it. */
static void jyt_web_conn_pool_shutdown(JytWebConnPool *pool) {
  if (!pool || !pool->ready) return;
  pthread_mutex_lock(&pool->mutex);
  pool->stop = 1;
  pthread_cond_broadcast(&pool->work);
  while (pool->live > 0) pthread_cond_wait(&pool->drained, &pool->mutex);
  pthread_mutex_unlock(&pool->mutex);
  pool->ready = 0;
  pthread_attr_destroy(&pool->attr);
  pthread_cond_destroy(&pool->drained);
  pthread_cond_destroy(&pool->work);
  pthread_mutex_destroy(&pool->mutex);
  free(pool->fds);
  pool->fds = NULL;
}

static void *jyt_web_worker_main(void *arg) {
  jyt_safepoint_thread_start();
  JytWebWorkerArg *warg = (JytWebWorkerArg *)arg;
  JytWebServeState *state = warg->state;
  int listen_fd = warg->listen_fd;
  /* Bind a process-wide alloc shard id here, not a pool-local index (it would collide with the actor pool's 0..N-1); covers what the accept loop allocates. */
  jyt_alloc_shard_bind_thread();
  /* Liveness accounting for the stage-(d) self-log: exactly one increment and one decrement per worker, never on the request path. */
  atomic_fetch_add_explicit(&state->workers_live, 1, memory_order_relaxed);
  for (;;) {
    if (state->max_requests >= 0 &&
        atomic_load_explicit(&state->accepted, memory_order_relaxed) >= state->max_requests) break;
    /* Bounded poll timeout so a worker can observe the finite cap and exit with no connection arriving; per-worker SO_REUSEPORT wakes exactly one worker. */
    struct pollfd pfd = { listen_fd, POLLIN, 0 };
    int ready;
    do { ready = poll(&pfd, 1, 100); } while (ready < 0 && errno == EINTR);
    if (ready <= 0) continue;
    struct sockaddr_storage addr;
    socklen_t addr_len = sizeof(addr);
    int fd;
    do { fd = jyt_accept_cloexec(listen_fd, (struct sockaddr *)&addr, &addr_len); } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) continue;  /* lost the accept race */
      atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed);
      continue;
    }
    /* SO_NOSIGPIPE here, the one choke point every accepted socket passes, and not in jyt_web_serve_connection: the two 503 refusal writes below use the fd first. */
    jyt_web_socket_suppress_sigpipe(fd);
    /* Stage-(d) shed: one relaxed read of a single-writer flag per accepted connection, never per request; above the soft watermark refuse with a static 503 string. */
    if (atomic_load_explicit(&jyt_web_shed_active, memory_order_relaxed)) {
      jyt_web_refuse_connection(fd);
      atomic_fetch_add_explicit(&state->shed_rejected, 1, memory_order_relaxed);
      continue;
    }
    /* Claim an accept slot; over the finite maximum, close without serving and stop. */
    long prev = atomic_fetch_add_explicit(&state->accepted, 1, memory_order_relaxed);
    if (state->max_requests >= 0 && prev >= state->max_requests) {
      atomic_fetch_sub_explicit(&state->accepted, 1, memory_order_relaxed);
      close(fd);
      break;
    }
    /* Hand off and return to accept(): `workers` no longer caps simultaneously served connections, and an over-cap connection is 503'd and closed, never left unread. */
    if (!jyt_web_conn_pool_submit(state->conn_pool, fd)) {
      jyt_web_refuse_connection(fd);
      atomic_fetch_add_explicit(&state->conn_rejected, 1, memory_order_relaxed);
    }
  }
  atomic_fetch_sub_explicit(&state->workers_live, 1, memory_order_relaxed);
  return NULL;
}

static int jyt_web_parse_listener_addr(const char *host, long port, struct sockaddr_storage *out,
                                       socklen_t *len_out, int *v6_wildcard_out) {
  memset(out, 0, sizeof(*out));
  if (v6_wildcard_out) *v6_wildcard_out = 0;
  if (port < 0 || port > 65535) return 0;
  if (!host || host[0] == '\0' || strcmp(host, "127.0.0.1") == 0 || strcmp(host, "localhost") == 0) {
    struct sockaddr_in *in = (struct sockaddr_in *)out;
    in->sin_family = AF_INET;
    in->sin_addr.s_addr = htonl(0x7f000001u);
    in->sin_port = htons((uint16_t)port);
    if (len_out) *len_out = sizeof(*in);
    return 1;
  }
  if (strcmp(host, "0.0.0.0") == 0) {
    struct sockaddr_in *in = (struct sockaddr_in *)out;
    in->sin_family = AF_INET;
    in->sin_addr.s_addr = htonl(INADDR_ANY);
    in->sin_port = htons((uint16_t)port);
    if (len_out) *len_out = sizeof(*in);
    return 1;
  }
  {
    struct sockaddr_in *in = (struct sockaddr_in *)out;
    if (inet_pton(AF_INET, host, &in->sin_addr) == 1) {
      in->sin_family = AF_INET;
      in->sin_port = htons((uint16_t)port);
      if (len_out) *len_out = sizeof(*in);
      return 1;
    }
  }
  char unbracketed[INET6_ADDRSTRLEN + 4];
  const char *v6_host = host;
  if (host[0] == '[') {
    const char *close_br = strchr(host + 1, ']');
    if (!close_br || close_br[1] != '\0') return 0;
    size_t n = (size_t)(close_br - (host + 1));
    if (n == 0 || n >= sizeof(unbracketed)) return 0;
    memcpy(unbracketed, host + 1, n);
    unbracketed[n] = '\0';
    v6_host = unbracketed;
  }
  {
    struct sockaddr_in6 *in6 = (struct sockaddr_in6 *)out;
    memset(in6, 0, sizeof(*in6));
    if (inet_pton(AF_INET6, v6_host, &in6->sin6_addr) == 1) {
      in6->sin6_family = AF_INET6;
      in6->sin6_port = htons((uint16_t)port);
      if (len_out) *len_out = sizeof(*in6);
      if (v6_wildcard_out && strcmp(v6_host, "::") == 0) *v6_wildcard_out = 1;
      return 1;
    }
  }
  return 0;
}

static const char *jyt_web_unix_path_from_host(const char *host) {
  if (!host) return NULL;
  if (strncmp(host, "unix://", 7) == 0) return host + 7;
  if (strncmp(host, "unix:", 5) == 0) return host + 5;
  return NULL;
}

static int jyt_web_unix_path_valid(const char *path, char *error, size_t error_len) {
#if defined(_WIN32)
  (void)path;
  snprintf(error, error_len, "unix domain sockets are not supported on Windows");
  return 0;
#else
  if (!path || path[0] == '\0') {
    snprintf(error, error_len, "unix socket path must not be empty");
    return 0;
  }
  size_t len = strlen(path);
  if (len >= sizeof(((struct sockaddr_un *)0)->sun_path)) {
    snprintf(error, error_len, "unix socket path exceeds platform limit (%zu bytes)",
             sizeof(((struct sockaddr_un *)0)->sun_path) - 1u);
    return 0;
  }
  return 1;
#endif
}

static int jyt_web_bind_unix_listener(const char *path, char *error, size_t error_len) {
  if (!jyt_web_unix_path_valid(path, error, error_len)) return -1;
#if defined(_WIN32)
  return -1;
#else
  struct stat st;
  if (lstat(path, &st) == 0) {
    if (!S_ISSOCK(st.st_mode)) {
      snprintf(error, error_len, "refusing to replace non-socket path: %s", path);
      return -1;
    }
    if (unlink(path) != 0 && errno != ENOENT) {
      snprintf(error, error_len, "failed to remove stale unix socket %s: %s", path, strerror(errno));
      return -1;
    }
  }
  int fd = jyt_socket_cloexec(AF_UNIX, SOCK_STREAM, 0);
  if (fd < 0) { snprintf(error, error_len, "socket(AF_UNIX) failed: %s", strerror(errno)); return -1; }
  struct sockaddr_un un;
  memset(&un, 0, sizeof(un));
  un.sun_family = AF_UNIX;
  size_t len = strlen(path);
  memcpy(un.sun_path, path, len + 1u);
  if (bind(fd, (struct sockaddr *)&un, (socklen_t)sizeof(un)) != 0) {
    snprintf(error, error_len, "bind(%s) failed: %s", path, strerror(errno));
    close(fd);
    return -1;
  }
  if (listen(fd, JYT_LISTEN_BACKLOG) != 0) {
    snprintf(error, error_len, "listen(%s) failed: %s", path, strerror(errno));
    close(fd);
    (void)unlink(path);
    return -1;
  }
  return fd;
#endif
}

static int jyt_web_bind_listener(const char *host, long port, char *error, size_t error_len, long *actual_port, int reuseport) {
  struct sockaddr_storage storage;
  socklen_t addr_len = 0;
  int v6_wildcard = 0;
  if (!jyt_web_parse_listener_addr(host, port, &storage, &addr_len, &v6_wildcard)) {
    snprintf(error, error_len, "unsupported host for Web.serve: %s", host ? host : "");
    return -1;
  }
  int fd = jyt_socket_cloexec((int)storage.ss_family, SOCK_STREAM, 0);
  if (fd < 0) { snprintf(error, error_len, "socket failed: %s", strerror(errno)); return -1; }
  int yes = 1;
  setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
#ifdef IPV6_V6ONLY
  if (storage.ss_family == AF_INET6 && v6_wildcard) {
    int v6only = 0;
    (void)setsockopt(fd, IPPROTO_IPV6, IPV6_V6ONLY, &v6only, sizeof(v6only));
  }
#endif
  /* Per-worker SO_REUSEPORT listeners avoid the single-listener thundering herd where the kernel load-balances (Linux); best-effort, falls back to shared. */
#ifdef SO_REUSEPORT
  if (reuseport) setsockopt(fd, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));
#else
  (void)reuseport;
#endif
  if (bind(fd, (struct sockaddr *)&storage, addr_len) != 0) { snprintf(error, error_len, "bind failed: %s", strerror(errno)); close(fd); return -1; }
  if (listen(fd, JYT_LISTEN_BACKLOG) != 0) { snprintf(error, error_len, "listen failed: %s", strerror(errno)); close(fd); return -1; }
  struct sockaddr_storage bound;
  socklen_t len = sizeof(bound);
  if (getsockname(fd, (struct sockaddr *)&bound, &len) == 0 && actual_port) {
    if (bound.ss_family == AF_INET6) *actual_port = ntohs(((struct sockaddr_in6 *)&bound)->sin6_port);
    else if (bound.ss_family == AF_INET) *actual_port = ntohs(((struct sockaddr_in *)&bound)->sin_port);
  }
  return fd;
}

#define JYT_WEB_SERVE_MAX_REQUEST_BYTES(serve) \
  ((serve)->max_request_bytes ? (serve)->max_request_bytes : JYT_WEB_REQUEST_MAX_BYTES)

static const char *jyt_ready_backend_name(void) {
#if defined(__linux__)
  return "epoll";
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  return "kqueue";
#else
  return NULL;
#endif
}

#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
static int jyt_ready_open(void) {
#if defined(__linux__)
  return epoll_create1(EPOLL_CLOEXEC);
#else
  int queue = kqueue();
  if (queue < 0) return -1;
  if (fcntl(queue, F_SETFD, FD_CLOEXEC) == 0) return queue;
  int saved_errno = errno;
  close(queue);
  errno = saved_errno;
  return -1;
#endif
}
#endif

#include "jyt_runtime_web_shard_loop.inc"
#include "jyt_runtime_web_uring.inc"

JytValue jyt_web_serve_pal_with_invoker(JytValue dispatch_fn, JytValue armed, JytValue capture_peer,
                                        JytValue options, JytWebServeDispatchFn invoker) {
  const JytValue *hooks = jyt_web_borrow_key_ref(options, "worker_resource");
  const JytValue *resource_open = NULL;
  const JytValue *resource_close = NULL;
  if (hooks) {
    resource_open = jyt_web_borrow_key_ref(*hooks, "open");
    resource_close = jyt_web_borrow_key_ref(*hooks, "close");
    if (!jyt_web_compiled_callable_accepts(resource_open, 0) ||
        !jyt_web_compiled_callable_accepts(resource_close, 1) ||
        armed.kind != JYT_JSON || !armed.as.json_value ||
        jyt_web_int_key_or(options, "max_connections", 0) <= 0) {
      return jyt_result_error_cstr("invalid_worker_resource",
        "Web.serve worker_resource needs open/0, close/1, and an explicit positive max_connections");
    }
  }
  size_t max_request_bytes = JYT_WEB_REQUEST_MAX_BYTES;
  const JytValue *max_req_ref = jyt_web_borrow_key_ref(options, "max_request_bytes");
  const JytValue *max_body_ref = jyt_web_borrow_key_ref(options, "max_body_bytes");
  if (max_body_ref && max_body_ref->kind != JYT_NIL) {
    if (max_body_ref->kind != JYT_INT || max_body_ref->as.int_value <= 0) {
      return jyt_result_error_cstr("invalid_max_body_bytes",
        "Web.serve max_body_bytes must be a positive integer");
    }
  }
  if (max_req_ref && max_req_ref->kind != JYT_NIL) {
    if (max_req_ref->kind != JYT_INT || max_req_ref->as.int_value <= 0) {
      return jyt_result_error_cstr("invalid_max_request_bytes",
        "Web.serve max_request_bytes must be a positive integer");
    }
    max_request_bytes = (size_t)max_req_ref->as.int_value;
  } else {
    const char *env_max = getenv("JYT_WEB_MAX_REQUEST_BYTES");
    if (env_max && env_max[0]) {
      long parsed_max = strtol(env_max, NULL, 10);
      if (parsed_max > 0) max_request_bytes = (size_t)parsed_max;
    }
    if (max_body_ref && max_body_ref->kind == JYT_INT && max_body_ref->as.int_value > 0) {
      size_t body_limit = (size_t)max_body_ref->as.int_value;
      size_t needed = (body_limit <= SIZE_MAX - 65536u) ? (body_limit + 65536u) : SIZE_MAX;
      if (needed > max_request_bytes) max_request_bytes = needed;
    }
  }
  int date_header = 0;
  const JytValue *date_hdr_ref = jyt_web_borrow_key_ref(options, "date_header");
  if (date_hdr_ref && date_hdr_ref->kind == JYT_BOOL && date_hdr_ref->as.bool_value) date_header = 1;
  char *requested_backend = jyt_web_owned_string_key(options, "backend");
  if (!requested_backend) {
    const char *env_backend = getenv("JYT_WEB_BACKEND");
    if (env_backend && env_backend[0]) requested_backend = jyt_strdup(env_backend);
  }
  int named_backend = requested_backend != NULL;
  const char *readiness_backend = jyt_ready_backend_name();
  int has_handler_workers_opt = jyt_web_borrow_key_ref(options, "handler_workers") != NULL;
  int auto_backend = (!requested_backend) || strcmp(requested_backend, "auto") == 0;
  int want_poll = requested_backend && strcmp(requested_backend, "poll") == 0;
  int want_uring = requested_backend && strcmp(requested_backend, "io_uring") == 0;
  int use_uring = 0;
  int use_readiness = 0;
  if (want_poll) {
    use_readiness = 0;
  } else if (want_uring) {
#if defined(__linux__)
    if (!jyt_web_uring_available()) {
      free(requested_backend);
      return jyt_result_error_cstr("web_backend_open_failed", "Web.serve io_uring backend is unavailable on this Linux kernel or seccomp profile");
    }
    use_readiness = 1;
    use_uring = 1;
#else
    free(requested_backend);
    return jyt_result_error_cstr("web_backend_unavailable", "Web.serve backend is unavailable on this platform");
#endif
  } else if (auto_backend) {
    use_readiness = readiness_backend != NULL;
#if defined(JYT_WEB_URING_SUPPORTED)
    if (use_readiness && jyt_web_uring_available()) use_uring = 1;
#endif
  } else if (readiness_backend && strcmp(requested_backend, readiness_backend) == 0) {
    use_readiness = 1;
  } else {
    free(requested_backend);
    return jyt_result_error_cstr("web_backend_unavailable", "Web.serve backend is unavailable on this platform");
  }
  free(requested_backend);
  char *host = jyt_web_owned_string_key(options, "host");
  if (!host) host = jyt_strdup("127.0.0.1");
  char *unix_opt = jyt_web_owned_string_key(options, "unix_socket");
  const char *unix_path = unix_opt ? unix_opt : jyt_web_unix_path_from_host(host);
  long port = unix_path ? 0 : jyt_web_int_key_or(options, "port", 3072);
  long workers = jyt_web_int_key_or(options, "workers", 0);
  if (workers <= 0) workers = (long)jyt_default_worker_count();
  if (workers < 1) workers = 1;
  if (workers > 64) workers = 64;
  long handler_workers = jyt_web_int_key_or(options, "handler_workers", workers);
  if (handler_workers < 1) handler_workers = 1;
  if (handler_workers > 64) handler_workers = 64;
  if (use_readiness && has_handler_workers_opt) workers = handler_workers;
  long max_requests = -1;
  JytValue max_value = jyt_json_get_key_borrowed(&options, "max_requests");
  if (max_value.kind == JYT_INT) max_requests = max_value.as.int_value;
  jyt_value_release(max_value);
  const char *backend = !use_readiness ? "poll" : (use_uring ? "io_uring" : readiness_backend);
  const char *scheduler = !use_readiness ? "poll-worker-pool" : "readiness-event-loop";
  long read_timeout_ms = jyt_web_int_key_or(options, "read_timeout_ms", 5000);
  long request_timeout_ms = jyt_web_int_key_or(options, "request_timeout_ms", -1);
  if (request_timeout_ms < 0) {
    const char *e = getenv("JYT_WEB_REQUEST_TIMEOUT_MS");
    if (e && *e) {
      char *end = NULL;
      long v = strtol(e, &end, 10);
      if (end && *end == '\0' && v >= 0) request_timeout_ms = v;
    }
  }
  if (request_timeout_ms < 0) request_timeout_ms = JYT_WEB_REQUEST_BUDGET_DEFAULT_MS;

  int keepalive_enabled = 1;
  { const char *e = getenv("JYT_WEB_KEEPALIVE"); if (e && e[0] == '0' && e[1] == '\0') keepalive_enabled = 0; }
#ifdef __APPLE__
  int want_reuseport = 0;
#else
  int want_reuseport = 1;
#endif
  { const char *e = getenv("JYT_WEB_REUSEPORT");
    if (e && e[0] == '0' && e[1] == '\0') want_reuseport = 0;
    else if (e && e[0] == '1' && e[1] == '\0') want_reuseport = 1; }
  long keepalive_idle_ms = 5000;
  { const char *e = getenv("JYT_WEB_KEEPALIVE_IDLE_MS"); if (e && e[0]) { long v = strtol(e, NULL, 10); if (v > 0) keepalive_idle_ms = v; } }

  JytWebConnBound bound = jyt_web_conn_resolve_bound(options, workers, use_readiness);
  if (handler_workers > bound.cap) handler_workers = bound.cap;
  if (use_readiness && (has_handler_workers_opt || resource_open != NULL) && workers > bound.cap) {
    workers = bound.cap;
  }

  if (max_requests == 0) {
    const JytValue *listener_opt = jyt_web_borrow_key_ref(options, "listener");
    const char *addr_family = "ipv4";
    if (!listener_opt || listener_opt->kind != JYT_JSON) {
      if (unix_path) {
        char uerr[256] = {0};
        if (!jyt_web_unix_path_valid(unix_path, uerr, sizeof(uerr))) {
          free(unix_opt);
          free(host);
          return jyt_result_error_cstr("web_bind_invalid_host", uerr);
        }
        addr_family = "unix";
      } else {
        struct sockaddr_storage dry_addr;
        socklen_t dry_len = 0;
        long dry_port = (port >= 0 && port <= 65535) ? port : -1;
        if (!jyt_web_parse_listener_addr(host, dry_port, &dry_addr, &dry_len, NULL)) {
          free(unix_opt);
          free(host);
          return jyt_result_error_cstr("web_bind_invalid_host", "unsupported host for Web.serve");
        }
        if (dry_addr.ss_family == AF_INET6) addr_family = "ipv6";
      }
    }
    JytJsonObject *service = jyt_json_object_new();
    jyt_json_object_set_take(service, "kind", jyt_string("web_service"));
    jyt_json_object_set_take(service, "host", jyt_string(host));
    jyt_json_object_set_take(service, "port", jyt_int(port));
    jyt_json_object_set_take(service, "address_family", jyt_string(addr_family));
    if (unix_path) jyt_json_object_set_take(service, "unix_socket", jyt_string(unix_path));
    jyt_json_object_set_take(service, "workers", jyt_int(workers));
    jyt_json_object_set_take(service, "started", jyt_bool(1));
    jyt_json_object_set_take(service, "boundary", jyt_string("serve"));
    jyt_json_object_set_take(service, "scheduler", jyt_string(scheduler));
    if (named_backend) jyt_json_object_set_take(service, "backend", jyt_string(backend));
    if (use_readiness && (has_handler_workers_opt || resource_open != NULL)) {
      jyt_json_object_set_take(service, "handler_workers", jyt_int(handler_workers));
    }
    jyt_json_object_set_take(service, "parallel_io", jyt_bool(workers > 1));
    jyt_json_object_set_take(service, "accepted", jyt_int(0));
    jyt_json_object_set_take(service, "completed", jyt_int(0));
    jyt_json_object_set_take(service, "max_connections", jyt_int(bound.cap));
    jyt_json_object_set_take(service, "max_connections_source", jyt_string(bound.source));
    jyt_json_object_set_take(service, "max_connections_limit", jyt_int(bound.limit));
    jyt_json_object_set_take(service, "max_request_bytes", jyt_int((long)max_request_bytes));
    jyt_json_object_set_take(service, "dry_start", jyt_bool(1));
    free(unix_opt);
    free(host);
    return jyt_result_ok_take(jyt_json_value_take(service));
  }

  JytValue listener_value = jyt_json_get_key_borrowed(&options, "listener");
  int listen_fd = -1;
  int close_listener = 1;
  long actual_port = port;
  int per_worker_listeners = 0;
  int bound_unix = 0;
  int *worker_fds = (int *)calloc((size_t)workers, sizeof(int));
  if (!worker_fds) { fprintf(stderr, "hey: out of memory\n"); exit(1); }
  if (listener_value.kind == JYT_JSON) {
    listen_fd = jyt_net_fd_from_value(listener_value);
    actual_port = jyt_object_field_int(listener_value, "port", port);
    close_listener = 1;
    for (long i = 0; i < workers; i++) worker_fds[i] = listen_fd;
  } else if (unix_path) {
    char error[256] = {0};
    listen_fd = jyt_web_bind_unix_listener(unix_path, error, sizeof(error));
    if (listen_fd < 0) {
      fprintf(stderr, "hey: Web.serve could not bind unix socket %s: %s\n", unix_path, error);
      fflush(stderr);
      free(worker_fds); free(unix_opt); free(host);
      jyt_value_release(listener_value);
      exit(1);
    }
    actual_port = 0;
    bound_unix = 1;
    snprintf(jyt_web_bound_unix_path, sizeof(jyt_web_bound_unix_path), "%s", unix_path);
    for (long i = 0; i < workers; i++) worker_fds[i] = listen_fd;
  } else {
    char error[256] = {0};
    int use_per_worker = want_reuseport && port > 0 && workers > 1;
    if (use_per_worker) {
      long probe_port = port;
      int probe = jyt_web_bind_listener(host, port, error, sizeof(error), &probe_port, 0);
      if (probe < 0) {
        fprintf(stderr, "hey: Web.serve could not bind %s:%ld: %s\n", host ? host : "127.0.0.1", port, error);
        fflush(stderr);
        free(worker_fds); free(unix_opt); free(host);
        jyt_value_release(listener_value);
        exit(1);
      }
      close(probe);
      int ok_all = 1;
      for (long i = 0; i < workers; i++) {
        long ap = port;
        int f = jyt_web_bind_listener(host, port, error, sizeof(error), &ap, 1);
        if (f < 0) { ok_all = 0; break; }
        worker_fds[i] = f;
        if (i == 0) { actual_port = ap; listen_fd = f; }
      }
      if (!ok_all) {
        fprintf(stderr, "hey: Web.serve could not bind %s:%ld: %s\n", host ? host : "127.0.0.1", port, error);
        fflush(stderr);
        free(worker_fds); free(unix_opt); free(host);
        jyt_value_release(listener_value);
        exit(1);
      }
      per_worker_listeners = 1;
    } else {
      listen_fd = jyt_web_bind_listener(host, port, error, sizeof(error), &actual_port, 0);
      if (listen_fd < 0) {
        fprintf(stderr, "hey: Web.serve could not bind %s:%ld: %s\n", host ? host : "127.0.0.1", port, error);
        fflush(stderr);
        free(worker_fds); free(unix_opt); free(host);
        jyt_value_release(listener_value);
        exit(1);
      }
      for (long i = 0; i < workers; i++) worker_fds[i] = listen_fd;
    }
  }
  jyt_value_release(listener_value);
  for (long i = 0; i < workers; i++) {
    if (i > 0 && worker_fds[i] == worker_fds[0]) continue;
    int fl = fcntl(worker_fds[i], F_GETFL, 0);
    if (fl >= 0) fcntl(worker_fds[i], F_SETFL, fl | O_NONBLOCK);
  }
  JytJsonObject *service = jyt_json_object_new();
  jyt_json_object_set_take(service, "kind", jyt_string("web_service"));
  jyt_json_object_set_take(service, "host", jyt_string(host));
  jyt_json_object_set_take(service, "port", jyt_int(actual_port));
  if (bound_unix) {
    jyt_json_object_set_take(service, "address_family", jyt_string("unix"));
    jyt_json_object_set_take(service, "unix_socket", jyt_string(unix_path));
  }
  jyt_json_object_set_take(service, "workers", jyt_int(workers));
  jyt_json_object_set_take(service, "started", jyt_bool(1));
  jyt_json_object_set_take(service, "boundary", jyt_string("serve"));
  jyt_json_object_set_take(service, "scheduler", jyt_string(scheduler));
  if (named_backend) jyt_json_object_set_take(service, "backend", jyt_string(backend));
  if (use_readiness && (has_handler_workers_opt || resource_open != NULL)) {
    jyt_json_object_set_take(service, "handler_workers", jyt_int(handler_workers));
  }
  jyt_json_object_set_take(service, "parallel_io", jyt_bool(workers > 1));
  jyt_json_object_set_take(service, "max_request_bytes", jyt_int((long)max_request_bytes));
  JytWebServeState state;
  memset(&state, 0, sizeof(state));
  state.listen_fd = listen_fd;
  state.close_listener = close_listener;
  state.dispatch_fn = jyt_value_clone(dispatch_fn);
  jyt_value_prepare_global_share(&state.dispatch_fn);
  state.armed = jyt_value_copy_isolated(armed);
  state.invoker = invoker;
  state.resource_open = resource_open;
  state.resource_close = resource_close;
  state.max_requests = max_requests;
  state.read_timeout_ms = read_timeout_ms;
  state.request_timeout_ms = request_timeout_ms;
  state.keepalive_idle_ms = keepalive_idle_ms;
  state.keepalive_enabled = keepalive_enabled;
  state.capture_peer = capture_peer.kind == JYT_BOOL && capture_peer.as.bool_value;
  state.dispatch_takes_parsed = jyt_web_compiled_callable_accepts(&state.dispatch_fn, 2);
  state.date_header = date_header;
  state.is_unix = bound_unix;
  state.max_request_bytes = max_request_bytes;
  atomic_store_explicit(&state.accepted, 0, memory_order_relaxed);
  atomic_store_explicit(&state.completed, 0, memory_order_relaxed);
  atomic_store_explicit(&state.failed, 0, memory_order_relaxed);
  atomic_store_explicit(&state.shed_rejected, 0, memory_order_relaxed);
  atomic_store_explicit(&state.workers_live, 0, memory_order_relaxed);
  atomic_store_explicit(&state.conns_live, 0, memory_order_relaxed);
  atomic_store_explicit(&state.conn_threads, 0, memory_order_relaxed);
  atomic_store_explicit(&state.conn_threads_peak, 0, memory_order_relaxed);
  atomic_store_explicit(&state.conn_rejected, 0, memory_order_relaxed);
  state.workers_total = workers;

  /* Bounded connection pool: `workers` sizes accept, this bound sizes serve; resolved before the dry-start boundary so both paths report the same number. */
  state.conn_cap = bound.cap;
  JytWebConnPool conn_pool;
  if (!use_readiness && !jyt_web_conn_pool_init(&conn_pool, &state, bound.cap, bound.stack_kb)) {
    /* Without a pool every accepted connection would be refused: fail loudly and nonzero, the way defect 22 taught. */
    fprintf(stderr, "hey: Web.serve could not create its connection pool (max_connections=%ld)\n", bound.cap);
    fflush(stderr);
    exit(1);
  }
  if (!use_readiness) state.conn_pool = &conn_pool;

  /* Announce the bound and its arithmetic on real servers only -- finite pools are spec/dry-start harnesses whose stderr must stay byte-identical. */
  if (max_requests < 0 && use_readiness) {
    fprintf(stderr, "hey: Web.serve backend=%s scheduler=%s workers=%ld max_connections=%ld (%s, RLIMIT_NOFILE=%ld) over-bound policy=503+close\n",
            backend, scheduler, workers, bound.cap, bound.source, bound.limit);
    fflush(stderr);
  } else if (max_requests < 0) {
    unsigned long long reserved_mb =
      ((unsigned long long)bound.cap * (unsigned long long)bound.stack_kb) / 1024ull;
    if (strcmp(bound.source, "derived") == 0) {
      fprintf(stderr, "hey: web connection pool armed -- max_connections=%ld "
                      "(derived, binding anchor=%s; fd anchor=%d/%d of RLIMIT_NOFILE=%ld less "
                      "%ld reserved; stack anchors=%d/%d of RLIMIT_AS and %d/%d of governing "
                      "memory=%lluMB, at %ldKB per thread) workers=%ld "
                      "reserved_address_space=%lluMB idle_retire=%ldms "
                      "over-bound policy=503+close\n",
              bound.cap, bound.anchor, JYT_WEB_CONN_FD_NUM, JYT_WEB_CONN_FD_DEN, bound.limit,
              bound.reserve, JYT_WEB_CONN_AS_NUM, JYT_WEB_CONN_AS_DEN,
              JYT_WEB_CONN_MEM_NUM, JYT_WEB_CONN_MEM_DEN,
              (unsigned long long)jyt_memory_total_bytes_builtin() / JYT_WEB_MB,
              bound.stack_kb, workers, reserved_mb, conn_pool.idle_ms);
    } else if (strcmp(bound.source, "last_resort") == 0) {
      fprintf(stderr, "hey: web connection pool armed -- max_connections=%ld "
                      "(LAST RESORT: no descriptor limit could be read from RLIMIT_NOFILE or "
                      "_SC_OPEN_MAX, so this is NOT derived from anything on this machine -- set "
                      "max_connections or JYT_WEB_MAX_CONNECTIONS) workers=%ld thread_stack=%ldKB "
                      "reserved_address_space=%lluMB idle_retire=%ldms over-bound policy=503+close\n",
              bound.cap, workers, bound.stack_kb, reserved_mb, conn_pool.idle_ms);
    } else {
      fprintf(stderr, "hey: web connection pool armed -- max_connections=%ld (%s, explicit; "
                      "governing RLIMIT_NOFILE=%ld) workers=%ld thread_stack=%ldKB "
                      "reserved_address_space=%lluMB idle_retire=%ldms over-bound policy=503+close\n",
              bound.cap, bound.source, bound.limit, workers, bound.stack_kb,
              reserved_mb, conn_pool.idle_ms);
    }
    if (bound.clamped_max) {
      /* Distinguish an explicit value that was reduced from a derivation with no anchor on this machine; conflating them misinforms the operator. */
      if (strcmp(bound.source, "derived") == 0) {
        fprintf(stderr, "hey: web connection pool -- THE DERIVATION RAN PAST THE SANITY CEILING on this "
                        "machine (lowest anchor was %s against descriptor limit %ld), so the "
                        "%d-connection ceiling is what is in force and the bound is NOT a fraction of "
                        "anything here. At %ldKB of stack each that ceiling reserves %lluMB of address "
                        "space -- set max_connections or JYT_WEB_MAX_CONNECTIONS deliberately\n",
                bound.anchor[0] ? bound.anchor : "none", bound.limit, JYT_WEB_CONN_CAP_MAX,
                bound.stack_kb, reserved_mb);
      } else {
        fprintf(stderr, "hey: web connection pool CONFIG OVERRIDE -- the %s bound exceeded the "
                        "%d-connection sanity ceiling and was reduced to it; at %ldKB of stack each that "
                        "ceiling is already %lluMB of reserved address space\n",
                bound.source, JYT_WEB_CONN_CAP_MAX, bound.stack_kb, reserved_mb);
      }
    }
    fflush(stderr);
  }

  /* Stage-(d) longevity subsystem runs on real (infinite) servers only; finite spec/dry-start pools stay bit-identical. */
  JytWebMonitorArg monitor;
  pthread_t monitor_thread;
  int monitor_started = 0;
  if (max_requests < 0) {
    memset(&monitor, 0, sizeof(monitor));
    monitor.state = &state;
    monitor.interval_ms = 30000;
    { const char *e = getenv("JYT_WEB_SELFLOG_MS");
      if (e && e[0]) { long v = strtol(e, NULL, 10); if (v >= 100) monitor.interval_ms = v; } }
    /* Thresholds are FRACTIONS of jyt_memory_governing_limit_bytes, never absolute MB: cgroup 60/45/80%, machine-total 30/22/40%; absolute env knobs win. */
    int limit_dedicated = 0;
    unsigned long long gov_limit = jyt_memory_governing_limit_bytes(&limit_dedicated);
    /* TEST-ONLY governing-limit substitution: may replace an OBSERVATION only, never raise a threshold or reach a decision, and announces itself loudly. */
    { int present = 0;
      long v = jyt_web_env_long(JYT_TEST_HOOK("JYT_WEB_TEST_LIMIT_MB"), &present);
      if (present && v >= 0) {
        gov_limit = (unsigned long long)v * JYT_WEB_MB;
        limit_dedicated = jyt_web_env_long(JYT_TEST_HOOK("JYT_WEB_TEST_LIMIT_DEDICATED"), NULL) != 0;
        fprintf(stderr, "hey: web longevity TEST INJECTION ACTIVE -- the governing memory limit is "
                        "SYNTHETIC (limit=%lluMB dedicated=%d). This must NEVER be set in production: "
                        "the ceiling is being anchored to a fabricated number.\n",
                gov_limit / JYT_WEB_MB, limit_dedicated);
        fflush(stderr);
      } }
    const unsigned long long limit_mb = gov_limit / JYT_WEB_MB;
    const char *limit_source = limit_mb == 0 ? "undetermined"
                                             : (limit_dedicated ? "cgroup-limit" : "machine-total");
    unsigned long long soft_mb = 0, clear_mb = 0, hard_mb = 0;
    int soft_explicit = 0, clear_explicit = 0, hard_explicit = 0;
    if (limit_mb > 0) {
      const unsigned long long soft_pct  = limit_dedicated ? 60 : 30;
      const unsigned long long clear_pct = limit_dedicated ? 45 : 22;
      const unsigned long long hard_pct  = limit_dedicated ? 80 : 40;
      soft_mb  = (limit_mb * soft_pct)  / 100;
      clear_mb = (limit_mb * clear_pct) / 100;
      hard_mb  = (limit_mb * hard_pct)  / 100;
    }
    /* Absolute env overrides WIN: inference must never quietly overrule an explicit configuration. */
    { const char *e = getenv("JYT_WEB_SHED_SOFT_MB");
      if (e && e[0]) { long v = strtol(e, NULL, 10); if (v > 0) { soft_mb = (unsigned long long)v; soft_explicit = 1; } } }
    { const char *e = getenv("JYT_WEB_SHED_CLEAR_MB");
      if (e && e[0]) { long v = strtol(e, NULL, 10); if (v > 0) { clear_mb = (unsigned long long)v; clear_explicit = 1; } } }
    { const char *e = getenv("JYT_WEB_SHED_HARD_MB");
      if (e && e[0]) { long v = strtol(e, NULL, 10); if (v > 0) { hard_mb = (unsigned long long)v; hard_explicit = 1; } } }
    /* An explicit soft mark re-derives its unset companions from ITSELF: clear = 3/4 soft, hard = 3/2 soft, so SOFT_MB=4096 gives the pre-change 4096/3072/6144. */
    if (soft_explicit) {
      if (!clear_explicit) clear_mb = (soft_mb * 3) / 4;
      if (!hard_explicit)  hard_mb  = soft_mb + soft_mb / 2;
    }

    /* No governing limit: go OBSERVE-ONLY and say so loudly -- never fall back to absolute defaults, never refuse to start; JYT_WEB_SHED_SOFT_MB re-arms everything. */
    int thresholds_armed = (soft_mb > 0 && hard_mb > 0);
    if (!thresholds_armed) {
      fprintf(stderr, "hey: web longevity OBSERVE-ONLY -- the governing memory limit (cgroup "
                      "memory.max, else machine RAM) could not be determined on this platform, so "
                      "the graceful shed and the hard ceiling have NO anchor and are DISABLED. "
                      "Self-log, diagnostics and fatal handlers remain ON. Relative thresholds are "
                      "the fix for absolute ones that never fire on a small container and always "
                      "fire on a large host; a made-up absolute number here would be that bug again. "
                      "Set JYT_WEB_SHED_SOFT_MB to arm the shed and ceiling explicitly.\n");
      fflush(stderr);
    }

    /* Threshold coercions are never silent: log, never refuse (every coerced value is safe by construction); skipped under OBSERVE-ONLY where all thresholds are 0. */
    if (thresholds_armed && clear_mb >= soft_mb) {              /* hysteresis must be real */
      unsigned long long coerced = (soft_mb * 3) / 4;
      if (clear_explicit) {
        fprintf(stderr, "hey: web longevity CONFIG OVERRIDE -- JYT_WEB_SHED_CLEAR_MB=%llu is not below "
                        "the soft mark %lluMB, which would leave no hysteresis; using clear=%lluMB "
                        "instead. Set JYT_WEB_SHED_CLEAR_MB strictly below JYT_WEB_SHED_SOFT_MB to "
                        "silence this.\n", clear_mb, soft_mb, coerced);
        fflush(stderr);
      }
      clear_mb = coerced;
    }
    if (thresholds_armed && hard_mb <= soft_mb) {
      unsigned long long coerced = soft_mb + 512;
      /* Reachable only when hard was set explicitly: every derived triple (60/45/80, 30/22/40, and the soft-relative 3/4 and 3/2) puts hard strictly above soft. */
      fprintf(stderr, "hey: web longevity CONFIG OVERRIDE -- JYT_WEB_SHED_HARD_MB=%llu is not above "
                      "the soft mark %lluMB, so the hard ceiling would fire at or before the graceful "
                      "shed; using hard=%lluMB instead (explicit=%d). Set JYT_WEB_SHED_HARD_MB above "
                      "JYT_WEB_SHED_SOFT_MB to silence this.\n", hard_mb, soft_mb, coerced, hard_explicit);
      fflush(stderr);
      hard_mb = coerced;
    }

    /* An explicit override at or above the governing limit only WARNS, naming both numbers: never coerced and never a refusal, since our limit reading may be wrong. */
    if (thresholds_armed && limit_mb > 0) {
      if (hard_explicit && hard_mb >= limit_mb) {
        fprintf(stderr, "hey: web longevity CONFIG SUSPECT -- JYT_WEB_SHED_HARD_MB=%lluMB is at or "
                        "above the governing memory limit %lluMB (%s), so the hard ceiling can NEVER "
                        "fire before the OS kills the process: this configuration provides no "
                        "protection at all. Honouring it as asked; lower it below %lluMB, or unset it "
                        "to use the limit-relative default.\n",
                hard_mb, limit_mb, limit_source, limit_mb);
        fflush(stderr);
      }
      if (soft_explicit && soft_mb >= limit_mb) {
        fprintf(stderr, "hey: web longevity CONFIG SUSPECT -- JYT_WEB_SHED_SOFT_MB=%lluMB is at or "
                        "above the governing memory limit %lluMB (%s), so the graceful shed can NEVER "
                        "engage before the OS kills the process. Honouring it as asked; lower it "
                        "below %lluMB, or unset it to use the limit-relative default.\n",
                soft_mb, limit_mb, limit_source, limit_mb);
        fflush(stderr);
      }
    }

    monitor.soft_bytes  = soft_mb * JYT_WEB_MB;
    monitor.clear_bytes = clear_mb * JYT_WEB_MB;
    monitor.hard_bytes  = hard_mb * JYT_WEB_MB;
    monitor.thresholds_armed = thresholds_armed;
    atomic_store_explicit(&monitor.stop, 0, memory_order_relaxed);
    atomic_store_explicit(&jyt_web_shed_active, 0, memory_order_relaxed);

    { const char *e = getenv("JYT_WEB_DIAG_PATH");
      if (e && e[0]) snprintf(jyt_web_diag_path, sizeof(jyt_web_diag_path), "%s", e);
      else {
        const char *dir = getenv("TMPDIR");
        if (!dir || !dir[0]) dir = "/tmp/";
        snprintf(jyt_web_diag_path, sizeof(jyt_web_diag_path), "%shey-web-diagnostics-%ld.log",
                 dir, (long)getpid());
      } }
    jyt_web_install_fatal_handlers();

    /* Call the sampler once at arm time and report what it returns (test injection honoured); never assert kill-pressure -- the monitor can degrade to RESIDENT. */
    unsigned long long kp_probe;
    { int kp_present = 0;
      long kp_inject_mb = jyt_web_env_long(JYT_TEST_HOOK("JYT_WEB_TEST_KP_MB"), &kp_present);
      kp_probe = kp_present
        ? (kp_inject_mb > 0 ? (unsigned long long)kp_inject_mb * JYT_WEB_MB : 0ULL)
        : (unsigned long long)jyt_memory_kill_pressure_bytes_builtin(); }
    const char *kp_state = kp_probe > 0 ? "available" : "UNAVAILABLE-degraded-to-resident";

    /* Self-log field order is APPEND-ONLY: diagnostics/selflog/soft/clear/hard/(workers) keep meaning and position for existing parsers; new fields append after. */
    /* max_connections is announced by the connection pool's own line above -- one owner per fact, so the two cannot disagree. */
    fprintf(stderr, "hey: web longevity armed -- diagnostics=%s selflog=%lds "
                    "shed soft=%lluMB clear=%lluMB hard=%lluMB (workers=%ld) "
                    "kp=%s limit=%lluMB(%s) thresholds=%s, hard confirm=3 consecutive samples\n",
            jyt_web_diag_path, monitor.interval_ms / 1000, soft_mb, clear_mb, hard_mb, workers,
            kp_state, limit_mb, limit_source,
            !thresholds_armed ? "OBSERVE-ONLY-no-anchor"
                              : ((soft_explicit || clear_explicit || hard_explicit)
                                   ? "explicit-absolute-override" : "relative-to-limit"));
    fflush(stderr);
    if (pthread_create(&monitor_thread, NULL, jyt_web_monitor_main, &monitor) == 0) monitor_started = 1;
  }

  pthread_t watchdog_thread;
  int watchdog_started = jyt_web_watchdog_start(&watchdog_thread);
  int serve_ok = 1;
  if (use_readiness) {
#if defined(JYT_WEB_URING_SUPPORTED)
    if (use_uring) {
      serve_ok = jyt_web_uring_serve(&state, worker_fds, workers, per_worker_listeners);
    } else
#endif
    {
#if defined(JYT_WEB_SHARD_SUPPORTED)
      serve_ok = jyt_web_shard_serve(&state, worker_fds, workers, per_worker_listeners);
#else
      serve_ok = 0;
#endif
    }
  } else {
    pthread_t *threads = (pthread_t *)calloc((size_t)workers, sizeof(pthread_t));
    JytWebWorkerArg *wargs = (JytWebWorkerArg *)calloc((size_t)workers, sizeof(JytWebWorkerArg));
    long started = 0;
    atomic_store_explicit(&jyt_concurrent_user_threads, 1, memory_order_release);
    for (long i = 0; i < workers; i++) {
      wargs[i].state = &state;
      wargs[i].listen_fd = worker_fds[i];
      if (pthread_create(&threads[i], jyt_default_worker_thread_attr(0), jyt_web_worker_main, &wargs[i]) == 0) started++;
    }
    for (long i = 0; i < started; i++) pthread_join(threads[i], NULL);
    /* Drain the pool before reading counters or closing listeners. */
    jyt_web_conn_pool_shutdown(&conn_pool);
    state.conn_pool = NULL;
    free(threads);
    free(wargs);
  }
  if (watchdog_started) jyt_web_watchdog_stop(watchdog_thread);
  if (monitor_started) {
    atomic_store_explicit(&monitor.stop, 1, memory_order_release);
    pthread_join(monitor_thread, NULL);
  }
  if (per_worker_listeners) {
    for (long i = 0; i < workers; i++) close(worker_fds[i]);
  } else if (close_listener && state.listen_fd >= 0) {
    close(state.listen_fd);
  }
  if (bound_unix) jyt_web_unlink_bound_unix();
  jyt_json_object_set_take(service, "accepted", jyt_int((long)atomic_load_explicit(&state.accepted, memory_order_relaxed)));
  jyt_json_object_set_take(service, "completed", jyt_int((long)atomic_load_explicit(&state.completed, memory_order_relaxed)));
  jyt_json_object_set_take(service, "failed", jyt_int((long)atomic_load_explicit(&state.failed, memory_order_relaxed)));
  /* conn_peak is the serving-thread high-water mark (> workers proves workers no longer caps serving); conn_rejected counts refusals; read AFTER the pool drains. */
  jyt_json_object_set_take(service, "max_connections", jyt_int(state.conn_cap));
  jyt_json_object_set_take(service, "max_connections_source", jyt_string(bound.source));
  jyt_json_object_set_take(service, "max_connections_limit", jyt_int(bound.limit));
  jyt_json_object_set_take(service, "conn_peak", jyt_int((long)atomic_load_explicit(&state.conn_threads_peak, memory_order_relaxed)));
  jyt_json_object_set_take(service, "conn_rejected", jyt_int((long)atomic_load_explicit(&state.conn_rejected, memory_order_relaxed)));
  free(worker_fds);
  jyt_value_release(state.dispatch_fn);
  jyt_value_release(state.armed);
  free(unix_opt);
  free(host);
  if (!serve_ok) {
    jyt_value_release(jyt_json_value_take(service));
    return jyt_result_error_cstr("web_readiness_failed", "Web.serve readiness loop could not run");
  }
  return jyt_result_ok_take(jyt_json_value_take(service));
}

JytValue jyt_web_serve_pal_borrowed(JytValue dispatch_fn, JytValue armed, JytValue capture_peer, JytValue options) {
  return jyt_web_serve_pal_with_invoker(dispatch_fn, armed, capture_peer, options, jyt_web_compiled_serve_invoker);
}

JytValue *jyt_llvm_web_serve_pal_value(JytValue *dispatch_fn, JytValue *armed, JytValue *capture_peer, JytValue *options) {
  return jyt_llvm_box_value(jyt_web_serve_pal_borrowed(
    dispatch_fn ? *dispatch_fn : jyt_nil(),
    armed ? *armed : jyt_nil(),
    capture_peer ? *capture_peer : jyt_bool(0),
    options ? *options : jyt_json_empty_object()));
}

