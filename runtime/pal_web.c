// SPDX-License-Identifier: Apache-2.0
#include "hey_rt_internal.h"
#if !defined(_WIN32)
#include <sys/un.h>
#endif


static HeyValue hey_web_response_value(long status, const char *content_type, const char *body) {
  HeyValue headers = hey_json_empty_object();
  if (content_type && *content_type) headers = hey_json_put_key(headers, "content-type", hey_string(content_type));
  HeyValue response = hey_json_empty_object();
  response = hey_json_put_key(response, "kind", hey_string("web_response"));
  response = hey_json_put_key(response, "status", hey_int(status));
  response = hey_json_put_key(response, "headers", headers);
  response = hey_json_put_key(response, "body", hey_string(body ? body : ""));
  return response;
}

static HeyValue hey_web_error_response_value(long status, const char *error) {
  char json[512];
  snprintf(json, sizeof(json), "{\"error\":\"%s\"}", error ? error : "error");
  return hey_web_response_value(status, "application/json", json);
}

/* ---------------------------------------------------------------------------------------------
 * The handler watchdog. While Web.serve runs, a runtime thread looks at what each serving thread
 * is running and logs a handler busy past the threshold (HEY_WEB_WATCHDOG_MS, 1000 by default,
 * 0 for none): once past it, again at each doubling, and once more when the handler ends. It only
 * reports; it never stops the handler. Compiled code pays nothing; a dispatch pays one relaxed load
 * when no watchdog runs, and a clock read and a label copy while one does.
 * --------------------------------------------------------------------------------------------- */
#define HEY_WEB_WATCHDOG_DEFAULT_MS 1000ULL

typedef struct HeyWebWatchSlot {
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
  struct HeyWebWatchSlot *next;       /* slots are never freed; a dead thread's slot is reused */
} HeyWebWatchSlot;

static _Atomic(HeyWebWatchSlot *) hey_web_watch_slots = NULL;
static _Atomic unsigned long long hey_web_watch_threshold_ns = 0; /* 0: no watchdog is running */
static _Atomic int hey_web_watch_stop = 0;
static _Thread_local HeyWebWatchSlot *hey_web_watch_mine = NULL;
static pthread_key_t hey_web_watch_key;
static pthread_once_t hey_web_watch_key_once = PTHREAD_ONCE_INIT;

static void hey_web_watch_write_label(HeyWebWatchSlot *slot, const char *p1, size_t n1, const char *p2, size_t n2) {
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

static void hey_web_watch_read_label(const HeyWebWatchSlot *slot, char out[128]) {
  for (size_t i = 0u; i < 16u; i++) {
    uint64_t w = atomic_load_explicit(&slot->label_words[i], memory_order_relaxed);
    memcpy(out + i * 8u, &w, 8u);
  }
  out[127] = '\0';
}

static void hey_web_watch_release_slot(void *slot) {
  HeyWebWatchSlot *s = (HeyWebWatchSlot *)slot;
  pthread_mutex_lock(&s->mutex);
  atomic_store_explicit(&s->started_ns, 0, memory_order_release);
  s->last_label_len = 0u;
  s->claimed = 0;
  pthread_mutex_unlock(&s->mutex);
}

static void hey_web_watch_key_init(void) {
  (void)pthread_key_create(&hey_web_watch_key, hey_web_watch_release_slot);
}

/* The operating system's number for the calling thread, as ps, top and debuggers show it. */
static unsigned long long hey_thread_os_id(void) {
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

static HeyWebWatchSlot *hey_web_watch_slot_for_thread(void) {
  if (hey_web_watch_mine) return hey_web_watch_mine;
  pthread_once(&hey_web_watch_key_once, hey_web_watch_key_init);
  HeyWebWatchSlot *slot = atomic_load_explicit(&hey_web_watch_slots, memory_order_acquire);
  for (; slot; slot = slot->next) {
    pthread_mutex_lock(&slot->mutex);
    if (!slot->claimed) {
      slot->claimed = 1;
      slot->thread_id = hey_thread_os_id();
      pthread_mutex_unlock(&slot->mutex);
      break;
    }
    pthread_mutex_unlock(&slot->mutex);
  }
  if (!slot) {
    slot = (HeyWebWatchSlot *)calloc(1, sizeof(HeyWebWatchSlot));
    if (!slot) return NULL;
    if (pthread_mutex_init(&slot->mutex, NULL) != 0) { free(slot); return NULL; }
    /* Private until the release-publication below. */
    slot->claimed = 1;
    slot->thread_id = hey_thread_os_id();
    HeyWebWatchSlot *head = atomic_load_explicit(&hey_web_watch_slots, memory_order_relaxed);
    do { slot->next = head; } while (!atomic_compare_exchange_weak_explicit(&hey_web_watch_slots, &head, slot, memory_order_release, memory_order_relaxed));
  }
  (void)pthread_setspecific(hey_web_watch_key, slot);
  hey_web_watch_mine = slot;
  return slot;
}

static _Thread_local unsigned long long hey_web_batch_now_ns = 0;

/* `route` is borrowed; only its method and path (or combined label string) are read, and only while a watchdog runs. */
static HeyWebWatchSlot *hey_web_watch_begin_at(HeyValue route, unsigned long long now_ns) {
  if (atomic_load_explicit(&hey_web_watch_threshold_ns, memory_order_relaxed) == 0) return NULL;
  if (route.kind == HEY_STRING) {
    HeyWebWatchSlot *slot = hey_web_watch_slot_for_thread();
    if (!slot) return NULL;
    if (atomic_load_explicit(&slot->started_ns, memory_order_relaxed) != 0) return NULL;
    const char *ldata = hey_string_value_data(&route);
    size_t llen = hey_string_value_length(&route);
    size_t clen = llen < sizeof(slot->last_label_copy) ? llen : sizeof(slot->last_label_copy);
    if (__builtin_expect(clen > 0u && clen == slot->last_label_len &&
                         memcmp(slot->last_label_copy, ldata, clen) == 0, 1)) {
      atomic_store_explicit(&slot->reported, 0u, memory_order_relaxed);
      atomic_store_explicit(&slot->started_ns, now_ns ? now_ns : hey_now_ns(), memory_order_release);
      return slot;
    }
    uint64_t s = atomic_load_explicit(&slot->seq, memory_order_relaxed);
    atomic_store_explicit(&slot->seq, s + 1u, memory_order_release);
    hey_web_watch_write_label(slot, ldata, llen, NULL, 0u);
    if (clen > 0u) memcpy(slot->last_label_copy, ldata, clen);
    slot->last_label_len = clen;
    atomic_store_explicit(&slot->reported, 0u, memory_order_relaxed);
    atomic_store_explicit(&slot->started_ns, now_ns ? now_ns : hey_now_ns(), memory_order_release);
    atomic_store_explicit(&slot->seq, s + 2u, memory_order_release);
    return slot;
  }
  char method_scratch[13]; int method_valid;
  const char *method = hey_web_borrow_string_key(route, "method", method_scratch, &method_valid);
  char path_scratch[13]; int path_valid;
  const char *path = hey_web_borrow_string_key(route, "path", path_scratch, &path_valid);
  if (!method_valid || !path_valid) return NULL;
  HeyWebWatchSlot *slot = hey_web_watch_slot_for_thread();
  if (!slot) return NULL;
  if (atomic_load_explicit(&slot->started_ns, memory_order_relaxed) != 0) return NULL;
  uint64_t s = atomic_load_explicit(&slot->seq, memory_order_relaxed);
  atomic_store_explicit(&slot->seq, s + 1u, memory_order_release);
  hey_web_watch_write_label(slot, method ? method : "", method ? strlen(method) : 0u,
                            path ? path : "", path ? strlen(path) : 0u);
  slot->last_label_len = 0u;
  atomic_store_explicit(&slot->reported, 0u, memory_order_relaxed);
  atomic_store_explicit(&slot->started_ns, now_ns ? now_ns : hey_now_ns(), memory_order_release);
  atomic_store_explicit(&slot->seq, s + 2u, memory_order_release);
  return slot;
}

static HeyWebWatchSlot *hey_web_watch_begin(HeyValue route) {
  return hey_web_watch_begin_at(route, 0);
}

static void hey_web_watch_seconds(char *out, size_t cap, unsigned long long ns) {
  snprintf(out, cap, "%.3g", (double)ns / 1e9);
}

static void hey_web_watch_end(HeyWebWatchSlot *slot) {
  if (!slot) return;
  unsigned long long started = atomic_exchange_explicit(&slot->started_ns, 0, memory_order_acq_rel);
  if (__builtin_expect(atomic_load_explicit(&slot->reported, memory_order_acquire) == 0u, 1)) return;
  if (started == 0) return;
  char label[128];
  pthread_mutex_lock(&slot->mutex);
  unsigned long long thread_id = slot->thread_id;
  hey_web_watch_read_label(slot, label);
  pthread_mutex_unlock(&slot->mutex);
  unsigned long long elapsed = hey_now_ns() - started;
  char seconds[32];
  hey_web_watch_seconds(seconds, sizeof(seconds), elapsed);
  fprintf(stderr, "hey: web watchdog: handler on %s finished after %s s (thread %llu)\n", label, seconds, thread_id);
  fflush(stderr);
}

static void *hey_web_watchdog_main(void *arg) {
  (void)arg;
  unsigned long long threshold = atomic_load_explicit(&hey_web_watch_threshold_ns, memory_order_relaxed);
  unsigned long long tick = threshold / 4;
  if (tick < 10000000ULL) tick = 10000000ULL;
  if (tick > 250000000ULL) tick = 250000000ULL;
  while (!atomic_load_explicit(&hey_web_watch_stop, memory_order_acquire)) {
    struct timespec req = { (time_t)(tick / 1000000000ULL), (long)(tick % 1000000000ULL) };
    while (nanosleep(&req, &req) == -1 && errno == EINTR) { }
    unsigned long long now = hey_now_ns();
    for (HeyWebWatchSlot *slot = atomic_load_explicit(&hey_web_watch_slots, memory_order_acquire); slot; slot = slot->next) {
      uint64_t s1 = atomic_load_explicit(&slot->seq, memory_order_acquire);
      if (s1 & 1u) continue;
      unsigned long long started = atomic_load_explicit(&slot->started_ns, memory_order_acquire);
      unsigned int reported = atomic_load_explicit(&slot->reported, memory_order_relaxed);
      if (started == 0 || now <= started || reported >= 20u) continue;
      unsigned long long limit = threshold << reported;
      if (now - started <= limit) continue;
      char label[128];
      hey_web_watch_read_label(slot, label);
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
      hey_web_watch_seconds(seconds, sizeof(seconds), limit);
      fprintf(stderr, "hey: web watchdog: handler on %s busy for more than %s s (thread %llu)\n", label, seconds, thread_id);
      fflush(stderr);
    }
  }
  return NULL;
}

/* Starts the watchdog for one Web.serve; returns 0 when it is off or another serve already runs one. */
static int hey_web_watchdog_start(pthread_t *thread) {
  unsigned long long ms = HEY_WEB_WATCHDOG_DEFAULT_MS;
  const char *env = getenv("HEY_WEB_WATCHDOG_MS");
  if (env && *env) {
    char *end = NULL;
    long long parsed = strtoll(env, &end, 10);
    if (end && *end == '\0' && parsed >= 0) ms = (unsigned long long)parsed;
    else fprintf(stderr, "hey: HEY_WEB_WATCHDOG_MS=%s is not a whole number of milliseconds; using %llu\n", env, ms);
  }
  if (ms == 0) return 0;
  unsigned long long expected = 0;
  if (!atomic_compare_exchange_strong_explicit(&hey_web_watch_threshold_ns, &expected, ms * 1000000ULL, memory_order_acq_rel, memory_order_relaxed)) return 0;
  atomic_store_explicit(&hey_web_watch_stop, 0, memory_order_release);
  if (pthread_create(thread, NULL, hey_web_watchdog_main, NULL) != 0) {
    atomic_store_explicit(&hey_web_watch_threshold_ns, 0, memory_order_release);
    return 0;
  }
  return 1;
}

static void hey_web_watchdog_stop(pthread_t thread) {
  atomic_store_explicit(&hey_web_watch_stop, 1, memory_order_release);
  pthread_join(thread, NULL);
  atomic_store_explicit(&hey_web_watch_threshold_ns, 0, memory_order_release);
}

#define HEY_WEB_REQUEST_BUDGET_DEFAULT_MS 30000L
static _Thread_local long hey_web_current_request_budget_ms = -1;

static unsigned long long hey_web_resolve_request_budget_ns(void) {
  if (hey_web_current_request_budget_ms >= 0) {
    return (unsigned long long)hey_web_current_request_budget_ms * 1000000ULL;
  }
  const char *env = getenv("HEY_WEB_REQUEST_TIMEOUT_MS");
  if (env && *env) {
    char *end = NULL;
    long parsed = strtol(env, &end, 10);
    if (end && *end == '\0' && parsed >= 0) return (unsigned long long)parsed * 1000000ULL;
  }
  return (unsigned long long)HEY_WEB_REQUEST_BUDGET_DEFAULT_MS * 1000000ULL;
}

/* One route handler (`route` is its route value) or one custom middleware (`route` nil, `name` its
 * name), run as its own unit of work. The request is borrowed, as by any HeyWebHandlerFn, so the
 * caller releases it on both paths. Declared in hey_runtime.h. */
HeyValue hey_web_call_contained(HeyWebHandlerFn handler, const char *name, HeyValue callable, HeyValue request, int *ok,
                                HeyValue route, int *failed) {
  /* Read after the jump, so volatile (the setjmp rule); `route` is read through its address, which keeps it in memory. */
  HeyWebWatchSlot *volatile watch = route.kind == HEY_NIL ? NULL : hey_web_watch_begin(route);
  const HeyValue *volatile route_ref = &route;
  const char *volatile label_name = name;
  int *volatile failed_out = failed;
  unsigned long long budget_ns = hey_web_resolve_request_budget_ns();
  void *volatile deadline = budget_ns ? hey_unit_deadline_begin(budget_ns) : NULL;
  HeyRuntimeRecovery recovery;
  hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    hey_runtime_recovery_pop(&recovery, 1);
    hey_unit_deadline_end(deadline);
    hey_web_watch_end(watch);
    int timed_out = (hey_unit_failed_reason == HEY_UNIT_REASON_TIMEOUT);
    if (timed_out) hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
    if (failed_out) *failed_out = 1;
    if (hey_runtime_error_silence_depth == 0) {
      const char *why = timed_out ? "exceeded request budget" : "stopped by a runtime error";
      if (route_ref->kind == HEY_NIL) {
        fprintf(stderr, "hey: web middleware %s %s; answering 500\n", label_name ? label_name : "", why);
      } else if (route_ref->kind == HEY_STRING) {
        fprintf(stderr, "hey: web handler on %.*s %s; answering 500\n",
                (int)hey_string_value_length(route_ref), hey_string_value_data(route_ref), why);
      } else {
        char method_scratch[13]; int method_valid;
        const char *method = hey_web_report_string_key(*route_ref, "method", method_scratch, &method_valid);
        char path_scratch[13]; int path_valid;
        const char *path = hey_web_report_string_key(*route_ref, "path", path_scratch, &path_valid);
        if (method_valid && path_valid)
          fprintf(stderr, "hey: web handler on %s %s %s; answering 500\n", method ? method : "", path ? path : "", why);
        else
          fprintf(stderr, "hey: web handler %s; answering 500\n", why);
      }
      fflush(stderr);
    }
    return hey_web_error_response_value(500, timed_out ? "request_timeout" : "server_error");
  }
  HeyValue response = handler(name ? name : "", callable, request, ok);
  hey_runtime_recovery_pop(&recovery, 0);
  hey_unit_deadline_end(deadline);
  hey_web_watch_end(watch);
  return response;
}

HEY_RT_INTERNAL HeyValue *hey_llvm_box_value(HeyValue value);
HEY_RT_INTERNAL HeyValue hey_runtime_take_boxed_value(HeyValue *boxed, HeyValue fallback);

static int hey_web_compiled_callable_accepts(const HeyValue *callable, long arity) {
  return callable && callable->kind == HEY_CALLABLE && callable->as.callable_value &&
    callable->as.callable_value->entry && hey_callable_arity(*callable) == arity;
}

static HeyValue hey_web_compiled_callable_adapter(const char *name, HeyValue callable, HeyValue request, int *ok) {
  (void)name;
  if (!hey_web_compiled_callable_accepts(&callable, 1)) {
    if (ok) *ok = 0;
    return hey_web_error_response_value(500, "invalid_handler");
  }
  HeyValue *req_box = hey_llvm_box_value(hey_value_clone(request));
  HeyValue *argv[] = {req_box};
  HeyValue *boxed = hey_rt_callable_invoke_owned_argv(&callable, argv, 1);
  if (!boxed || boxed->kind == HEY_NIL) {
    if (boxed) hey_llvm_release_value_ptr(boxed);
    if (ok) *ok = 0;
    return hey_web_error_response_value(500, "invalid_handler_result");
  }
  if (ok) *ok = 1;
  return hey_runtime_take_boxed_value(boxed, hey_nil());
}

HeyValue hey_web_raw_string_borrowed(HeyValue raw) {
  if (raw.kind == HEY_STRING) return hey_value_clone(raw);
  if (raw.kind == HEY_BYTES)
    return hey_string_from_range(hey_bytes_value_data(&raw) ? (const char *)hey_bytes_value_data(&raw) : "", hey_bytes_value_length(&raw));
  return hey_string("");
}

HeyValue hey_web_call_contained_with_handler(HeyWebHandlerFn handler, HeyValue callable, HeyValue request,
                                             HeyValue route, HeyValue mw_name, HeyValue silence) {
  static const char *const hey_web_contained_keys[3] = {"ok", "failed", "response"};
  char *name_owned = (mw_name.kind == HEY_STRING && hey_string_value_length(&mw_name) > 0)
                     ? hey_value_to_owned_cstr(mw_name) : NULL;
  const char *label = (name_owned && *name_owned) ? name_owned : (callable.kind == HEY_CALLABLE ? hey_callable_name(callable) : "");
  int do_silence = silence.kind == HEY_BOOL && silence.as.bool_value;
  int before_errors = hey_runtime_error_count();
  if (do_silence) hey_runtime_error_silence_push();
  int ok = 1, failed = 0;
  HeyValue resp = hey_web_call_contained(handler, label ? label : "", callable, request, &ok, route, &failed);
  if (do_silence) hey_runtime_error_silence_pop();
  if (failed || hey_runtime_error_count() != before_errors) {
    ok = 0;
    failed = 1;
    if (do_silence) hey_runtime_clear_error();
  }
  if ((!ok || resp.kind == HEY_NIL) && resp.kind == HEY_NIL) {
    ok = 0;
    resp = hey_web_error_response_value(500, failed ? "server_error" : "invalid_handler");
  }
  free(name_owned);
  HeyJsonObject *out = hey_json_shaped_new(hey_web_contained_keys, 3);
  HeyValue *vals = hey_json_shaped_values(out);
  vals[0] = hey_bool(ok != 0);
  vals[1] = hey_bool(failed != 0);
  vals[2] = hey_value_for_storage(resp);
  return hey_json_value_take(out);
}
HeyValue hey_web_call_contained_borrowed(HeyValue callable, HeyValue request, HeyValue route, HeyValue mw_name, HeyValue silence) {
  return hey_web_call_contained_with_handler(hey_web_compiled_callable_adapter, callable, request, route, mw_name, silence);
}

static HeyValue *hey_web_call_route_direct(HeyValue *callable_ptr, HeyValue *request_ptr, HeyValue *route_ptr, int recover_on) {
  HeyValue callable = callable_ptr ? *callable_ptr : hey_nil();
  HeyValue route = route_ptr ? *route_ptr : hey_nil();
  if (!hey_web_compiled_callable_accepts(&callable, 1)) {
    return hey_llvm_box_value(hey_web_error_response_value(500, recover_on ? "server_error" : "invalid_handler"));
  }
  int before_errors = hey_runtime_error_count();
  if (recover_on) hey_runtime_error_silence_push();
  unsigned long long now_ns = hey_web_batch_now_ns;
  unsigned long long budget_ns = hey_web_resolve_request_budget_ns();
  int need_watch = (route.kind != HEY_NIL) &&
                   (atomic_load_explicit(&hey_web_watch_threshold_ns, memory_order_relaxed) != 0);
  if (!now_ns && (need_watch || budget_ns)) now_ns = hey_now_ns();
  HeyWebWatchSlot *volatile watch = need_watch ? hey_web_watch_begin_at(route, now_ns) : NULL;
  const HeyValue *volatile route_ref = &route;
  void *volatile deadline = budget_ns ? hey_unit_deadline_begin_at(budget_ns, now_ns) : NULL;
  HeyRuntimeRecovery recovery;
  hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    hey_runtime_recovery_pop(&recovery, 1);
    hey_unit_deadline_end(deadline);
    hey_web_watch_end(watch);
    int timed_out = (hey_unit_failed_reason == HEY_UNIT_REASON_TIMEOUT);
    if (timed_out) hey_unit_failed_reason = HEY_UNIT_REASON_NONE;
    if (recover_on) {
      hey_runtime_error_silence_pop();
      hey_runtime_clear_error();
      return hey_llvm_box_value(hey_web_error_response_value(500, "server_error"));
    }
    if (hey_runtime_error_silence_depth == 0) {
      const char *why = timed_out ? "exceeded request budget" : "stopped by a runtime error";
      if (route_ref->kind == HEY_STRING) {
        fprintf(stderr, "hey: web handler on %.*s %s; answering 500\n",
                (int)hey_string_value_length(route_ref), hey_string_value_data(route_ref), why);
      } else {
        fprintf(stderr, "hey: web handler %s; answering 500\n", why);
      }
      fflush(stderr);
    }
    return hey_llvm_box_value(hey_web_error_response_value(500, timed_out ? "request_timeout" : "server_error"));
  }
  /* `request_ptr` is normally an owned/retained heap box (or tagged SMI) from compiled Hey code;
   * retain in O(1) when tagged SMI or box_refs != 0, cloning only for interior/unboxed pointers. */
  HeyValue *req_box;
  if (!request_ptr) {
    req_box = hey_llvm_box_value(hey_nil());
  } else if (((uintptr_t)request_ptr & 1u) != 0u ||
             __atomic_load_n(&request_ptr->box_refs, __ATOMIC_RELAXED) != 0u) {
    req_box = hey_llvm_box_retain(request_ptr);
  } else {
    req_box = hey_llvm_box_value(hey_value_clone(*request_ptr));
  }
  HeyValue *argv[] = {req_box};
  HeyValue *boxed = hey_rt_callable_invoke_owned_argv(&callable, argv, 1);
  hey_runtime_recovery_pop(&recovery, 0);
  hey_unit_deadline_end(deadline);
  hey_web_watch_end(watch);
  if (recover_on) hey_runtime_error_silence_pop();
  int had_err = (hey_runtime_error_count() != before_errors);
  if (had_err && recover_on) hey_runtime_clear_error();
  if (!boxed || boxed->kind == HEY_NIL) {
    if (boxed) hey_llvm_release_value_ptr(boxed);
    return hey_llvm_box_value(hey_web_error_response_value(500, recover_on ? "server_error" : (had_err ? "server_error" : "invalid_handler_result")));
  }
  if (had_err && recover_on) {
    hey_llvm_release_value_ptr(boxed);
    return hey_llvm_box_value(hey_web_error_response_value(500, "server_error"));
  }
  return boxed;
}

HeyValue *hey_llvm_web_call_route_value(HeyValue *callable, HeyValue *request, HeyValue *route, HeyValue *recover_on) {
  int rec = recover_on && recover_on->kind == HEY_BOOL && recover_on->as.bool_value;
  return hey_web_call_route_direct(callable, request, route, rec);
}

static HeyValue hey_web_compiled_serve_invoker(HeyValue dispatch_fn, HeyValue *armed, HeyValue *raw, HeyValue *peer) {
  if (dispatch_fn.kind != HEY_CALLABLE || !dispatch_fn.as.callable_value || !dispatch_fn.as.callable_value->entry)
    return hey_nil();
  HeyValue raw_taken = raw ? *raw : hey_nil();
  if (raw) *raw = hey_nil();
  HeyValue peer_taken = peer ? *peer : hey_nil();
  if (peer) *peer = hey_nil();
  HeyValue *argv[] = {
    hey_llvm_box_value(armed ? hey_value_clone(*armed) : hey_nil()),
    hey_llvm_box_value(raw_taken),
    hey_llvm_box_value(peer_taken),
  };
  HeyValue *boxed = hey_rt_callable_invoke_owned_argv(&dispatch_fn, argv, 3);
  return hey_runtime_take_boxed_value(boxed, hey_nil());
}

/* Each hook is its own unit of work. Run it on the serving owner with no pool lock held. */
static int hey_web_call_resource_hook(HeyValue callable, const HeyValue *resource, HeyValue *opened) {
  HeyRuntimeRecovery recovery;
  hey_runtime_recovery_push(&recovery);
  if (HEY_RUNTIME_RECOVERY_MARK(&recovery) != 0) {
    hey_runtime_recovery_pop(&recovery, 1);
    return 0;
  }
  HeyValue *argv[] = {resource ? hey_llvm_box_value(hey_value_clone(*resource)) : NULL};
  HeyValue *boxed = hey_rt_callable_invoke_owned_argv(&callable, argv, resource != NULL);
  hey_runtime_recovery_pop(&recovery, 0);
  HeyValue result = hey_runtime_take_boxed_value(boxed, hey_nil());
  const HeyValue *kind = hey_web_borrow_key_ref(result, "kind");
  const HeyValue *ok = hey_web_borrow_key_ref(result, "ok");
  const HeyValue *value = hey_web_borrow_key_ref(result, "value");
  int success = kind && kind->kind == HEY_STRING && hey_string_value_length(kind) == 6 &&
    memcmp(hey_string_value_data(kind), "result", 6) == 0 &&
    ok && ok->kind == HEY_BOOL && ok->as.bool_value && value;
  if (success && opened) *opened = hey_value_clone(*value);
  hey_value_release(result);
  return success;
}

HeyValue *hey_llvm_web_raw_string_value(HeyValue *raw) {
  return hey_llvm_box_value(hey_web_raw_string_borrowed(raw ? *raw : hey_nil()));
}

/* RFC 9110 sections 5.1, 5.5 and 5.6.2: field names are nonempty ASCII
 * tokens; values permit HTAB/SP/VCHAR/obs-text, never CR/LF/NUL/other CTL. */
static const uint8_t hey_web_tchar_table[256] = {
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

static inline int hey_web_is_space_byte(unsigned char b) {
  return b == 32 || (b >= 9 && b <= 13);
}

static inline int hey_web_scan_hdr_name(const unsigned char *p, size_t start, size_t stop) {
  if (start >= stop) return -1;
  int has_upper = 0;
  int bad_tok = 0;
  for (size_t i = start; i < stop; i++) {
    unsigned char b = p[i];
    if (b == 0) return -2;
    if (b >= 'A' && b <= 'Z') has_upper = 1;
    else if (!hey_web_tchar_table[b]) bad_tok = 1;
  }
  if (bad_tok) return -3;
  return has_upper ? 1 : 0;
}

static const char *hey_web_hdr_name_err(int code) {
  if (code == -2) return "HTTP header name: embedded NUL cannot cross a C-string boundary";
  if (code == -1) return "HTTP header name must be a nonempty token";
  return "HTTP header name contains an invalid token byte";
}

static const char *hey_web_hdr_val_err(const unsigned char *p, size_t start, size_t stop) {
  int bad_ctl = 0;
  for (size_t i = start; i < stop; i++) {
    unsigned char b = p[i];
    if (b == 0) return "HTTP header value: embedded NUL cannot cross a C-string boundary";
    if ((b < 32 && b != 9) || b == 127) bad_ctl = 1;
  }
  return bad_ctl ? "HTTP header value contains an invalid control byte" : NULL;
}

static const char *hey_web_path_err(const unsigned char *p, size_t start, size_t stop) {
  int bad_ctl = 0;
  for (size_t i = start; i < stop; i++) {
    unsigned char b = p[i];
    if (b == 0) return "HTTP request path: embedded NUL cannot cross a C-string boundary";
    if (b <= 32 || b == 127) bad_ctl = 1;
  }
  return bad_ctl ? "HTTP request path contains an invalid control byte" : NULL;
}

static HeyValue hey_web_parse_raw_err(const char *msg) {
  static const char *const res_keys[3] = {"ok", "error", "request"};
  HeyJsonObject *out = hey_json_shaped_new_uninit(res_keys, 3u);
  HeyValue *f = hey_json_shaped_values(out);
  f[0] = hey_bool(0);
  f[1] = hey_string(msg);
  f[2] = hey_nil();
  return hey_json_value_take(out);
}

static inline HeyValue hey_web_str_from_slice(const unsigned char *p, size_t len) {
  if (len == 0) return hey_string_from_str_owned(hey_str_empty());
  if (len <= HEY_STR_INLINE_MAX) {
    HeyStr s = hey_str_empty();
    s.length = (uint32_t)len;
    memcpy(s.bytes, p, len);
    return hey_string_from_str_owned(s);
  }
  return hey_string_from_range((const char *)p, len);
}

static size_t hey_web_find_crlf_range(const unsigned char *p, size_t start, size_t stop) {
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

static size_t hey_web_find_head_end(const unsigned char *p, size_t n) {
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
  HEY_WEB_CHUNK_INCOMPLETE = 0,
  HEY_WEB_CHUNK_COMPLETE = 1,
  HEY_WEB_CHUNK_BAD = 2,
  HEY_WEB_CHUNK_TOO_LARGE = 3
};

/* RFC 9112 §7.1 chunked transfer-coding scanner & optional decoder.
 * Validates hex chunk-size, optional ;chunk-ext, exact CRLF framing, terminating 0-chunk,
 * and optional RFC 9112 §7.1.2 trailer-section. Enforces max_bytes ceiling on framed request size. */
static int hey_web_chunked_scan(const unsigned char *buf, size_t len, size_t body_start,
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
          return (len > max_bytes) ? HEY_WEB_CHUNK_TOO_LARGE : HEY_WEB_CHUNK_INCOMPLETE;
        }
        if (buf[crlf + 1] != '\n') return HEY_WEB_CHUNK_BAD;
        found_crlf = 1;
        break;
      }
      if (c == '\n') return HEY_WEB_CHUNK_BAD;
      crlf++;
    }
    if (!found_crlf) {
      return (len > max_bytes) ? HEY_WEB_CHUNK_TOO_LARGE : HEY_WEB_CHUNK_INCOMPLETE;
    }
    if (crlf + 2 > max_bytes) return HEY_WEB_CHUNK_TOO_LARGE;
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
    if (!digits) return HEY_WEB_CHUNK_BAD;
    /* Optional BWS before chunk-ext ';', then chunk-ext until CRLF (no NUL/CTL except HTAB). */
    while (p < crlf && (buf[p] == ' ' || buf[p] == '\t')) p++;
    if (p < crlf) {
      if (buf[p] != ';') return HEY_WEB_CHUNK_BAD;
      for (size_t e = p; e < crlf; e++) {
        unsigned char c = buf[e];
        if ((c < 0x20 && c != '\t') || c == 0x7f) return HEY_WEB_CHUNK_BAD;
      }
    }
    pos = crlf + 2;
    if (chunk_size == 0) {
      /* RFC 9112 §7.1.2 trailer-section: zero or more field-lines followed by CRLF. */
      for (;;) {
        if (pos >= len) {
          return (len > max_bytes) ? HEY_WEB_CHUNK_TOO_LARGE : HEY_WEB_CHUNK_INCOMPLETE;
        }
        if (buf[pos] == '\r') {
          if (pos + 1 >= len) {
            return (len > max_bytes) ? HEY_WEB_CHUNK_TOO_LARGE : HEY_WEB_CHUNK_INCOMPLETE;
          }
          if (buf[pos + 1] != '\n') return HEY_WEB_CHUNK_BAD;
          pos += 2;
          if (pos > max_bytes) return HEY_WEB_CHUNK_TOO_LARGE;
          if (request_len_out) *request_len_out = pos;
          if (decoded_len_out) *decoded_len_out = decoded;
          return HEY_WEB_CHUNK_COMPLETE;
        }
        if (buf[pos] == '\n') return HEY_WEB_CHUNK_BAD;
        size_t tcrlf = pos;
        int tfound = 0;
        while (tcrlf < len) {
          unsigned char c = buf[tcrlf];
          if (c == '\r') {
            if (tcrlf + 1 >= len) {
              return (len > max_bytes) ? HEY_WEB_CHUNK_TOO_LARGE : HEY_WEB_CHUNK_INCOMPLETE;
            }
            if (buf[tcrlf + 1] != '\n') return HEY_WEB_CHUNK_BAD;
            tfound = 1;
            break;
          }
          if (c == '\n') return HEY_WEB_CHUNK_BAD;
          tcrlf++;
        }
        if (!tfound) {
          return (len > max_bytes) ? HEY_WEB_CHUNK_TOO_LARGE : HEY_WEB_CHUNK_INCOMPLETE;
        }
        if (tcrlf + 2 > max_bytes) return HEY_WEB_CHUNK_TOO_LARGE;
        const unsigned char *colon = (const unsigned char *)memchr(buf + pos, ':', tcrlf - pos);
        if (!colon) return HEY_WEB_CHUNK_BAD;
        size_t colon_off = (size_t)(colon - buf);
        if (hey_web_scan_hdr_name(buf, pos, colon_off) < 0) return HEY_WEB_CHUNK_BAD;
        if (hey_web_hdr_val_err(buf, colon_off + 1u, tcrlf) != NULL) return HEY_WEB_CHUNK_BAD;
        pos = tcrlf + 2;
      }
    }
    if (huge || chunk_size > (unsigned long long)(max_bytes - pos) ||
        (max_bytes - pos - (size_t)chunk_size) < 2u) {
      return HEY_WEB_CHUNK_TOO_LARGE;
    }
    size_t csz = (size_t)chunk_size;
    if (len < pos + csz + 2u) return HEY_WEB_CHUNK_INCOMPLETE;
    if (buf[pos + csz] != '\r' || buf[pos + csz + 1u] != '\n') return HEY_WEB_CHUNK_BAD;
    if (decode_out) memcpy(decode_out + decoded, buf + pos, csz);
    decoded += csz;
    pos += csz + 2u;
  }
}

/* Interned permanent HTTP method/path/header SDS strings + immortal empty object for zero-alloc parsing. */
enum {
  HEY_WEB_HDR_HOST = 0,
  HEY_WEB_HDR_USER_AGENT,
  HEY_WEB_HDR_ACCEPT,
  HEY_WEB_HDR_CONNECTION,
  HEY_WEB_HDR_CONTENT_TYPE,
  HEY_WEB_HDR_CONTENT_LENGTH,
  HEY_WEB_HDR_ACCEPT_ENCODING,
  HEY_WEB_HDR_ACCEPT_LANGUAGE,
  HEY_WEB_HDR_CACHE_CONTROL,
  HEY_WEB_HDR_AUTHORIZATION,
  HEY_WEB_HDR_COOKIE,
  HEY_WEB_HDR_REFERER,
  HEY_WEB_HDR_ORIGIN,
  HEY_WEB_HDR_X_REQUEST_ID,
  HEY_WEB_HDR_X_FORWARDED_FOR,
  HEY_WEB_HDR_X_FORWARDED_PROTO,
  HEY_WEB_HDR_TRANSFER_ENCODING,
  HEY_WEB_HDR_EXPECT,
  HEY_WEB_HDR_IF_NONE_MATCH,
  HEY_WEB_HDR_IF_MODIFIED_SINCE,
  HEY_WEB_HDR_RANGE,
  HEY_WEB_HDR_PRAGMA,
  HEY_WEB_HDR_TE,
  HEY_WEB_HDR_UPGRADE,
  HEY_WEB_HDR_COUNT
};

static const char *const hey_web_common_hdr_names[HEY_WEB_HDR_COUNT] = {
  "host", "user-agent", "accept", "connection", "content-type", "content-length",
  "accept-encoding", "accept-language", "cache-control", "authorization", "cookie",
  "referer", "origin", "x-request-id", "x-forwarded-for", "x-forwarded-proto",
  "transfer-encoding", "expect", "if-none-match", "if-modified-since", "range",
  "pragma", "te", "upgrade"
};

enum {
  HEY_WEB_METH_GET = 0,
  HEY_WEB_METH_POST,
  HEY_WEB_METH_PUT,
  HEY_WEB_METH_DELETE,
  HEY_WEB_METH_PATCH,
  HEY_WEB_METH_HEAD,
  HEY_WEB_METH_OPTIONS,
  HEY_WEB_METH_COUNT
};

static const char *const hey_web_common_methods[HEY_WEB_METH_COUNT] = {
  "GET", "POST", "PUT", "DELETE", "PATCH", "HEAD", "OPTIONS"
};

static pthread_once_t hey_web_intern_once = PTHREAD_ONCE_INIT;
static _Atomic int hey_web_intern_ready = 0;
static char *hey_web_hdr_sds[HEY_WEB_HDR_COUNT];
static char *hey_web_meth_sds[HEY_WEB_METH_COUNT];
static char *hey_web_peer_ipv4_loopback_sds;
static char *hey_web_peer_ipv6_loopback_sds;
static char *hey_web_peer_unix_sds;
static HeyJsonObject hey_web_empty_object = {
  .refs = HEY_IMMORTAL_REFS32,
  .count = 0,
  .capacity = 0,
  .shape_id = 0,
  .entries = NULL,
  .index = NULL,
  .keys_borrowed = 0,
  .in_region = 0
};

static char *hey_web_make_immortal_sds(const char *literal) {
  size_t len = strlen(literal);
  size_t total = sizeof(HeyStringBacking) + len + 1u;
  HeyStringBacking *b = (HeyStringBacking *)malloc(total);
  if (!b) { fprintf(stderr, "hey: out of memory\n"); abort(); }
  atomic_init(&b->refs, HEY_STR_IMMORTAL_REFS);
  char *data = (char *)(b + 1);
  memcpy(data, literal, len + 1u);
  b->base = data;
  b->length = len;
  b->cap_origin = 0;
  hey_string_backing_set(b, len, HEY_STRING_ORIGIN_INLINE);
  return data;
}

static void hey_web_intern_init(void) {
  for (int i = 0; i < HEY_WEB_HDR_COUNT; i++) {
    hey_web_hdr_sds[i] = hey_web_make_immortal_sds(hey_web_common_hdr_names[i]);
  }
  for (int i = 0; i < HEY_WEB_METH_COUNT; i++) {
    hey_web_meth_sds[i] = hey_web_make_immortal_sds(hey_web_common_methods[i]);
  }
  hey_web_peer_ipv4_loopback_sds = hey_web_make_immortal_sds("127.0.0.1");
  hey_web_peer_ipv6_loopback_sds = hey_web_make_immortal_sds("::1");
  hey_web_peer_unix_sds = hey_web_make_immortal_sds("unix");
  atomic_store_explicit(&hey_web_intern_ready, 1, memory_order_release);
}

static inline void hey_web_ensure_interned(void) {
  if (__builtin_expect(!atomic_load_explicit(&hey_web_intern_ready, memory_order_acquire), 0)) {
    pthread_once(&hey_web_intern_once, hey_web_intern_init);
  }
}

static inline HeyValue hey_web_peer_value(const char *peer_str, size_t peer_len) {
  if (peer_len == 9u && memcmp(peer_str, "127.0.0.1", 9) == 0) {
    return hey_sds_value(hey_web_peer_ipv4_loopback_sds);
  }
  if (peer_len == 4u && memcmp(peer_str, "unix", 4) == 0) {
    return hey_sds_value(hey_web_peer_unix_sds);
  }
  if (peer_len == 3u && memcmp(peer_str, "::1", 3) == 0) {
    return hey_sds_value(hey_web_peer_ipv6_loopback_sds);
  }
  return hey_web_str_from_slice((const unsigned char *)peer_str, peer_len);
}

static inline int hey_web_match_common_hdr_idx(const unsigned char *p, size_t len) {
  const char *s = (const char *)p;
  switch (len) {
    case 2:
      if (hey_ascii_strncasecmp(s, "te", 2) == 0) return HEY_WEB_HDR_TE;
      break;
    case 4:
      if (hey_ascii_strncasecmp(s, "host", 4) == 0) return HEY_WEB_HDR_HOST;
      break;
    case 5:
      if (hey_ascii_strncasecmp(s, "range", 5) == 0) return HEY_WEB_HDR_RANGE;
      break;
    case 6:
      if (hey_ascii_strncasecmp(s, "accept", 6) == 0) return HEY_WEB_HDR_ACCEPT;
      if (hey_ascii_strncasecmp(s, "cookie", 6) == 0) return HEY_WEB_HDR_COOKIE;
      if (hey_ascii_strncasecmp(s, "origin", 6) == 0) return HEY_WEB_HDR_ORIGIN;
      if (hey_ascii_strncasecmp(s, "expect", 6) == 0) return HEY_WEB_HDR_EXPECT;
      if (hey_ascii_strncasecmp(s, "pragma", 6) == 0) return HEY_WEB_HDR_PRAGMA;
      break;
    case 7:
      if (hey_ascii_strncasecmp(s, "referer", 7) == 0) return HEY_WEB_HDR_REFERER;
      if (hey_ascii_strncasecmp(s, "upgrade", 7) == 0) return HEY_WEB_HDR_UPGRADE;
      break;
    case 10:
      if (hey_ascii_strncasecmp(s, "connection", 10) == 0) return HEY_WEB_HDR_CONNECTION;
      if (hey_ascii_strncasecmp(s, "user-agent", 10) == 0) return HEY_WEB_HDR_USER_AGENT;
      break;
    case 12:
      if (hey_ascii_strncasecmp(s, "content-type", 12) == 0) return HEY_WEB_HDR_CONTENT_TYPE;
      if (hey_ascii_strncasecmp(s, "x-request-id", 12) == 0) return HEY_WEB_HDR_X_REQUEST_ID;
      break;
    case 13:
      if (hey_ascii_strncasecmp(s, "authorization", 13) == 0) return HEY_WEB_HDR_AUTHORIZATION;
      if (hey_ascii_strncasecmp(s, "cache-control", 13) == 0) return HEY_WEB_HDR_CACHE_CONTROL;
      if (hey_ascii_strncasecmp(s, "if-none-match", 13) == 0) return HEY_WEB_HDR_IF_NONE_MATCH;
      break;
    case 14:
      if (hey_ascii_strncasecmp(s, "content-length", 14) == 0) return HEY_WEB_HDR_CONTENT_LENGTH;
      break;
    case 15:
      if (hey_ascii_strncasecmp(s, "accept-encoding", 15) == 0) return HEY_WEB_HDR_ACCEPT_ENCODING;
      if (hey_ascii_strncasecmp(s, "accept-language", 15) == 0) return HEY_WEB_HDR_ACCEPT_LANGUAGE;
      if (hey_ascii_strncasecmp(s, "x-forwarded-for", 15) == 0) return HEY_WEB_HDR_X_FORWARDED_FOR;
      break;
    case 17:
      if (hey_ascii_strncasecmp(s, "transfer-encoding", 17) == 0) return HEY_WEB_HDR_TRANSFER_ENCODING;
      if (hey_ascii_strncasecmp(s, "x-forwarded-proto", 17) == 0) return HEY_WEB_HDR_X_FORWARDED_PROTO;
      if (hey_ascii_strncasecmp(s, "if-modified-since", 17) == 0) return HEY_WEB_HDR_IF_MODIFIED_SINCE;
      break;
    default:
      break;
  }
  return -1;
}

static inline char *hey_web_match_common_hdr(const unsigned char *p, size_t len) {
  int idx = hey_web_match_common_hdr_idx(p, len);
  return idx >= 0 ? hey_web_hdr_sds[idx] : NULL;
}

#define HEY_WEB_HDR_SHAPE_MAX_KEYS 8u
#define HEY_WEB_HDR_SHAPE_CACHE_CAP 256u

typedef struct {
  _Atomic uint64_t sig;
  _Atomic(const char *const *) keys;
} HeyWebHdrShapeSlot;

static HeyWebHdrShapeSlot hey_web_hdr_shape_cache[HEY_WEB_HDR_SHAPE_CACHE_CAP];

static const char *const *hey_web_intern_hdr_shape_keys(uint64_t sig, const uint8_t *hdr_ids, uint32_t count) {
  uint32_t mask = HEY_WEB_HDR_SHAPE_CACHE_CAP - 1u;
  uint32_t start = (uint32_t)((sig * 0x9e3779b97f4a7c15ULL) >> 56) & mask;
  for (uint32_t probe = 0; probe < 8u; probe++) {
    HeyWebHdrShapeSlot *slot = &hey_web_hdr_shape_cache[(start + probe) & mask];
    uint64_t cur = atomic_load_explicit(&slot->sig, memory_order_acquire);
    if (cur == sig) {
      return atomic_load_explicit(&slot->keys, memory_order_acquire);
    }
    if (cur == 0) break;
  }
  const char **arr = (const char **)malloc((size_t)count * sizeof(const char *));
  if (!arr) return NULL;
  for (uint32_t i = 0; i < count; i++) {
    arr[i] = hey_web_common_hdr_names[hdr_ids[i]];
  }
  for (uint32_t probe = 0; probe < 8u; probe++) {
    HeyWebHdrShapeSlot *slot = &hey_web_hdr_shape_cache[(start + probe) & mask];
    uint64_t cur = atomic_load_explicit(&slot->sig, memory_order_acquire);
    if (cur == sig) {
      free((void *)arr);
      return atomic_load_explicit(&slot->keys, memory_order_acquire);
    }
    if (cur == 0) {
      const char *const *null_keys = NULL;
      if (atomic_compare_exchange_strong_explicit(&slot->keys, &null_keys, (const char *const *)arr,
                                                  memory_order_release, memory_order_acquire)) {
        atomic_store_explicit(&slot->sig, sig, memory_order_release);
        return (const char *const *)arr;
      }
      uint64_t after = atomic_load_explicit(&slot->sig, memory_order_acquire);
      if (after == sig) {
        free((void *)arr);
        return atomic_load_explicit(&slot->keys, memory_order_acquire);
      }
    }
  }
  free((void *)arr);
  return NULL;
}

static inline HeyValue hey_web_method_value(const unsigned char *p, size_t len) {
  if (len == 3u && memcmp(p, "GET", 3) == 0) return hey_sds_value(hey_web_meth_sds[HEY_WEB_METH_GET]);
  if (len == 4u && memcmp(p, "POST", 4) == 0) return hey_sds_value(hey_web_meth_sds[HEY_WEB_METH_POST]);
  if (len == 3u && memcmp(p, "PUT", 3) == 0) return hey_sds_value(hey_web_meth_sds[HEY_WEB_METH_PUT]);
  if (len == 6u && memcmp(p, "DELETE", 6) == 0) return hey_sds_value(hey_web_meth_sds[HEY_WEB_METH_DELETE]);
  if (len == 5u && memcmp(p, "PATCH", 5) == 0) return hey_sds_value(hey_web_meth_sds[HEY_WEB_METH_PATCH]);
  if (len == 4u && memcmp(p, "HEAD", 4) == 0) return hey_sds_value(hey_web_meth_sds[HEY_WEB_METH_HEAD]);
  if (len == 7u && memcmp(p, "OPTIONS", 7) == 0) return hey_sds_value(hey_web_meth_sds[HEY_WEB_METH_OPTIONS]);
  return hey_web_str_from_slice(p, len);
}

/* Direct zero-copy raw HTTP request parser: reads straight from socket buffer or Hey String,
 * interns common methods/headers, shares immortal empty query/params objects, and slots
 * remote_addr / worker_resource directly into a single shaped record (zero map unshaping). */
static HeyValue hey_web_parse_raw_buf(const unsigned char *p, size_t n,
                                      const char *peer_str, size_t peer_len,
                                      const HeyValue *worker_resource,
                                      const char **err_out) {
  static const char *const req_keys_8[8] = {"method", "target", "path", "query", "query_string", "headers", "body", "params"};
  static const char *const req_keys_9_peer[9] = {"method", "target", "path", "query", "query_string", "headers", "body", "params", "remote_addr"};
  static const char *const req_keys_9_res[9] = {"method", "target", "path", "query", "query_string", "headers", "body", "params", "worker_resource"};
  static const char *const req_keys_10[10] = {"method", "target", "path", "query", "query_string", "headers", "body", "params", "remote_addr", "worker_resource"};
  hey_web_ensure_interned();
  if (err_out) *err_out = NULL;
  if (!p) { p = (const unsigned char *)""; n = 0; }

  size_t head_end = hey_web_find_head_end(p, n);
  size_t head_len = head_end;
  size_t body_start = (head_end < n) ? (head_end + 4u) : n;
  size_t line_len = hey_web_find_crlf_range(p, 0, head_len);

  const unsigned char *method_p = (const unsigned char *)"GET";
  size_t method_len = 3;
  const unsigned char *target_p = (const unsigned char *)"/";
  size_t target_len = 1;
  const unsigned char *sp1 = (const unsigned char *)memchr(p, ' ', line_len);
  if (sp1) {
    size_t sp1_off = (size_t)(sp1 - p);
    int mscan = hey_web_scan_hdr_name(p, 0, sp1_off);
    if (mscan < 0) {
      if (err_out) *err_out = hey_web_hdr_name_err(mscan);
      return hey_nil();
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
  const char *perr = hey_web_path_err(target_p, 0, path_len);
  if (perr) {
    if (err_out) *err_out = perr;
    return hey_nil();
  }

  HeyJsonObject *headers = NULL;
  int is_chunked = 0;
  size_t pos = (line_len < head_len) ? (line_len + 2u) : head_len;
  uint8_t fast_hdr_ids[HEY_WEB_HDR_SHAPE_MAX_KEYS];
  const unsigned char *fast_val_p[HEY_WEB_HDR_SHAPE_MAX_KEYS];
  size_t fast_val_len[HEY_WEB_HDR_SHAPE_MAX_KEYS];
  uint32_t fast_seen_mask = 0u;
  uint32_t fast_count = 0u;
  int fast_shaped = 1;

  while (pos < head_len) {
    size_t end_pos = hey_web_find_crlf_range(p, pos, head_len);
    const unsigned char *colon = (const unsigned char *)memchr(p + pos, ':', end_pos - pos);
    if (!colon) {
      if (headers) hey_json_object_release(headers);
      if (err_out) *err_out = "HTTP header is missing a colon";
      return hey_nil();
    }
    size_t colon_off = (size_t)(colon - p);
    int nscan = hey_web_scan_hdr_name(p, pos, colon_off);
    if (nscan < 0) {
      if (headers) hey_json_object_release(headers);
      if (err_out) *err_out = hey_web_hdr_name_err(nscan);
      return hey_nil();
    }
    size_t vs = colon_off + 1u;
    size_t ve = end_pos;
    const char *verr = hey_web_hdr_val_err(p, vs, ve);
    if (verr) {
      if (headers) hey_json_object_release(headers);
      if (err_out) *err_out = verr;
      return hey_nil();
    }
    while (vs < ve && hey_web_is_space_byte(p[vs])) vs++;
    while (ve > vs && hey_web_is_space_byte(p[ve - 1u])) ve--;
    size_t hlen = colon_off - pos;
    int hidx = hey_web_match_common_hdr_idx(p + pos, hlen);
    if (hidx == HEY_WEB_HDR_TRANSFER_ENCODING &&
        (ve - vs) == 7u && hey_ascii_strncasecmp((const char *)(p + vs), "chunked", 7) == 0) {
      is_chunked = 1;
    }
    if (fast_shaped && hidx >= 0 && fast_count < HEY_WEB_HDR_SHAPE_MAX_KEYS &&
        (fast_seen_mask & (1u << (unsigned)hidx)) == 0u) {
      fast_hdr_ids[fast_count] = (uint8_t)hidx;
      fast_val_p[fast_count] = p + vs;
      fast_val_len[fast_count] = ve - vs;
      fast_seen_mask |= (1u << (unsigned)hidx);
      fast_count++;
      pos = (end_pos < head_len) ? (end_pos + 2u) : head_len;
      continue;
    }
    if (fast_shaped) {
      fast_shaped = 0;
      headers = hey_json_object_new();
      for (uint32_t j = 0; j < fast_count; j++) {
        hey_json_object_set_take_sds(headers, hey_web_hdr_sds[fast_hdr_ids[j]],
                                     hey_web_str_from_slice(fast_val_p[j], fast_val_len[j]));
      }
    }
    HeyValue hval = hey_web_str_from_slice(p + vs, ve - vs);
    if (hidx >= 0) {
      hey_json_object_set_take_sds(headers, hey_web_hdr_sds[hidx], hval);
    } else if (nscan == 1) {
      char lbuf[256];
      char *dst = (hlen <= sizeof(lbuf)) ? lbuf : (char *)hey_xmalloc(hlen);
      for (size_t i = 0; i < hlen; i++) {
        unsigned char c = p[pos + i];
        dst[i] = (c >= 'A' && c <= 'Z') ? (char)(c + 32) : (char)c;
      }
      hey_json_object_set_take_range(headers, dst, hlen, hval);
      if (dst != lbuf) free(dst);
    } else {
      hey_json_object_set_take_range(headers, (const char *)(p + pos), hlen, hval);
    }
    pos = (end_pos < head_len) ? (end_pos + 2u) : head_len;
  }

  if (fast_shaped) {
    if (fast_count == 0u) {
      headers = &hey_web_empty_object;
    } else {
      uint64_t sig = 0;
      for (uint32_t j = 0; j < fast_count; j++) {
        sig |= ((uint64_t)(fast_hdr_ids[j] + 1u)) << (j * 8u);
      }
      const char *const *skeys = hey_web_intern_hdr_shape_keys(sig, fast_hdr_ids, fast_count);
      if (skeys) {
        headers = hey_json_shaped_new_uninit(skeys, fast_count);
        HeyValue *hv = hey_json_shaped_values(headers);
        for (uint32_t j = 0; j < fast_count; j++) {
          hv[j] = hey_web_str_from_slice(fast_val_p[j], fast_val_len[j]);
        }
      } else {
        headers = hey_json_object_new();
        for (uint32_t j = 0; j < fast_count; j++) {
          hey_json_object_set_take_sds(headers, hey_web_hdr_sds[fast_hdr_ids[j]],
                                       hey_web_str_from_slice(fast_val_p[j], fast_val_len[j]));
        }
      }
    }
  }

  HeyJsonObject *query_obj = &hey_web_empty_object;
  if (query_len > 0) {
    query_obj = hey_json_object_new();
    size_t qs = 0;
    while (qs < query_len) {
      const unsigned char *amp = (const unsigned char *)memchr(query_p + qs, '&', query_len - qs);
      size_t pe = amp ? (size_t)(amp - query_p) : query_len;
      size_t plen = pe - qs;
      if (plen > 0) {
        const unsigned char *eq = (const unsigned char *)memchr(query_p + qs, '=', plen);
        if (!eq) {
          hey_json_object_set_take_range(query_obj, (const char *)(query_p + qs), plen,
                                         hey_string_from_str_owned(hey_str_empty()));
        } else {
          size_t klen = (size_t)(eq - (query_p + qs));
          hey_json_object_set_take_range(query_obj, (const char *)(query_p + qs), klen,
                                         hey_web_str_from_slice(eq + 1u, pe - (qs + klen + 1u)));
        }
      }
      qs = amp ? (pe + 1u) : query_len;
    }
  }

  HeyValue body_val = hey_string_from_str_owned(hey_str_empty());
  if (is_chunked && n > body_start) {
    size_t raw_body_len = n - body_start;
    unsigned char *dec = (unsigned char *)hey_xmalloc(raw_body_len > 0 ? raw_body_len : 1u);
    size_t req_end = 0;
    size_t dec_len = 0;
    int cst = hey_web_chunked_scan(p, n, body_start, n + 1u, &req_end, dec, &dec_len);
    if (cst != HEY_WEB_CHUNK_COMPLETE) {
      free(dec);
      hey_json_object_release(query_obj);
      hey_json_object_release(headers);
      if (err_out) *err_out = "malformed chunked request body";
      return hey_nil();
    }
    body_val = hey_web_str_from_slice(dec, dec_len);
    free(dec);
  } else if (n > body_start) {
    body_val = hey_web_str_from_slice(p + body_start, n - body_start);
  }

  int has_peer = peer_str && peer_len > 0u;
  int has_res = worker_resource != NULL;
  HeyJsonObject *req;
  if (has_peer && has_res) req = hey_json_shaped_new_uninit(req_keys_10, 10u);
  else if (has_peer) req = hey_json_shaped_new_uninit(req_keys_9_peer, 9u);
  else if (has_res) req = hey_json_shaped_new_uninit(req_keys_9_res, 9u);
  else req = hey_json_shaped_new_uninit(req_keys_8, 8u);
  HeyValue *rf = hey_json_shaped_values(req);
  rf[0] = hey_web_method_value(method_p, method_len);
  HeyValue path_val = hey_web_str_from_slice(target_p, path_len);
  if (qmark) {
    rf[1] = hey_web_str_from_slice(target_p, target_len);
    rf[2] = path_val;
  } else {
    rf[1] = hey_value_clone(path_val);
    rf[2] = path_val;
  }
  rf[3] = hey_json_value_take(query_obj);
  rf[4] = query_len > 0 ? hey_web_str_from_slice(query_p, query_len) : hey_string_from_str_owned(hey_str_empty());
  rf[5] = hey_json_value_take(headers);
  rf[6] = body_val;
  rf[7] = hey_json_value_take(&hey_web_empty_object);
  if (has_peer && has_res) {
    rf[8] = hey_web_peer_value(peer_str, peer_len);
    rf[9] = hey_value_for_storage(hey_value_clone(*worker_resource));
  } else if (has_peer) {
    rf[8] = hey_web_peer_value(peer_str, peer_len);
  } else if (has_res) {
    rf[8] = hey_value_for_storage(hey_value_clone(*worker_resource));
  }
  return hey_json_value_take(req);
}

HeyValue *hey_llvm_web_parse_raw_checked_value(HeyValue *raw_in, HeyValue *peer_in) {
  static const char *const res_keys[3] = {"ok", "error", "request"};
  HeyValue owned_raw = hey_nil();
  const unsigned char *p = NULL;
  size_t n = 0;
  if (raw_in && raw_in->kind == HEY_STRING) {
    p = (const unsigned char *)hey_string_value_data(raw_in);
    n = hey_string_value_length(raw_in);
  } else {
    owned_raw = hey_web_raw_string_borrowed(raw_in ? *raw_in : hey_nil());
    if (owned_raw.kind == HEY_STRING) {
      p = (const unsigned char *)hey_string_value_data(&owned_raw);
      n = hey_string_value_length(&owned_raw);
    }
  }
  const char *peer_str = NULL;
  size_t peer_len = 0u;
  if (peer_in && peer_in->kind == HEY_STRING) {
    peer_str = hey_string_value_data(peer_in);
    peer_len = hey_string_value_length(peer_in);
  }
  const char *err = NULL;
  HeyValue req = hey_web_parse_raw_buf(p, n, peer_str, peer_len, NULL, &err);
  hey_value_release(owned_raw);
  if (req.kind == HEY_NIL) {
    return hey_llvm_box_value(hey_web_parse_raw_err(err ? err : "invalid HTTP request"));
  }
  HeyJsonObject *res = hey_json_shaped_new_uninit(res_keys, 3u);
  HeyValue *outf = hey_json_shaped_values(res);
  outf[0] = hey_bool(1);
  outf[1] = hey_string_from_str_owned(hey_str_empty());
  outf[2] = req;
  return hey_llvm_box_value(hey_json_value_take(res));
}

HeyValue *hey_llvm_web_call_contained_value(HeyValue *callable, HeyValue *request, HeyValue *route, HeyValue *mw_name, HeyValue *silence) {
  return hey_llvm_box_value(hey_web_call_contained_borrowed(
    callable ? *callable : hey_nil(),
    request ? *request : hey_nil(),
    route ? *route : hey_nil(),
    mw_name ? *mw_name : hey_nil(),
    silence ? *silence : hey_bool(0)));
}
typedef struct {
  int listen_fd;                 /* shared-listener case; per-worker case uses HeyWebWorkerArg.listen_fd */
  int close_listener;
  HeyValue dispatch_fn;
  HeyValue armed;
  HeyWebServeDispatchFn invoker;
  const HeyValue *resource_open;
  const HeyValue *resource_close;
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
  _Atomic long conns_live;         /* connections currently inside hey_web_serve_connection */
  _Atomic long conn_threads;       /* pool threads alive (created, not yet retired) */
  _Atomic long conn_threads_peak;  /* high-water mark of conn_threads */
  _Atomic long conn_rejected;      /* 503 refusals at the connection or readiness handler limit */
  long conn_cap;                   /* bounded-pool capacity actually in force */
  struct HeyWebConnPool *conn_pool;
  int capture_peer;
  int dispatch_takes_parsed;
  int date_header;
  int is_unix;
  size_t max_request_bytes;
} HeyWebServeState;

/* Per-worker argument: each worker may own a distinct SO_REUSEPORT listener fd, which removes the single-listener thundering herd. */
typedef struct {
  HeyWebServeState *state;
  int listen_fd;
} HeyWebWorkerArg;

/* Stage-(d) longevity, INFINITE serves only (max_requests < 0): monitor thread, shed watermark relative to the governing limit, async-signal-safe fatal handlers. */

#define HEY_WEB_DIAG_SLOT_MAX 384
#define HEY_WEB_MB (1024ULL * 1024ULL)

/* Fixed diagnostics path, written once at startup before any handler can run, then only read. */
static char hey_web_diag_path[512];
static char hey_web_bound_unix_path[128];

static void hey_web_unlink_bound_unix(void) {
#if !defined(_WIN32)
  if (hey_web_bound_unix_path[0]) {
    (void)unlink(hey_web_bound_unix_path);
    hey_web_bound_unix_path[0] = '\0';
  }
#endif
}

/* Double-buffered crash line: the monitor formats into the inactive slot and release-stores the index; handlers acquire-load and write() that slot verbatim. */
static char hey_web_diag_slot[2][HEY_WEB_DIAG_SLOT_MAX];
static size_t hey_web_diag_slot_len[2] = {0, 0};
static _Atomic int hey_web_diag_active = -1;   /* -1 until the first sample */

/* Shed watermark. SINGLE-WRITER: only the monitor thread stores here. */
static _Atomic long hey_web_shed_active = 0;   /* 0 = admit, 1 = shedding */

/* Async-signal-safe strlen substitute: POSIX does not list strlen itself as async-signal-safe. */
static size_t hey_web_asig_strlen(const char *s) {
  size_t n = 0;
  while (s && s[n]) n++;
  return n;
}

/* Emit the pre-formatted diagnostic to one fd using raw write() only. */
static void hey_web_diag_emit_fd(int fd, const char *cause) {
  static const char pre[] = "\nhey: web-runtime FATAL: ";
  static const char mid[] = "\nhey: last-known state: ";
  static const char none[] = "(monitor produced no sample yet)\n";
  ssize_t ignored;
  ignored = write(fd, pre, sizeof(pre) - 1);
  ignored = write(fd, cause, hey_web_asig_strlen(cause));
  ignored = write(fd, mid, sizeof(mid) - 1);
  int slot = atomic_load_explicit(&hey_web_diag_active, memory_order_acquire);
  if (slot == 0 || slot == 1) ignored = write(fd, hey_web_diag_slot[slot], hey_web_diag_slot_len[slot]);
  else ignored = write(fd, none, sizeof(none) - 1);
  (void)ignored;
}

/* Writes the diagnostic to stderr AND the fixed file; async-signal-safe (write/open/close only, errno saved and restored by the caller). */
static void hey_web_diag_emit_all(const char *cause) {
  hey_web_diag_emit_fd(STDERR_FILENO, cause);
  if (hey_web_diag_path[0]) {
    int fd = open(hey_web_diag_path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) { hey_web_diag_emit_fd(fd, cause); close(fd); }
  }
}

static void hey_web_fatal_handler(int sig) {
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
  hey_web_diag_emit_all(cause);
  hey_web_unlink_bound_unix();
  errno = saved_errno;
  /* SA_RESETHAND already restored SIG_DFL for this signal, so the re-raise really terminates -- the diagnostic must never make a fatal signal survivable. */
  raise(sig);
}

HEY_RT_INTERNAL void hey_web_install_fatal_handlers(void) {
  static int installed = 0;
  if (installed) return;
  installed = 1;
#if !defined(HEY_RUNTIME_NO_SIGALTSTACK)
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
  sa.sa_handler = hey_web_fatal_handler;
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
  HeyWebServeState *state;
  long interval_ms;
  unsigned long long soft_bytes;
  unsigned long long clear_bytes;
  unsigned long long hard_bytes;
  /* thresholds_armed 0 = OBSERVE-ONLY: no governing limit and no override, so soft/clear/hard have no anchor and MUST NOT be acted on. */
  int thresholds_armed;
  _Atomic int stop;
} HeyWebMonitorArg;

/* TEST-ONLY sample injection, read once at monitor start: it can only substitute the two sampled values, never move a threshold. */
typedef struct {
  int active;
  long kp_mb;        /* substituted kill-pressure sample, MB; 0 = "unmeasurable" */
  long kp_ticks;     /* apply kp_mb for the first N ticks; <=0 = forever */
  long kp_after_mb;  /* substituted kill-pressure sample after those ticks */
  int rss_active;
  long rss_mb;       /* substituted resident sample, MB */
} HeyWebMonitorInject;

static long hey_web_env_long(const char *name, int *present_out) {
  const char *e = name ? getenv(name) : NULL;  /* NULL: a test hook in the release build */
  if (present_out) *present_out = 0;
  if (!e || !e[0]) return 0;
  char *end = NULL;
  long v = strtol(e, &end, 10);
  if (end == e) return 0;
  if (present_out) *present_out = 1;
  return v;
}

static void hey_web_monitor_inject_load(HeyWebMonitorInject *inj) {
  int present = 0;
  memset(inj, 0, sizeof(*inj));
  long v = hey_web_env_long(HEY_TEST_HOOK("HEY_WEB_TEST_KP_MB"), &present);
  if (present && v >= 0) { inj->active = 1; inj->kp_mb = v; }
  inj->kp_ticks = hey_web_env_long(HEY_TEST_HOOK("HEY_WEB_TEST_KP_TICKS"), &present);
  if (!present) inj->kp_ticks = 0;
  inj->kp_after_mb = hey_web_env_long(HEY_TEST_HOOK("HEY_WEB_TEST_KP_AFTER_MB"), &present);
  if (!present) inj->kp_after_mb = 1;
  v = hey_web_env_long(HEY_TEST_HOOK("HEY_WEB_TEST_RSS_MB"), &present);
  if (present && v >= 0) { inj->rss_active = 1; inj->rss_mb = v; }
  if (inj->active || inj->rss_active) {
    fprintf(stderr, "hey: web longevity TEST INJECTION ACTIVE -- memory samples are SYNTHETIC "
                    "(kp=%ldMB kp_ticks=%ld kp_after=%ldMB rss=%ldMB, kp_injected=%d rss_injected=%d). "
                    "This must NEVER be set in production: the ceiling is being fed fabricated numbers.\n",
            inj->kp_mb, inj->kp_ticks, inj->kp_after_mb, inj->rss_mb, inj->active, inj->rss_active);
    fflush(stderr);
  }
}

HEY_RT_INTERNAL void *hey_web_monitor_main(void *arg) {
  HeyWebMonitorArg *m = (HeyWebMonitorArg *)arg;
  HeyWebServeState *state = m->state;
  long elapsed_ms = 0;
  long last_log_ms = 0;
  long ticks = 0;
  int shed = 0;
  /* N=3 consecutive over-hard samples (300 ms at the 100 ms tick) before self-termination; do NOT use a rate-of-change or wait-until-stable test -- Darwin's compressor flattens resident while kill pressure climbs. */
  int over_hard_streak = 0;
  const int HEY_WEB_HARD_CONFIRM_SAMPLES = 3;
  /* Degrade announcements fire on transition and then at most once per self-log interval, never per 100 ms tick. */
  int kp_ok = 1;
  int kp_degraded_announced = 0;
  HeyWebMonitorInject inject;
  hey_web_monitor_inject_load(&inject);
  for (;;) {
    /* 100 ms tick so shutdown join is not delayed by the (default 30 s) log interval and the watermark reacts within a burst. */
    struct timespec ts = {0, 100L * 1000L * 1000L};
    nanosleep(&ts, NULL);
    if (atomic_load_explicit(&m->stop, memory_order_acquire)) break;
    elapsed_ms += 100;
    ticks++;

    /* rss is REPORTING ONLY (self-log `rss=`); shed/ceiling decisions read kp: Darwin resident excludes compressed pages, so a ~13 KB/request leak reads ~715 MB while a 6,144 MB ceiling never fires. */
    unsigned long long rss = (unsigned long long)hey_memory_rss_bytes_builtin();
    unsigned long long kp  = (unsigned long long)hey_memory_kill_pressure_bytes_builtin();
    if (inject.rss_active) rss = (unsigned long long)inject.rss_mb * HEY_WEB_MB;
    if (inject.active) {
      long mb = (inject.kp_ticks > 0 && ticks > inject.kp_ticks) ? inject.kp_after_mb : inject.kp_mb;
      kp = (unsigned long long)mb * HEY_WEB_MB;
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
              kp / HEY_WEB_MB);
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
    int cur = atomic_load_explicit(&hey_web_diag_active, memory_order_relaxed);
    int next = (cur == 0) ? 1 : 0;
    /* Self-log fields are APPENDED, never inserted: every existing field keeps its meaning and position for archived lines and positional parsers. */
    int n = snprintf(hey_web_diag_slot[next], HEY_WEB_DIAG_SLOT_MAX,
                     "pid=%ld uptime=%lds rss=%lluMB accepted=%ld completed=%ld failed=%ld "
                     "shed_rejected=%ld workers_live=%ld/%ld shed=%d soft=%lluMB hard=%lluMB "
                     "kill_pressure=%lluMB kp_ok=%d serving=%ld conn_threads=%ld/%ld "
                     "conn_peak=%ld conn_rejected=%ld\n",
                     (long)getpid(), elapsed_ms / 1000, rss / HEY_WEB_MB,
                     accepted, completed, failed, rejected, live, state->workers_total,
                     shed, m->soft_bytes / HEY_WEB_MB, m->hard_bytes / HEY_WEB_MB,
                     kp / HEY_WEB_MB, kp_ok, serving, cthreads, state->conn_cap,
                     cpeak, crejected);
    hey_web_diag_slot_len[next] = (n > 0 && (size_t)n < HEY_WEB_DIAG_SLOT_MAX)
                                    ? (size_t)n : (HEY_WEB_DIAG_SLOT_MAX - 1);
    atomic_store_explicit(&hey_web_diag_active, next, memory_order_release);

    /* OBSERVE-ONLY short-circuit: with no governing limit and no override there is no threshold, so decisions are skipped while reporting continues. */
    if (m->thresholds_armed) {

    /* Two-threshold hysteresis: enter shed at soft, leave only at clear; a single threshold flaps once per sample. */
    if (!shed && kp >= m->soft_bytes) {
      shed = 1;
      atomic_store_explicit(&hey_web_shed_active, 1, memory_order_relaxed);
      fprintf(stderr, "hey: web SHED ENGAGED kill_pressure=%lluMB >= soft=%lluMB -- refusing new connections "
                      "with 503 until kill_pressure <= %lluMB (rss=%lluMB kp_ok=%d accepted=%ld completed=%ld)\n",
              kp / HEY_WEB_MB, m->soft_bytes / HEY_WEB_MB, m->clear_bytes / HEY_WEB_MB,
              rss / HEY_WEB_MB, kp_ok, accepted, completed);
      fflush(stderr);
    } else if (shed && kp <= m->clear_bytes) {
      shed = 0;
      atomic_store_explicit(&hey_web_shed_active, 0, memory_order_relaxed);
      fprintf(stderr, "hey: web SHED CLEARED kill_pressure=%lluMB <= clear=%lluMB -- admitting connections again "
                      "(rss=%lluMB kp_ok=%d shed_rejected=%ld)\n",
              kp / HEY_WEB_MB, m->clear_bytes / HEY_WEB_MB, rss / HEY_WEB_MB, kp_ok, rejected);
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
    if (over_hard_streak >= HEY_WEB_HARD_CONFIRM_SAMPLES) {
      fprintf(stderr, "hey: web HARD CEILING kill_pressure=%lluMB >= hard=%lluMB for %d consecutive samples "
                      "-- self-terminating LOUDLY (rss=%lluMB accepted=%ld completed=%ld failed=%ld "
                      "shed_rejected=%ld workers_live=%ld/%ld). Diagnostics: %s\n",
              kp / HEY_WEB_MB, m->hard_bytes / HEY_WEB_MB, over_hard_streak, rss / HEY_WEB_MB,
              accepted, completed, failed, rejected,
              live, state->workers_total, hey_web_diag_path[0] ? hey_web_diag_path : "(none)");
      fflush(stderr);
      hey_web_diag_emit_all("HARD CEILING self-termination (kill pressure above the configured hard "
                            "ceiling on consecutive samples)");
      _exit(97);
    }

    }  /* end m->thresholds_armed */

    if (m->interval_ms > 0 && elapsed_ms - last_log_ms >= m->interval_ms) {
      last_log_ms = elapsed_ms;
      HeyAllocSelflog alog;
      hey_alloc_selflog_snapshot(&alog);
      char extra_alloc[192];
      int extra_off = snprintf(extra_alloc, sizeof(extra_alloc),
                               " small_pages_mapped=%zu small_pool_pages=%zu small_return_calls=%zu",
                               alog.small_pages_mapped, alog.small_pool_pages, alog.small_return_calls);
      if (alog.has_mimalloc && extra_off > 0 && (size_t)extra_off < sizeof(extra_alloc)) {
        (void)snprintf(extra_alloc + extra_off, sizeof(extra_alloc) - (size_t)extra_off,
                       " mi_committed=%zuB mi_reserved=%zuB",
                       alog.mi_committed_bytes, alog.mi_reserved_bytes);
      }
      if (hey_alloc_stats_enabled) {
        /* Attribution build only: these counters cost throughput, are opt-in, and are attribution-only, never acceptance evidence. */
        unsigned long long logical =
          hey_alloc_shard_total(HEY_SHARD_XMALLOC_BYTES) +
          hey_alloc_shard_total(HEY_SHARD_STRDUP_BYTES);
        fprintf(stderr, "hey: web-selflog uptime=%lds rss=%lluMB logical_alloc=%lluMB "
                        "xmalloc_calls=%llu accepted=%ld completed=%ld failed=%ld shed_rejected=%ld "
                        "workers_live=%ld/%ld shed=%d kill_pressure=%lluMB kp_ok=%d "
                        "serving=%ld conn_threads=%ld/%ld conn_peak=%ld conn_rejected=%ld%s\n",
                elapsed_ms / 1000, rss / HEY_WEB_MB, logical / HEY_WEB_MB,
                hey_alloc_shard_total(HEY_SHARD_XMALLOC_CALLS),
                accepted, completed, failed, rejected, live, state->workers_total, shed,
                kp / HEY_WEB_MB, kp_ok, serving, cthreads, state->conn_cap, cpeak, crejected, extra_alloc);
      } else {
        fprintf(stderr, "hey: web-selflog uptime=%lds rss=%lluMB accepted=%ld completed=%ld "
                        "failed=%ld shed_rejected=%ld workers_live=%ld/%ld shed=%d "
                        "kill_pressure=%lluMB kp_ok=%d serving=%ld conn_threads=%ld/%ld "
                        "conn_peak=%ld conn_rejected=%ld%s\n",
                elapsed_ms / 1000, rss / HEY_WEB_MB, accepted, completed, failed, rejected,
                live, state->workers_total, shed, kp / HEY_WEB_MB, kp_ok,
                serving, cthreads, state->conn_cap, cpeak, crejected, extra_alloc);
      }
      /* Re-announce a degraded monitor once per self-log interval, not once per 100 ms tick. */
      if (!kp_ok) kp_degraded_announced = 0;
      fflush(stderr);
    }
  }
  return NULL;
}

static const char *hey_web_status_text(long status) {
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

static const char *hey_web_header_end(const char *data, size_t length) {
  size_t end = hey_web_find_head_end((const unsigned char *)data, length);
  return end < length ? (data + end) : NULL;
}


/* One persistent read buffer per LIVE connection: bytes read past a request's end are kept as the head of the next. */
typedef struct {
  char *buf;
  size_t len;   /* valid bytes in buf */
  size_t cap;   /* allocated bytes (buf holds cap+1 for a NUL terminator) */
} HeyWebConn;

typedef enum {
  HEY_WEB_REQ_OK = 0,     /* a complete request occupies buf[0 .. *req_len) */
  HEY_WEB_REQ_CLOSED,     /* peer closed / idle timeout with no pending request */
  HEY_WEB_REQ_REFUSED,    /* framing refused; *frame_out says which refusal to send */
} HeyWebReqStatus;

/* One request may occupy at most this many bytes, headers included. */
#define HEY_WEB_REQUEST_MAX_BYTES ((size_t)1024 * 1024)

/* How the buffered bytes frame the next request. Only COMPLETE may be dispatched; the three refusals end the
 * connection, because after a framing disagreement no later byte on it can be trusted as a request boundary. */
typedef enum {
  HEY_WEB_FRAME_INCOMPLETE = 0,
  HEY_WEB_FRAME_COMPLETE,
  HEY_WEB_FRAME_BAD,          /* 400: malformed, overflowing or conflicting Content-Length */
  HEY_WEB_FRAME_TOO_LARGE,    /* 413: declared body exceeds the request ceiling */
  HEY_WEB_FRAME_UNSUPPORTED,  /* 501: Transfer-Encoding is not implemented */
} HeyWebFrame;

static const char hey_web_reply_bad_request[] =
  "HTTP/1.1 400 Bad Request\r\ncontent-length: 0\r\nconnection: close\r\n\r\n";
static const char hey_web_reply_too_large[] =
  "HTTP/1.1 413 Content Too Large\r\ncontent-length: 0\r\nconnection: close\r\n\r\n";
static const char hey_web_reply_not_implemented[] =
  "HTTP/1.1 501 Not Implemented\r\ncontent-length: 0\r\nconnection: close\r\n\r\n";

static const char *hey_web_frame_refusal(HeyWebFrame frame, size_t *length, int *status) {
  const char *text = hey_web_reply_bad_request;
  int code = 400;
  if (frame == HEY_WEB_FRAME_TOO_LARGE) { text = hey_web_reply_too_large; code = 413; }
  else if (frame == HEY_WEB_FRAME_UNSUPPORTED) { text = hey_web_reply_not_implemented; code = 501; }
  if (length) *length = strlen(text);
  if (status) *status = code;
  return text;
}

/* Single-pass framing + HTTP keep-alive detection: computes both Content-Length framing and
 * Connection keep-alive without scanning headers twice. Uses memchr + single colon lookup
 * + field-length switch so non-framing headers skip in O(1). */
static HeyWebFrame hey_web_conn_frame_limit_ka(const char *buf, size_t len, size_t max_bytes,
                                               size_t *request_len_out, int *keep_alive_out) {
  if (max_bytes == 0) max_bytes = HEY_WEB_REQUEST_MAX_BYTES;
  *request_len_out = 0;
  if (keep_alive_out) *keep_alive_out = 0;
  const char *end = hey_web_header_end(buf, len);
  if (!end) return HEY_WEB_FRAME_INCOMPLETE;
  size_t header_len = (size_t)(end - buf) + 4;
  if (header_len > max_bytes) return HEY_WEB_FRAME_BAD;
  size_t limit = header_len - 4;
  size_t pos = hey_web_find_crlf_range((const unsigned char *)buf, 0, limit);
  int decision = 0;
  if (keep_alive_out) {
    if (__builtin_expect(pos >= 8u && memcmp(buf + pos - 8u, "HTTP/1.1", 8) == 0, 1)) {
      decision = 1;
    } else {
      for (size_t i = 0; i + 8 <= pos; i++) {
        if (hey_ascii_strncasecmp(buf + i, "HTTP/1.1", 8) == 0) { decision = 1; break; }
      }
    }
  }
  pos = pos < limit ? pos + 2 : limit;  /* the request line names no header */
  int bad = 0, transfer_encoding = 0, te_chunked = 0, te_unsupported = 0, have_length = 0, oversized = 0;
  unsigned long long body = 0;
  while (pos < limit) {
    size_t stop = hey_web_find_crlf_range((const unsigned char *)buf, pos, limit);
    const char *line = buf + pos;
    size_t line_len = stop - pos;
    const char *colon = (const char *)memchr(line, ':', line_len);
    if (colon) {
      size_t field = (size_t)(colon - line);
      size_t trimmed = field;
      while (trimmed > 0 && (line[trimmed - 1] == ' ' || line[trimmed - 1] == '\t')) trimmed--;
      if (trimmed == 14u && hey_ascii_strncasecmp(line, "content-length", 14) == 0) {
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
      } else if (trimmed == 17u && hey_ascii_strncasecmp(line, "transfer-encoding", 17) == 0) {
        if (trimmed != field) bad = 1;
        const char *value = colon + 1, *value_end = line + line_len;
        while (value < value_end && (*value == ' ' || *value == '\t')) value++;
        while (value_end > value && (value_end[-1] == ' ' || value_end[-1] == '\t')) value_end--;
        transfer_encoding++;
        if (value == value_end) {
          bad = 1;
        } else if (transfer_encoding == 1 && (size_t)(value_end - value) == 7u &&
                   hey_ascii_strncasecmp(value, "chunked", 7) == 0) {
          te_chunked = 1;
        } else if ((size_t)(value_end - value) == 7u && hey_ascii_strncasecmp(value, "chunked", 7) == 0) {
          bad = 1;
        } else {
          te_unsupported = 1;
        }
      } else if (keep_alive_out && trimmed == 10u && field == 10u &&
                 hey_ascii_strncasecmp(line, "connection", 10) == 0) {
        const char *v = colon + 1;
        const char *e = line + line_len;
        while (v < e && (*v == ' ' || *v == '\t')) v++;
        size_t vlen = (size_t)(e - v);
        if (vlen >= 5 && hey_ascii_strncasecmp(v, "close", 5) == 0) decision = 0;
        else if (vlen >= 10 && hey_ascii_strncasecmp(v, "keep-alive", 10) == 0) decision = 1;
      }
    }
    pos = stop < limit ? stop + 2 : limit;
  }
  /* RFC 9112 §6.3: reject messages containing BOTH Transfer-Encoding and Content-Length (smuggling). */
  if (transfer_encoding && have_length) return HEY_WEB_FRAME_BAD;
  if (bad) return HEY_WEB_FRAME_BAD;
  if (te_unsupported) return HEY_WEB_FRAME_UNSUPPORTED;
  if (te_chunked) {
    size_t req_len = 0;
    int cst = hey_web_chunked_scan((const unsigned char *)buf, len, header_len, max_bytes, &req_len, NULL, NULL);
    if (cst == HEY_WEB_CHUNK_INCOMPLETE) return HEY_WEB_FRAME_INCOMPLETE;
    if (cst == HEY_WEB_CHUNK_TOO_LARGE) return HEY_WEB_FRAME_TOO_LARGE;
    if (cst != HEY_WEB_CHUNK_COMPLETE) return HEY_WEB_FRAME_BAD;
    *request_len_out = req_len;
    if (keep_alive_out) *keep_alive_out = decision;
    return HEY_WEB_FRAME_COMPLETE;
  }
  if (oversized || body > (unsigned long long)(max_bytes - header_len)) return HEY_WEB_FRAME_TOO_LARGE;
  size_t request_len = header_len + (size_t)body;
  if (len < request_len) return HEY_WEB_FRAME_INCOMPLETE;
  *request_len_out = request_len;
  if (keep_alive_out) *keep_alive_out = decision;
  return HEY_WEB_FRAME_COMPLETE;
}

static int hey_web_conn_reserve_read(HeyWebConn *conn) {
  if (conn->len < conn->cap) return 1;
  size_t capacity = conn->cap ? conn->cap * 2 : 4096;
  char *buffer = (char *)realloc(conn->buf, capacity + 1);
  if (!buffer) return 0;
  conn->buf = buffer;
  conn->cap = capacity;
  return 1;
}

/* first_wait_ms bounds the wait for a new request's FIRST byte; body_wait_ms bounds waits once a partial request is buffered; leftovers survive. */
static HeyWebReqStatus hey_web_conn_read_request(int fd, HeyWebConn *c, size_t max_bytes, long first_wait_ms,
                                                 long body_wait_ms, size_t *req_len_out, int *keep_alive_out, HeyWebFrame *frame_out) {
  if (max_bytes == 0) max_bytes = HEY_WEB_REQUEST_MAX_BYTES;
  for (;;) {
    HeyWebFrame frame = hey_web_conn_frame_limit_ka(c->buf, c->len, max_bytes, req_len_out, keep_alive_out);
    *frame_out = frame;
    if (frame == HEY_WEB_FRAME_COMPLETE) return HEY_WEB_REQ_OK;
    if (frame != HEY_WEB_FRAME_INCOMPLETE) return HEY_WEB_REQ_REFUSED;
    if (!hey_web_conn_reserve_read(c)) { *frame_out = HEY_WEB_FRAME_BAD; return HEY_WEB_REQ_REFUSED; }
    ssize_t n = read(fd, c->buf + c->len, c->cap - c->len);
    if (n < 0 && errno == EINTR) continue;
    if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
      long wait = (c->len == 0) ? first_wait_ms : body_wait_ms;
      if (wait <= 0) wait = 5000;
      int ready = hey_wait_fd_readable(fd, wait);
      if (ready <= 0) return HEY_WEB_REQ_CLOSED;   /* idle timeout or poll error */
      continue;
    }
    if (n <= 0) return HEY_WEB_REQ_CLOSED;       /* peer closed */
    c->len += (size_t)n;
    c->buf[c->len] = '\0';
    if (c->len > max_bytes) {
      HeyWebFrame f = hey_web_conn_frame_limit_ka(c->buf, c->len, max_bytes, req_len_out, keep_alive_out);
      if (f == HEY_WEB_FRAME_COMPLETE) { *frame_out = f; return HEY_WEB_REQ_OK; }
      *frame_out = (f != HEY_WEB_FRAME_INCOMPLETE) ? f : HEY_WEB_FRAME_BAD;
      return HEY_WEB_REQ_REFUSED;
    }
  }
}

/* Slide any leftover (start of the next pipelined request) to the front so the next read sees it. */
static void hey_web_conn_consume(HeyWebConn *c, size_t consumed) {
  if (consumed >= c->len) { c->len = 0; if (c->buf) c->buf[0] = '\0'; return; }
  memmove(c->buf, c->buf + consumed, c->len - consumed);
  c->len -= consumed;
  c->buf[c->len] = '\0';
}

/* Borrows a value out of a JSON object by key WITHOUT cloning; the result aliases the object and must not be released. */
HEY_RT_INTERNAL HeyValue hey_web_borrow_key(HeyValue object, const char *key) {
  if (object.kind == HEY_JSON && object.as.json_value) {
    HeyValue *found = hey_json_find_value(object.as.json_value, key);
    if (found) return *found;
  }
  return hey_nil();
}

/* Numeric only (NI_NUMERICHOST): no resolver or blocking call on the serving path; returns 0 with `out` empty when the fd has no peer. Once per connection. */
static int hey_web_peer_address(int fd, char *out, size_t out_len) {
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

/* Announced ONCE per process; every later occurrence is already counted in state->failed by hey_web_serve_connection. */
static _Atomic int hey_web_writev_stall_announced;

/* Bound on consecutive writev rounds that transfer NOTHING, so a POLLOUT on a socket refusing every byte cannot spin forever. */
#define HEY_WEB_WRITEV_MAX_STALLED_ROUNDS 4096

/* EAGAIN is not failure (macOS accept() inherits listener O_NONBLOCK): returning 0 on EAGAIN truncated a 2 MiB body to 327123 bytes; timeout_ms bounds each wait. */
static int hey_web_writev_all(int fd, struct iovec *iov, int iovcnt, long timeout_ms) {
  /* A non-positive wait falls back to the same 5000 ms cap hey_web_conn_read_request uses, so no stall is unbounded. */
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
        if (++stalled_rounds > HEY_WEB_WRITEV_MAX_STALLED_ROUNDS) {
          if (!atomic_exchange_explicit(&hey_web_writev_stall_announced, 1, memory_order_relaxed)) {
            fprintf(stderr, "hey: web response abandoned -- the socket reported writable %d times without accepting a byte; the response is TRUNCATED\n",
                    HEY_WEB_WRITEV_MAX_STALLED_ROUNDS);
            fflush(stderr);
          }
          return 0;
        }
        int ready = hey_wait_fd_writable(fd, timeout_ms);
        if (ready <= 0) {
          if (!atomic_exchange_explicit(&hey_web_writev_stall_announced, 1, memory_order_relaxed)) {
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
    else if (++stalled_rounds > HEY_WEB_WRITEV_MAX_STALLED_ROUNDS) return 0;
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

/* Validate counted immutable header names before producing any socket bytes. */
static inline int hey_web_header_name_valid(const char *name, size_t length) {
  if (!name || length == 0u) return 0;
  for (size_t i = 0; i < length; i++) {
    if (!hey_web_tchar_table[(unsigned char)name[i]]) return 0;
  }
  return 1;
}

static int hey_web_header_name_require(const char *name, size_t length) {
  if (!hey_cstr_range_require(name, length, "HTTP header name")) return 0;
  if (!length) { hey_runtime_error("HTTP header name must be a nonempty token"); return 0; }
  for (size_t i = 0; i < length; i++) {
    if (!hey_web_tchar_table[(unsigned char)name[i]]) {
      hey_runtime_error("HTTP header name contains an invalid token byte");
      return 0;
    }
  }
  return 1;
}

/* Cached 1-second RFC 9110 HTTP Date header (opt-in via options.date_header: true). */
static pthread_mutex_t hey_web_date_mutex = PTHREAD_MUTEX_INITIALIZER;
static _Atomic time_t hey_web_date_cached_sec = 0;
static char hey_web_date_cached_line[40] = "date: Thu, 01 Jan 1970 00:00:00 GMT\r\n";

static void hey_web_get_date_header_line(char out[38]) {
  static const char *const wdays[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
  static const char *const mons[12] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
  time_t now = time(NULL);
  if (__builtin_expect(atomic_load_explicit(&hey_web_date_cached_sec, memory_order_acquire) != now, 0)) {
    pthread_mutex_lock(&hey_web_date_mutex);
    if (atomic_load_explicit(&hey_web_date_cached_sec, memory_order_relaxed) != now) {
      struct tm g;
#if defined(_WIN32)
      gmtime_s(&g, &now);
#else
      gmtime_r(&now, &g);
#endif
      snprintf(hey_web_date_cached_line, sizeof(hey_web_date_cached_line),
               "date: %s, %02d %s %04d %02d:%02d:%02d GMT\r\n",
               wdays[(unsigned)g.tm_wday % 7u], g.tm_mday, mons[(unsigned)g.tm_mon % 12u],
               g.tm_year + 1900, g.tm_hour, g.tm_min, g.tm_sec);
      atomic_store_explicit(&hey_web_date_cached_sec, now, memory_order_release);
    }
    memcpy(out, hey_web_date_cached_line, 37u);
    out[37] = '\0';
    pthread_mutex_unlock(&hey_web_date_mutex);
    return;
  }
  pthread_mutex_lock(&hey_web_date_mutex);
  memcpy(out, hey_web_date_cached_line, 37u);
  out[37] = '\0';
  pthread_mutex_unlock(&hey_web_date_mutex);
}

typedef struct {
  char *data;
  size_t length;
  size_t capacity;
  char inline_buf[2048];
} HeyWebHdrScratch;

static void hey_web_hdr_scratch_reserve(HeyWebHdrScratch *s, size_t extra) {
  size_t needed = s->length + extra + 1u;
  if (__builtin_expect(needed > s->capacity, 0)) {
    size_t next = s->capacity * 2u;
    while (next < needed) next *= 2u;
    if (s->data == s->inline_buf) {
      char *heap = (char *)hey_xmalloc(next);
      memcpy(heap, s->inline_buf, s->length);
      s->data = heap;
    } else {
      s->data = (char *)hey_xrealloc(s->data, next);
    }
    s->capacity = next;
  }
}

static void hey_web_hdr_scratch_append(HeyWebHdrScratch *s, const char *bytes, size_t len) {
  if (len == 0) return;
  hey_web_hdr_scratch_reserve(s, len);
  memcpy(s->data + s->length, bytes, len);
  s->length += len;
  s->data[s->length] = '\0';
}

/* Single-pass header value validation: returns 0 if ok, 1 if NUL byte, 2 if invalid CTL byte. */
static inline int hey_web_header_value_check(const char *value, size_t length) {
  for (size_t i = 0; i < length; i++) {
    unsigned char ch = (unsigned char)value[i];
    if (__builtin_expect(ch == 0u, 0)) return 1;
    if (__builtin_expect((ch < 32u && ch != '\t') || ch == 127u, 0)) return 2;
  }
  return 0;
}

static inline void hey_web_extract_response_fields(HeyValue response, long *status_out,
                                                   HeyValue *headers_out, const char **body_out,
                                                   size_t *body_len_out) {
  HeyValue status_v = hey_nil();
  const HeyValue *body_v = NULL;
  HeyValue headers = hey_nil();
  if (response.kind == HEY_JSON && response.as.json_value) {
    HeyJsonObject *robj = response.as.json_value;
    if ((robj->capacity & HEY_JSON_SHAPED_FLAG) && robj->count == 4u) {
      const char *const *rkeys = (const char *const *)robj->entries;
      if (rkeys[1][0] == 's' && strcmp(rkeys[1], "status") == 0 &&
          rkeys[2][0] == 'h' && strcmp(rkeys[2], "headers") == 0 &&
          rkeys[3][0] == 'b' && strcmp(rkeys[3], "body") == 0) {
        const HeyValue *rv = hey_json_shaped_values(robj);
        status_v = rv[1];
        headers = rv[2];
        body_v = &rv[3];
      } else {
        status_v = hey_web_borrow_key(response, "status");
        body_v = hey_web_borrow_key_ref(response, "body");
        headers = hey_web_borrow_key(response, "headers");
      }
    } else {
      status_v = hey_web_borrow_key(response, "status");
      body_v = hey_web_borrow_key_ref(response, "body");
      headers = hey_web_borrow_key(response, "headers");
    }
  }
  *status_out = status_v.kind == HEY_INT ? status_v.as.int_value : 200;
  *headers_out = headers;
  const char *body = "";
  size_t body_len = 0;
  if (body_v && body_v->kind == HEY_BYTES && hey_bytes_value_data(body_v)) {
    body = (const char *)hey_bytes_value_data(body_v);
    body_len = hey_bytes_value_length(body_v);
  } else if (body_v && body_v->kind == HEY_STRING && hey_string_value_data(body_v)) {
    body = hey_string_value_data(body_v);
    body_len = hey_string_value_length(body_v);
  }
  *body_out = body;
  *body_len_out = body_len;
}

static int hey_web_format_response_headers_nothrow(HeyValue response, int keep_alive, int emit_date,
                                                   HeyWebHdrScratch *hdr,
                                                   const char **body_out, size_t *body_len_out) {
  hdr->data = hdr->inline_buf;
  hdr->length = 0;
  hdr->capacity = sizeof(hdr->inline_buf);
  hdr->inline_buf[0] = '\0';
  *body_out = NULL;
  *body_len_out = 0;
  long status = 200;
  HeyValue headers = hey_nil();
  const char *body = "";
  size_t body_len = 0;
  hey_web_extract_response_fields(response, &status, &headers, &body, &body_len);

  /* Fast-path common responses with 1..8 string headers directly into inline_buf (zero malloc / hey_text_view). */
  const char *fast_status = NULL;
  size_t fast_status_len = 0u;
  if (headers.kind == HEY_JSON && headers.as.json_value) {
    switch (status) {
      case 200: fast_status = "HTTP/1.1 200 OK\r\n"; fast_status_len = 17u; break;
      case 201: fast_status = "HTTP/1.1 201 Created\r\n"; fast_status_len = 22u; break;
      case 204: fast_status = "HTTP/1.1 204 No Content\r\n"; fast_status_len = 25u; break;
      case 400: fast_status = "HTTP/1.1 400 Bad Request\r\n"; fast_status_len = 26u; break;
      case 404: fast_status = "HTTP/1.1 404 Not Found\r\n"; fast_status_len = 24u; break;
      case 500: fast_status = "HTTP/1.1 500 Internal Server Error\r\n"; fast_status_len = 36u; break;
      default: break;
    }
  }
  if (fast_status) {
    HeyJsonObject *hobj = headers.as.json_value;
    uint32_t end = (uint32_t)hey_json_object_count(hobj);
    if (end <= 8u) {
      char *p = hdr->inline_buf;
      char *limit = hdr->inline_buf + sizeof(hdr->inline_buf) - 128u;
      memcpy(p, fast_status, fast_status_len); p += fast_status_len;
      int fast_ok = 1;
      int fast_has_cl = 0;
      int fast_has_date = 0;
      for (uint32_t slot = hey_json_live_index_from(hobj, 0u, end);
           slot < end;
           slot = hey_json_live_index_from(hobj, slot + 1u, end)) {
        const char *k = hey_json_key_at(hobj, slot);
        size_t klen = hey_json_key_length_at(hobj, slot);
        if (!hey_web_header_name_valid(k, klen)) goto refused;
        HeyValue vtmp;
        HeyValue *vp = hey_json_value_at_into(hobj, slot, &vtmp);
        if (!vp || vp->kind != HEY_STRING) { fast_ok = 0; break; }
        const char *v = hey_string_value_data(vp);
        size_t vlen = hey_string_value_length(vp);
        if (vlen > 0u && (!v || hey_web_header_value_check(v, vlen) != 0)) goto refused;
        if (klen == 14u && hey_ascii_strncasecmp(k, "content-length", 14) == 0) fast_has_cl = 1;
        else if (emit_date && klen == 4u && hey_ascii_strncasecmp(k, "date", 4) == 0) fast_has_date = 1;
        if ((size_t)(limit - p) < klen + vlen + 4u) { fast_ok = 0; break; }
        memcpy(p, k, klen); p += klen;
        *p++ = ':'; *p++ = ' ';
        if (vlen > 0u) { memcpy(p, v, vlen); p += vlen; }
        *p++ = '\r'; *p++ = '\n';
      }
      if (fast_ok) {
        if (emit_date && !fast_has_date) {
          hey_web_get_date_header_line(p);
          p += 37u;
        }
        if (!fast_has_cl) {
          memcpy(p, "content-length: ", 16); p += 16;
          p += hey_i64_to_decimal(p, (int64_t)body_len);
          *p++ = '\r'; *p++ = '\n';
        }
        if (keep_alive) {
          memcpy(p, "connection: keep-alive\r\n\r\n", 26); p += 26;
        } else {
          memcpy(p, "connection: close\r\n\r\n", 21); p += 21;
        }
        *p = '\0';
        hdr->length = (size_t)(p - hdr->inline_buf);
        *body_out = body;
        *body_len_out = body_len;
        return 1;
      }
      hdr->inline_buf[0] = '\0';
    }
  }

  switch (status) {
    case 200: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 200 OK\r\n", 17); break;
    case 201: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 201 Created\r\n", 22); break;
    case 204: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 204 No Content\r\n", 25); break;
    case 400: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 400 Bad Request\r\n", 26); break;
    case 404: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 404 Not Found\r\n", 24); break;
    case 500: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 500 Internal Server Error\r\n", 36); break;
    default: {
      char num[24];
      int nlen = hey_i64_to_decimal(num, (int64_t)status);
      const char *stext = hey_web_status_text(status);
      size_t slen = strlen(stext);
      hey_web_hdr_scratch_reserve(hdr, 12u + (size_t)nlen + slen);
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
  if (headers.kind == HEY_JSON && headers.as.json_value) {
    HEY_JSON_FOREACH_KV(entry_key, entry_value, headers.as.json_value) {
      size_t key_length = hey_json_key_length_at(headers.as.json_value, entry_key__i);
      if (!hey_web_header_name_valid(entry_key, key_length)) goto refused;
      HeyTextView value = hey_text_view(entry_value);
      int vcheck = hey_web_header_value_check(value.data, value.length);
      if (__builtin_expect(vcheck != 0, 0)) {
        free(value.owned);
        goto refused;
      }
      if (key_length == 14 && hey_ascii_strncasecmp(entry_key, "content-length", 14) == 0) has_content_length = 1;
      else if (emit_date && key_length == 4 && hey_ascii_strncasecmp(entry_key, "date", 4) == 0) has_date = 1;
      hey_web_hdr_scratch_reserve(hdr, key_length + value.length + 4u);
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
    hey_web_get_date_header_line(dline);
    hey_web_hdr_scratch_append(hdr, dline, 37u);
  }
  if (!has_content_length) {
    char num[24];
    int nlen = hey_i64_to_decimal(num, (int64_t)body_len);
    hey_web_hdr_scratch_reserve(hdr, 18u + (size_t)nlen);
    char *p = hdr->data + hdr->length;
    memcpy(p, "content-length: ", 16); p += 16;
    memcpy(p, num, (size_t)nlen); p += (size_t)nlen;
    *p++ = '\r'; *p++ = '\n'; *p = '\0';
    hdr->length = (size_t)(p - hdr->data);
  }
  if (keep_alive) hey_web_hdr_scratch_append(hdr, "connection: keep-alive\r\n\r\n", 26);
  else hey_web_hdr_scratch_append(hdr, "connection: close\r\n\r\n", 21);
  *body_out = body;
  *body_len_out = body_len;
  return 1;
refused:
  if (hdr->data != hdr->inline_buf) free(hdr->data);
  hdr->data = hdr->inline_buf;
  hdr->length = 0;
  return 0;
}

static int hey_web_format_response_headers_opts(HeyValue response, int keep_alive, int emit_date,
                                                HeyWebHdrScratch *hdr,
                                                const char **body_out, size_t *body_len_out) {
  hdr->data = hdr->inline_buf;
  hdr->length = 0;
  hdr->capacity = sizeof(hdr->inline_buf);
  hdr->inline_buf[0] = '\0';
  *body_out = NULL;
  *body_len_out = 0;
  long status = 200;
  HeyValue headers = hey_nil();
  const char *body = "";
  size_t body_len = 0;
  hey_web_extract_response_fields(response, &status, &headers, &body, &body_len);
  switch (status) {
    case 200: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 200 OK\r\n", 17); break;
    case 201: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 201 Created\r\n", 22); break;
    case 204: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 204 No Content\r\n", 25); break;
    case 400: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 400 Bad Request\r\n", 26); break;
    case 404: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 404 Not Found\r\n", 24); break;
    case 500: hey_web_hdr_scratch_append(hdr, "HTTP/1.1 500 Internal Server Error\r\n", 36); break;
    default: {
      char num[24];
      int nlen = hey_i64_to_decimal(num, (int64_t)status);
      const char *stext = hey_web_status_text(status);
      size_t slen = strlen(stext);
      hey_web_hdr_scratch_reserve(hdr, 12u + (size_t)nlen + slen);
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
  if (headers.kind == HEY_JSON && headers.as.json_value) {
    HEY_JSON_FOREACH_KV(entry_key, entry_value, headers.as.json_value) {
      size_t key_length = hey_json_key_length_at(headers.as.json_value, entry_key__i);
      if (!hey_web_header_name_require(entry_key, key_length)) goto refused;
      HeyTextView value = hey_text_view(entry_value);
      int vcheck = hey_web_header_value_check(value.data, value.length);
      if (__builtin_expect(vcheck != 0, 0)) {
        free(value.owned);
        if (vcheck == 1) hey_cstr_range_error("HTTP header value");
        else hey_runtime_error("HTTP header value contains an invalid control byte");
        goto refused;
      }
      if (key_length == 14 && hey_ascii_strncasecmp(entry_key, "content-length", 14) == 0) has_content_length = 1;
      else if (emit_date && key_length == 4 && hey_ascii_strncasecmp(entry_key, "date", 4) == 0) has_date = 1;
      hey_web_hdr_scratch_reserve(hdr, key_length + value.length + 4u);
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
    hey_web_get_date_header_line(dline);
    hey_web_hdr_scratch_append(hdr, dline, 37u);
  }
  if (!has_content_length) {
    char num[24];
    int nlen = hey_i64_to_decimal(num, (int64_t)body_len);
    hey_web_hdr_scratch_reserve(hdr, 18u + (size_t)nlen);
    char *p = hdr->data + hdr->length;
    memcpy(p, "content-length: ", 16); p += 16;
    memcpy(p, num, (size_t)nlen); p += (size_t)nlen;
    *p++ = '\r'; *p++ = '\n'; *p = '\0';
    hdr->length = (size_t)(p - hdr->data);
  }
  if (keep_alive) hey_web_hdr_scratch_append(hdr, "connection: keep-alive\r\n\r\n", 26);
  else hey_web_hdr_scratch_append(hdr, "connection: close\r\n\r\n", 21);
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
static int hey_web_write_response_fd(int fd, HeyValue response, int keep_alive, int emit_date, long write_timeout_ms) {
  HeyWebHdrScratch hdr;
  const char *body = NULL;
  size_t body_len = 0;
  if (!hey_web_format_response_headers_opts(response, keep_alive, emit_date, &hdr, &body, &body_len)) return 0;

  int ok;
  if (hdr.data == hdr.inline_buf && hdr.length + body_len <= sizeof(hdr.inline_buf)) {
    if (body_len > 0) memcpy(hdr.inline_buf + hdr.length, body, body_len);
    struct iovec iov[1];
    iov[0].iov_base = hdr.inline_buf;
    iov[0].iov_len = hdr.length + body_len;
    ok = hey_web_writev_all(fd, iov, 1, write_timeout_ms);
  } else {
    struct iovec iov[2];
    iov[0].iov_base = hdr.data;
    iov[0].iov_len = hdr.length;
    iov[1].iov_base = (void *)body;
    iov[1].iov_len = body_len;
    ok = hey_web_writev_all(fd, iov, 2, write_timeout_ms);
  }
  if (hdr.data != hdr.inline_buf) free(hdr.data);
  return ok;
}

/* SO_NOSIGPIPE is Darwin-only defence in depth; writev has no MSG_NOSIGNAL, so Linux relies on the process-wide SIGPIPE SIG_IGN in hey_web_install_fatal_handlers. */
static void hey_web_socket_suppress_sigpipe(int fd) {
#ifdef SO_NOSIGPIPE
  int on = 1;
  (void)setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#else
  (void)fd;
#endif
}

/* Sockets must be close-on-exec or the sidecar spawn inherits live connections (spec 1212: 4 ESTABLISHED); macOS lacks SOCK_CLOEXEC/accept4, so fcntl(FD_CLOEXEC) follows. */
static int hey_fd_set_cloexec(int fd) {
  if (fd < 0) return 0;
  int flags = fcntl(fd, F_GETFD, 0);
  if (flags < 0) return 0;
  if (flags & FD_CLOEXEC) return 1;
  return fcntl(fd, F_SETFD, flags | FD_CLOEXEC) == 0;
}

/* socket() that is never inherited across exec; errno is preserved on failure for the caller's diagnostics. */
HEY_RT_INTERNAL int hey_socket_cloexec(int domain, int type, int protocol) {
#ifdef SOCK_CLOEXEC
  int fd = socket(domain, type | SOCK_CLOEXEC, protocol);
  if (fd >= 0) return fd;
  /* Only an errno meaning the kernel does not know the flag justifies a retry; report every other errno as-is. */
  if (errno != EINVAL && errno != EPROTONOSUPPORT) return -1;
#endif
  int plain = socket(domain, type, protocol);
  if (plain >= 0) (void)hey_fd_set_cloexec(plain);
  return plain;
}

/* accept() that is never inherited across exec; EINTR and every other error reach the caller untouched. */
HEY_RT_INTERNAL int hey_accept_cloexec(int listen_fd, struct sockaddr *addr, socklen_t *addr_len) {
  hey_turn_flush_sends();
#if defined(__linux__) && defined(__USE_GNU) && defined(SOCK_CLOEXEC)
  int fd = accept4(listen_fd, addr, addr_len, SOCK_CLOEXEC);
  if (fd >= 0) return fd;
  /* ENOSYS is the only "this kernel has no accept4" answer; EINTR and the rest belong to the caller. */
  if (errno != ENOSYS) return -1;
#endif
  int plain = accept(listen_fd, addr, addr_len);
  if (plain >= 0) (void)hey_fd_set_cloexec(plain);
  return plain;
}

/* Serve one accepted connection across successive keep-alive requests; the final response carries "connection: close". */
static void hey_web_serve_connection(HeyWebServeState *state, HeyValue *thread_armed, int fd) {
  if (!state->is_unix) {
    int nodelay = 1;
    (void)setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
  }
  HeyWebConn conn = { NULL, 0, 0 };
  /* Once per CONNECTION, and only when this service runs an access log. */
  char peer[128];
  peer[0] = '\0';
  size_t peer_len = 0u;
  if (state->capture_peer && hey_web_peer_address(fd, peer, sizeof(peer))) peer_len = strlen(peer);
  const HeyValue *worker_res = state->resource_open ? hey_web_borrow_key_ref(*thread_armed, "worker_resource") : NULL;
  for (;;) {
    size_t req_len = 0;
    int client_keepalive = 0;
    HeyWebFrame frame = HEY_WEB_FRAME_INCOMPLETE;
    HeyWebReqStatus st = hey_web_conn_read_request(fd, &conn, state->max_request_bytes, state->keepalive_idle_ms,
                                                   state->read_timeout_ms, &req_len, &client_keepalive, &frame);
    if (st == HEY_WEB_REQ_CLOSED) break;               /* idle timeout or peer closed: normal */
    if (st == HEY_WEB_REQ_REFUSED) {
      size_t refusal_len = 0;
      const char *refusal = hey_web_frame_refusal(frame, &refusal_len, NULL);
      (void)hey_write_all_fd_cstr(fd, refusal, refusal_len);
      atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed);
      break;
    }
    void *req_region = hey_region_push_turn();
    long prev_budget_ms = hey_web_current_request_budget_ms;
    hey_web_current_request_budget_ms = state->request_timeout_ms;
    HeyValue response = hey_nil();
    if (state->dispatch_takes_parsed && state->invoker == hey_web_compiled_serve_invoker &&
        state->dispatch_fn.kind == HEY_CALLABLE && state->dispatch_fn.as.callable_value &&
        state->dispatch_fn.as.callable_value->entry) {
      HeyValue parsed_req = hey_web_parse_raw_buf((const unsigned char *)conn.buf, req_len,
                                                  peer_len ? peer : NULL, peer_len, worker_res, NULL);
      hey_web_conn_consume(&conn, req_len);
      if (parsed_req.kind != HEY_NIL) {
        HeyValue *argv[] = {
          hey_llvm_box_value(hey_value_clone(*thread_armed)),
          hey_llvm_box_value(parsed_req),
        };
        HeyValue *boxed = hey_rt_callable_invoke_owned_argv(&state->dispatch_fn, argv, 2);
        response = hey_runtime_take_boxed_value(boxed, hey_nil());
      }
    } else {
      HeyValue raw_val = hey_string_from_range(conn.buf, req_len);
      hey_web_conn_consume(&conn, req_len);
      HeyValue peer_val = peer_len ? hey_string_from_range(peer, peer_len) : hey_nil();
      response = state->invoker ? state->invoker(state->dispatch_fn, thread_armed, &raw_val, &peer_val) : hey_nil();
      hey_value_release(raw_val);
      hey_value_release(peer_val);
    }
    hey_web_current_request_budget_ms = prev_budget_ms;
    if (response.kind == HEY_NIL) {
      hey_region_pop_turn(req_region);
      atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed);
      const char *bad = "HTTP/1.1 400 Bad Request\r\ncontent-length: 0\r\nconnection: close\r\n\r\n";
      (void)hey_write_all_fd_cstr(fd, bad, strlen(bad));
      break;
    }

    int keep = state->keepalive_enabled && client_keepalive;
    if (state->max_requests >= 0) keep = 0;

    int wrote = hey_web_write_response_fd(fd, response, keep, state->date_header, state->read_timeout_ms);
    hey_value_release(response);
    hey_region_pop_turn(req_region);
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
#define HEY_WEB_CONN_FD_RESERVE 16

/* Fraction of AVAILABLE descriptors a connection flood may consume; the complement is the handlers' descriptor budget. */
#define HEY_WEB_CONN_FD_NUM 1
#define HEY_WEB_CONN_FD_DEN 2

/* Fraction of a FINITE RLIMIT_AS that reserved pool stacks may occupy. */
#define HEY_WEB_CONN_AS_NUM 1
#define HEY_WEB_CONN_AS_DEN 4

/* Fraction of the governing MEMORY limit (cgroup memory.max, else machine RAM) that reserved pool stacks may occupy. */
#define HEY_WEB_CONN_MEM_NUM 1
#define HEY_WEB_CONN_MEM_DEN 8

/* Last resort when NO fd limit can be read from any source; announced as a last resort, never as a derivation. */
#define HEY_WEB_CONN_CAP_LAST_RESORT 64

/* Sanity ceiling applied to EVERY source including explicit ones: 65536 threads at the default 1 MiB stack is 64 GiB of reserved address space. */
#define HEY_WEB_CONN_CAP_MAX     65536

/* Pool-thread stack, set EXPLICITLY rather than inherited; see the attr built in hey_web_conn_pool_init. */
#define HEY_WEB_CONN_STACK_KB_DEFAULT 1024

/* How long a pool thread stays parked before retiring, so a spike does not leave `cap` threads resident forever. */
#define HEY_WEB_CONN_IDLE_MS_DEFAULT 10000

/* The cap and the reason for the cap must never be reported apart, so they travel as one value. */
typedef struct {
  long cap;             /* connections that may be served simultaneously */
  const char *source;   /* "option" | "env" | "derived" | "last_resort" */
  long limit;           /* the governing limit the derivation read, 0 = none read */
  const char *anchor;   /* which anchor bound it: "rlimit_nofile" | "address_space" | "" */
  long reserve;         /* descriptors held back before the fraction */
  long stack_kb;        /* per-thread stack, so the arithmetic is reproducible */
  int  clamped_max;     /* the sanity ceiling was hit */
} HeyWebConnBound;

/* Resolved here rather than inside pool_init because the address-space anchor needs the stack size to size the cap. */
static long hey_web_conn_stack_kb(void) {
  long stack_kb = HEY_WEB_CONN_STACK_KB_DEFAULT;
  const char *e = getenv("HEY_WEB_CONN_STACK_KB");
  if (e && e[0]) { long v = strtol(e, NULL, 10); if (v > 0) stack_kb = v; }
  return stack_kb;
}

/* Reads RLIMIT_NOFILE then _SC_OPEN_MAX; returns 0 for "could not determine", which the caller must announce rather than paper over. */
static long hey_web_conn_fd_limit(void) {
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
static HeyWebConnBound hey_web_conn_resolve_bound(HeyValue options, long workers, int evented) {
  HeyWebConnBound b;
  memset(&b, 0, sizeof(b));
  b.source = "derived";
  b.anchor = "";
  b.stack_kb = hey_web_conn_stack_kb();
  /* Read unconditionally so `limit` always means the governing limit AS OBSERVED and 0 means "could not determine", never "did not look". */
  b.limit = hey_web_conn_fd_limit();

  long explicit_cap = hey_web_int_key_or(options, "max_connections", 0);
  if (explicit_cap > 0) {
    b.cap = explicit_cap;
    b.source = "option";
  } else {
    const char *e = getenv("HEY_WEB_MAX_CONNECTIONS");
    if (e && e[0]) {
      long v = strtol(e, NULL, 10);
      if (v > 0) { b.cap = v; b.source = "env"; }
    }
  }

  if (b.cap <= 0) {
    /* DERIVED. Reserve comes off the top, then the fraction. */
    long limit = b.limit;
    if (limit <= 0) {
      b.cap = HEY_WEB_CONN_CAP_LAST_RESORT;
      b.source = "last_resort";
      b.anchor = "";
    } else {
      b.reserve = HEY_WEB_CONN_FD_RESERVE + workers;
      long available = limit - b.reserve;
      if (available < 1) available = 1;
      b.cap = (available * HEY_WEB_CONN_FD_NUM) / HEY_WEB_CONN_FD_DEN;
      b.anchor = "rlimit_nofile";
      /* Evented connections occupy ~4 KB of slab state instead of a per-connection thread stack. */
      unsigned long long per_conn = evented ? 4096ull : ((unsigned long long)b.stack_kb * 1024ull);
      /* SECOND ANCHOR: a finite address-space limit; inert when infinite. */
      struct rlimit as;
      if (per_conn > 0 && getrlimit(RLIMIT_AS, &as) == 0 &&
          as.rlim_cur != RLIM_INFINITY && as.rlim_cur > 0) {
        unsigned long long budget =
          ((unsigned long long)as.rlim_cur / HEY_WEB_CONN_AS_DEN) * HEY_WEB_CONN_AS_NUM;
        long as_cap = (long)(budget / per_conn);
        if (as_cap < b.cap) { b.cap = as_cap; b.anchor = "address_space"; }
      }
      /* THIRD ANCHOR: the governing memory limit, the same source the shed thresholds read; this is the anchor that binds on an ordinary box. */
      long mem_total = hey_memory_total_bytes_builtin();
      if (per_conn > 0 && mem_total > 0) {
        unsigned long long budget =
          ((unsigned long long)mem_total / HEY_WEB_CONN_MEM_DEN) * HEY_WEB_CONN_MEM_NUM;
        long mem_cap = (long)(budget / per_conn);
        if (mem_cap < b.cap) { b.cap = mem_cap; b.anchor = "memory_limit"; }
      }
    }
  }

  if (b.cap > HEY_WEB_CONN_CAP_MAX) { b.cap = HEY_WEB_CONN_CAP_MAX; b.clamped_max = 1; }
  /* A cap of zero is not a policy, so the floor is one served connection. */
  if (b.cap < 1) b.cap = 1;
  return b;
}

typedef struct HeyWebConnPool {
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
  HeyWebServeState *state;
} HeyWebConnPool;

static const char hey_web_connection_busy[] =
  "HTTP/1.1 503 Service Unavailable\r\ncontent-length: 0\r\nconnection: close\r\nretry-after: 1\r\n\r\n";

static ssize_t hey_web_send_socket(int fd, const char *data, size_t length) {
  int flags = 0;
#ifdef MSG_NOSIGNAL
  flags = MSG_NOSIGNAL;
#endif
  ssize_t sent;
  do { sent = send(fd, data, length, flags); } while (sent < 0 && errno == EINTR);
  return sent;
}

static void hey_web_refuse_connection(int fd) {
  size_t sent = 0;
  while (sent < sizeof(hey_web_connection_busy) - 1) {
    ssize_t n = hey_web_send_socket(fd, hey_web_connection_busy + sent, sizeof(hey_web_connection_busy) - 1 - sent);
    if (n <= 0) break;
    sent += (size_t)n;
  }
  close(fd);
}

/* Each serving worker calls its own isolated copy of the resource hooks. A hook such as bind(open, spec) carries
 * plain-refcount captures, so one callable shared by every worker thread loses refcount updates and frees the
 * captured record under load. */
typedef struct {
  HeyValue open;
  HeyValue close;
} HeyWebWorkerHooks;

static HeyWebWorkerHooks hey_web_worker_hooks_take(const HeyWebServeState *state) {
  HeyWebWorkerHooks hooks = { hey_nil(), hey_nil() };
  if (state->resource_open) hooks.open = hey_value_copy_isolated(*state->resource_open);
  if (state->resource_close) hooks.close = hey_value_copy_isolated(*state->resource_close);
  return hooks;
}

static void hey_web_worker_hooks_release(HeyWebWorkerHooks *hooks) {
  hey_value_release(hooks->open);
  hey_value_release(hooks->close);
  hooks->open = hey_nil();
  hooks->close = hey_nil();
}

static int hey_web_worker_resource_open(HeyWebServeState *state, const HeyWebWorkerHooks *hooks, HeyValue *armed) {
  HeyValue resource = hey_nil();
  if (!hey_web_call_resource_hook(hooks->open, NULL, &resource)) {
    fprintf(stderr, "hey: Web.serve worker resource open failed; answering 503\n");
    atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed);
    return 0;
  }
  hey_json_object_set_take(armed->as.json_value, "worker_resource", resource);
  return 1;
}

static void hey_web_worker_resource_close(HeyWebServeState *state, const HeyWebWorkerHooks *hooks, HeyValue armed) {
  const HeyValue *resource = hey_web_borrow_key_ref(armed, "worker_resource");
  if (!hey_web_call_resource_hook(hooks->close, resource, NULL)) {
    fprintf(stderr, "hey: Web.serve worker resource close failed\n");
    atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed);
  }
}

static void *hey_web_conn_thread_main(void *arg) {
  hey_safepoint_thread_start();
  HeyWebConnPool *pool = (HeyWebConnPool *)arg;
  HeyWebServeState *state = pool->state;
  hey_alloc_shard_bind_thread();
  HeyValue thread_armed = hey_value_copy_isolated(state->armed);
  HeyWebWorkerHooks hooks = hey_web_worker_hooks_take(state);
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
        if (!hey_web_worker_resource_open(state, &hooks, &thread_armed)) {
          hey_web_refuse_connection(fd);
          pthread_mutex_lock(&pool->mutex);
          break;
        }
        resource_opened = 1;
      }
      atomic_fetch_add_explicit(&state->conns_live, 1, memory_order_relaxed);
      hey_web_serve_connection(state, &thread_armed, fd);
      atomic_fetch_sub_explicit(&state->conns_live, 1, memory_order_relaxed);
      idle_collected = 0;
      pthread_mutex_lock(&pool->mutex);
      continue;
    }
    if (pool->stop) break;
    if (!idle_collected) {
      idle_collected = 1;
      pthread_mutex_unlock(&pool->mutex);
      hey_thread_idle_collect();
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
    hey_web_worker_resource_close(state, &hooks, thread_armed);
    hey_value_release(thread_armed);
    pthread_mutex_lock(&pool->mutex);
  }
  pool->live--;
  atomic_store_explicit(&state->conn_threads, pool->live, memory_order_relaxed);
  if (pool->live == 0) pthread_cond_broadcast(&pool->drained);
  pthread_mutex_unlock(&pool->mutex);
  if (!resource_opened) hey_value_release(thread_armed);
  hey_web_worker_hooks_release(&hooks);
  return NULL;
}

/* Returns 1 when the pool has taken ownership of fd, 0 when the caller must refuse it (503 + close). */
static int hey_web_conn_pool_submit(HeyWebConnPool *pool, int fd) {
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
  atomic_store_explicit(&hey_concurrent_user_threads, 1, memory_order_release);
  int rc = pthread_create(&th, &pool->attr, hey_web_conn_thread_main, pool);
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

static int hey_web_conn_pool_init(HeyWebConnPool *pool, HeyWebServeState *state,
                                  long cap, long stack_kb) {
  memset(pool, 0, sizeof(*pool));
  pool->state = state;
  pool->cap = cap;
  pool->idle_ms = HEY_WEB_CONN_IDLE_MS_DEFAULT;
  { const char *e = getenv("HEY_WEB_CONN_IDLE_MS");
    if (e && e[0]) { long v = strtol(e, NULL, 10); if (v >= 100) pool->idle_ms = v; } }
  pool->fds = (int *)calloc((size_t)cap, sizeof(int));
  if (!pool->fds) return 0;
  if (pthread_mutex_init(&pool->mutex, NULL) != 0) { free(pool->fds); pool->fds = NULL; return 0; }
  if (pthread_cond_init(&pool->work, NULL) != 0) { pthread_mutex_destroy(&pool->mutex); free(pool->fds); pool->fds = NULL; return 0; }
  if (pthread_cond_init(&pool->drained, NULL) != 0) { pthread_cond_destroy(&pool->work); pthread_mutex_destroy(&pool->mutex); free(pool->fds); pool->fds = NULL; return 0; }
  pthread_attr_init(&pool->attr);
  /* Threads are DETACHED (any may retire on its idle timeout), so shutdown waits on `drained` until live reaches 0 instead of joining. */
  pthread_attr_setdetachstate(&pool->attr, PTHREAD_CREATE_DETACHED);
  /* Stack is set explicitly, never inherited: at cap 1024 an inherited 64 MB RLIMIT_STACK reserves 64 GB, so 1 MiB is pinned (override HEY_WEB_CONN_STACK_KB). */
  size_t stack_bytes = (size_t)stack_kb * 1024u;
  if (stack_bytes < (size_t)PTHREAD_STACK_MIN) stack_bytes = (size_t)PTHREAD_STACK_MIN;
  if (pthread_attr_setstacksize(&pool->attr, stack_bytes) != 0) {
    /* Announce a rejected stack size loudly: threads then run on the inherited default and the cap no longer bounds address space. */
    fprintf(stderr, "hey: web connection pool could not set a %zu-byte thread stack; "
                    "falling back to the platform default (set HEY_WEB_CONN_STACK_KB to a "
                    "page-aligned value the platform accepts)\n", stack_bytes);
    fflush(stderr);
  }
  pool->ready = 1;
  return 1;
}

/* Stop admitting, drain in-flight connections, and wait for every pool thread; called after the acceptors joined, so no submit can race it. */
static void hey_web_conn_pool_shutdown(HeyWebConnPool *pool) {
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

static void *hey_web_worker_main(void *arg) {
  hey_safepoint_thread_start();
  HeyWebWorkerArg *warg = (HeyWebWorkerArg *)arg;
  HeyWebServeState *state = warg->state;
  int listen_fd = warg->listen_fd;
  /* Bind a process-wide alloc shard id here, not a pool-local index (it would collide with the actor pool's 0..N-1); covers what the accept loop allocates. */
  hey_alloc_shard_bind_thread();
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
    do { fd = hey_accept_cloexec(listen_fd, (struct sockaddr *)&addr, &addr_len); } while (fd < 0 && errno == EINTR);
    if (fd < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) continue;  /* lost the accept race */
      atomic_fetch_add_explicit(&state->failed, 1, memory_order_relaxed);
      continue;
    }
    /* SO_NOSIGPIPE here, the one choke point every accepted socket passes, and not in hey_web_serve_connection: the two 503 refusal writes below use the fd first. */
    hey_web_socket_suppress_sigpipe(fd);
    /* Stage-(d) shed: one relaxed read of a single-writer flag per accepted connection, never per request; above the soft watermark refuse with a static 503 string. */
    if (atomic_load_explicit(&hey_web_shed_active, memory_order_relaxed)) {
      hey_web_refuse_connection(fd);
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
    if (!hey_web_conn_pool_submit(state->conn_pool, fd)) {
      hey_web_refuse_connection(fd);
      atomic_fetch_add_explicit(&state->conn_rejected, 1, memory_order_relaxed);
    }
  }
  atomic_fetch_sub_explicit(&state->workers_live, 1, memory_order_relaxed);
  return NULL;
}

static int hey_web_parse_listener_addr(const char *host, long port, struct sockaddr_storage *out,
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

static const char *hey_web_unix_path_from_host(const char *host) {
  if (!host) return NULL;
  if (strncmp(host, "unix://", 7) == 0) return host + 7;
  if (strncmp(host, "unix:", 5) == 0) return host + 5;
  return NULL;
}

static int hey_web_unix_path_valid(const char *path, char *error, size_t error_len) {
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

static int hey_web_bind_unix_listener(const char *path, char *error, size_t error_len) {
  if (!hey_web_unix_path_valid(path, error, error_len)) return -1;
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
  int fd = hey_socket_cloexec(AF_UNIX, SOCK_STREAM, 0);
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
  if (listen(fd, HEY_LISTEN_BACKLOG) != 0) {
    snprintf(error, error_len, "listen(%s) failed: %s", path, strerror(errno));
    close(fd);
    (void)unlink(path);
    return -1;
  }
  return fd;
#endif
}

static int hey_web_bind_listener(const char *host, long port, char *error, size_t error_len, long *actual_port, int reuseport) {
  struct sockaddr_storage storage;
  socklen_t addr_len = 0;
  int v6_wildcard = 0;
  if (!hey_web_parse_listener_addr(host, port, &storage, &addr_len, &v6_wildcard)) {
    snprintf(error, error_len, "unsupported host for Web.serve: %s", host ? host : "");
    return -1;
  }
  int fd = hey_socket_cloexec((int)storage.ss_family, SOCK_STREAM, 0);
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
  if (listen(fd, HEY_LISTEN_BACKLOG) != 0) { snprintf(error, error_len, "listen failed: %s", strerror(errno)); close(fd); return -1; }
  struct sockaddr_storage bound;
  socklen_t len = sizeof(bound);
  if (getsockname(fd, (struct sockaddr *)&bound, &len) == 0 && actual_port) {
    if (bound.ss_family == AF_INET6) *actual_port = ntohs(((struct sockaddr_in6 *)&bound)->sin6_port);
    else if (bound.ss_family == AF_INET) *actual_port = ntohs(((struct sockaddr_in *)&bound)->sin_port);
  }
  return fd;
}

#define HEY_WEB_SERVE_MAX_REQUEST_BYTES(serve) \
  ((serve)->max_request_bytes ? (serve)->max_request_bytes : HEY_WEB_REQUEST_MAX_BYTES)

static const char *hey_ready_backend_name(void) {
#if defined(__linux__)
  return "epoll";
#elif defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
  return "kqueue";
#else
  return NULL;
#endif
}

#if defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__) || defined(__OpenBSD__) || defined(__NetBSD__)
static int hey_ready_open(void) {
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

#include "hey_runtime_web_shard_loop.inc"
#include "hey_runtime_web_uring.inc"

HeyValue hey_web_serve_pal_with_invoker(HeyValue dispatch_fn, HeyValue armed, HeyValue capture_peer,
                                        HeyValue options, HeyWebServeDispatchFn invoker) {
  const HeyValue *hooks = hey_web_borrow_key_ref(options, "worker_resource");
  const HeyValue *resource_open = NULL;
  const HeyValue *resource_close = NULL;
  if (hooks) {
    resource_open = hey_web_borrow_key_ref(*hooks, "open");
    resource_close = hey_web_borrow_key_ref(*hooks, "close");
    if (!hey_web_compiled_callable_accepts(resource_open, 0) ||
        !hey_web_compiled_callable_accepts(resource_close, 1) ||
        armed.kind != HEY_JSON || !armed.as.json_value ||
        hey_web_int_key_or(options, "max_connections", 0) <= 0) {
      return hey_result_error_cstr("invalid_worker_resource",
        "Web.serve worker_resource needs open/0, close/1, and an explicit positive max_connections");
    }
  }
  size_t max_request_bytes = HEY_WEB_REQUEST_MAX_BYTES;
  const HeyValue *max_req_ref = hey_web_borrow_key_ref(options, "max_request_bytes");
  const HeyValue *max_body_ref = hey_web_borrow_key_ref(options, "max_body_bytes");
  if (max_body_ref && max_body_ref->kind != HEY_NIL) {
    if (max_body_ref->kind != HEY_INT || max_body_ref->as.int_value <= 0) {
      return hey_result_error_cstr("invalid_max_body_bytes",
        "Web.serve max_body_bytes must be a positive integer");
    }
  }
  if (max_req_ref && max_req_ref->kind != HEY_NIL) {
    if (max_req_ref->kind != HEY_INT || max_req_ref->as.int_value <= 0) {
      return hey_result_error_cstr("invalid_max_request_bytes",
        "Web.serve max_request_bytes must be a positive integer");
    }
    max_request_bytes = (size_t)max_req_ref->as.int_value;
  } else {
    const char *env_max = getenv("HEY_WEB_MAX_REQUEST_BYTES");
    if (env_max && env_max[0]) {
      long parsed_max = strtol(env_max, NULL, 10);
      if (parsed_max > 0) max_request_bytes = (size_t)parsed_max;
    }
    if (max_body_ref && max_body_ref->kind == HEY_INT && max_body_ref->as.int_value > 0) {
      size_t body_limit = (size_t)max_body_ref->as.int_value;
      size_t needed = (body_limit <= SIZE_MAX - 65536u) ? (body_limit + 65536u) : SIZE_MAX;
      if (needed > max_request_bytes) max_request_bytes = needed;
    }
  }
  int date_header = 0;
  const HeyValue *date_hdr_ref = hey_web_borrow_key_ref(options, "date_header");
  if (date_hdr_ref && date_hdr_ref->kind == HEY_BOOL && date_hdr_ref->as.bool_value) date_header = 1;
  char *requested_backend = hey_web_owned_string_key(options, "backend");
  if (!requested_backend) {
    const char *env_backend = getenv("HEY_WEB_BACKEND");
    if (env_backend && env_backend[0]) requested_backend = hey_strdup(env_backend);
  }
  int named_backend = requested_backend != NULL;
  const char *readiness_backend = hey_ready_backend_name();
  int has_handler_workers_opt = hey_web_borrow_key_ref(options, "handler_workers") != NULL;
  int auto_backend = (!requested_backend) || strcmp(requested_backend, "auto") == 0;
  int want_poll = requested_backend && strcmp(requested_backend, "poll") == 0;
  int want_uring = requested_backend && strcmp(requested_backend, "io_uring") == 0;
  int use_uring = 0;
  int use_readiness = 0;
  if (want_poll) {
    use_readiness = 0;
  } else if (want_uring) {
#if defined(__linux__)
    if (!hey_web_uring_available()) {
      free(requested_backend);
      return hey_result_error_cstr("web_backend_open_failed", "Web.serve io_uring backend is unavailable on this Linux kernel or seccomp profile");
    }
    use_readiness = 1;
    use_uring = 1;
#else
    free(requested_backend);
    return hey_result_error_cstr("web_backend_unavailable", "Web.serve backend is unavailable on this platform");
#endif
  } else if (auto_backend) {
    use_readiness = readiness_backend != NULL;
#if defined(HEY_WEB_URING_SUPPORTED)
    if (use_readiness && hey_web_uring_available()) use_uring = 1;
#endif
  } else if (readiness_backend && strcmp(requested_backend, readiness_backend) == 0) {
    use_readiness = 1;
  } else {
    free(requested_backend);
    return hey_result_error_cstr("web_backend_unavailable", "Web.serve backend is unavailable on this platform");
  }
  free(requested_backend);
  char *host = hey_web_owned_string_key(options, "host");
  if (!host) host = hey_strdup("127.0.0.1");
  char *unix_opt = hey_web_owned_string_key(options, "unix_socket");
  const char *unix_path = unix_opt ? unix_opt : hey_web_unix_path_from_host(host);
  long port = unix_path ? 0 : hey_web_int_key_or(options, "port", 3072);
  long workers = hey_web_int_key_or(options, "workers", 0);
  if (workers <= 0) workers = (long)hey_default_worker_count();
  if (workers < 1) workers = 1;
  if (workers > 64) workers = 64;
  long raw_handler_workers = hey_web_int_key_or(options, "handler_workers", workers);
  long handler_workers = raw_handler_workers;
  if (handler_workers < 1) handler_workers = 1;
  if (handler_workers > 64) handler_workers = 64;
  if (use_readiness && has_handler_workers_opt && raw_handler_workers > 0) workers = handler_workers;
  long max_requests = -1;
  HeyValue max_value = hey_json_get_key_borrowed(&options, "max_requests");
  if (max_value.kind == HEY_INT) max_requests = max_value.as.int_value;
  hey_value_release(max_value);
  const char *backend = !use_readiness ? "poll" : (use_uring ? "io_uring" : readiness_backend);
  const char *scheduler = !use_readiness ? "poll-worker-pool" : "readiness-event-loop";
  long read_timeout_ms = hey_web_int_key_or(options, "read_timeout_ms", 5000);
  long request_timeout_ms = hey_web_int_key_or(options, "request_timeout_ms", -1);
  if (request_timeout_ms < 0) {
    const char *e = getenv("HEY_WEB_REQUEST_TIMEOUT_MS");
    if (e && *e) {
      char *end = NULL;
      long v = strtol(e, &end, 10);
      if (end && *end == '\0' && v >= 0) request_timeout_ms = v;
    }
  }
  if (request_timeout_ms < 0) request_timeout_ms = HEY_WEB_REQUEST_BUDGET_DEFAULT_MS;

  int keepalive_enabled = 1;
  { const char *e = getenv("HEY_WEB_KEEPALIVE"); if (e && e[0] == '0' && e[1] == '\0') keepalive_enabled = 0; }
  int want_reuseport = 0;
  { const char *e = getenv("HEY_WEB_REUSEPORT");
    if (e && e[0] == '0' && e[1] == '\0') want_reuseport = 0;
    else if (e && e[0] == '1' && e[1] == '\0') want_reuseport = 1; }
  long keepalive_idle_ms = 5000;
  { const char *e = getenv("HEY_WEB_KEEPALIVE_IDLE_MS"); if (e && e[0]) { long v = strtol(e, NULL, 10); if (v > 0) keepalive_idle_ms = v; } }

  HeyWebConnBound bound = hey_web_conn_resolve_bound(options, workers, use_readiness);
  if (handler_workers > bound.cap) handler_workers = bound.cap;
  if (use_readiness && (has_handler_workers_opt || resource_open != NULL) && workers > bound.cap) {
    workers = bound.cap;
  }

  if (max_requests == 0) {
    const HeyValue *listener_opt = hey_web_borrow_key_ref(options, "listener");
    const char *addr_family = "ipv4";
    if (!listener_opt || listener_opt->kind != HEY_JSON) {
      if (unix_path) {
        char uerr[256] = {0};
        if (!hey_web_unix_path_valid(unix_path, uerr, sizeof(uerr))) {
          free(unix_opt);
          free(host);
          return hey_result_error_cstr("web_bind_invalid_host", uerr);
        }
        addr_family = "unix";
      } else {
        struct sockaddr_storage dry_addr;
        socklen_t dry_len = 0;
        long dry_port = (port >= 0 && port <= 65535) ? port : -1;
        if (!hey_web_parse_listener_addr(host, dry_port, &dry_addr, &dry_len, NULL)) {
          free(unix_opt);
          free(host);
          return hey_result_error_cstr("web_bind_invalid_host", "unsupported host for Web.serve");
        }
        if (dry_addr.ss_family == AF_INET6) addr_family = "ipv6";
      }
    }
    HeyJsonObject *service = hey_json_object_new();
    hey_json_object_set_take(service, "kind", hey_string("web_service"));
    hey_json_object_set_take(service, "host", hey_string(host));
    hey_json_object_set_take(service, "port", hey_int(port));
    hey_json_object_set_take(service, "address_family", hey_string(addr_family));
    if (unix_path) hey_json_object_set_take(service, "unix_socket", hey_string(unix_path));
    hey_json_object_set_take(service, "workers", hey_int(workers));
    hey_json_object_set_take(service, "started", hey_bool(1));
    hey_json_object_set_take(service, "boundary", hey_string("serve"));
    hey_json_object_set_take(service, "scheduler", hey_string(scheduler));
    if (named_backend) hey_json_object_set_take(service, "backend", hey_string(backend));
    if (use_readiness && (has_handler_workers_opt || resource_open != NULL)) {
      hey_json_object_set_take(service, "handler_workers", hey_int(handler_workers));
    }
    hey_json_object_set_take(service, "parallel_io", hey_bool(workers > 1));
    hey_json_object_set_take(service, "accepted", hey_int(0));
    hey_json_object_set_take(service, "completed", hey_int(0));
    hey_json_object_set_take(service, "max_connections", hey_int(bound.cap));
    hey_json_object_set_take(service, "max_connections_source", hey_string(bound.source));
    hey_json_object_set_take(service, "max_connections_limit", hey_int(bound.limit));
    hey_json_object_set_take(service, "max_request_bytes", hey_int((long)max_request_bytes));
    hey_json_object_set_take(service, "dry_start", hey_bool(1));
    free(unix_opt);
    free(host);
    return hey_result_ok_take(hey_json_value_take(service));
  }

  HeyValue listener_value = hey_json_get_key_borrowed(&options, "listener");
  int listen_fd = -1;
  int close_listener = 1;
  long actual_port = port;
  int per_worker_listeners = 0;
  int bound_unix = 0;
  int *worker_fds = (int *)calloc((size_t)workers, sizeof(int));
  if (!worker_fds) { fprintf(stderr, "hey: out of memory\n"); exit(1); }
  if (listener_value.kind == HEY_JSON) {
    listen_fd = hey_net_fd_from_value(listener_value);
    actual_port = hey_object_field_int(listener_value, "port", port);
    close_listener = 1;
    for (long i = 0; i < workers; i++) worker_fds[i] = listen_fd;
  } else if (unix_path) {
    char error[256] = {0};
    listen_fd = hey_web_bind_unix_listener(unix_path, error, sizeof(error));
    if (listen_fd < 0) {
      fprintf(stderr, "hey: Web.serve could not bind unix socket %s: %s\n", unix_path, error);
      fflush(stderr);
      free(worker_fds); free(unix_opt); free(host);
      hey_value_release(listener_value);
      exit(1);
    }
    actual_port = 0;
    bound_unix = 1;
    snprintf(hey_web_bound_unix_path, sizeof(hey_web_bound_unix_path), "%s", unix_path);
    for (long i = 0; i < workers; i++) worker_fds[i] = listen_fd;
  } else {
    char error[256] = {0};
    int use_per_worker = want_reuseport && port > 0 && workers > 1;
    if (use_per_worker) {
      long probe_port = port;
      int probe = hey_web_bind_listener(host, port, error, sizeof(error), &probe_port, 0);
      if (probe < 0) {
        fprintf(stderr, "hey: Web.serve could not bind %s:%ld: %s\n", host ? host : "127.0.0.1", port, error);
        fflush(stderr);
        free(worker_fds); free(unix_opt); free(host);
        hey_value_release(listener_value);
        exit(1);
      }
      close(probe);
      int ok_all = 1;
      for (long i = 0; i < workers; i++) {
        long ap = port;
        int f = hey_web_bind_listener(host, port, error, sizeof(error), &ap, 1);
        if (f < 0) { ok_all = 0; break; }
        worker_fds[i] = f;
        if (i == 0) { actual_port = ap; listen_fd = f; }
      }
      if (!ok_all) {
        fprintf(stderr, "hey: Web.serve could not bind %s:%ld: %s\n", host ? host : "127.0.0.1", port, error);
        fflush(stderr);
        free(worker_fds); free(unix_opt); free(host);
        hey_value_release(listener_value);
        exit(1);
      }
      per_worker_listeners = 1;
    } else {
      listen_fd = hey_web_bind_listener(host, port, error, sizeof(error), &actual_port, 0);
      if (listen_fd < 0) {
        fprintf(stderr, "hey: Web.serve could not bind %s:%ld: %s\n", host ? host : "127.0.0.1", port, error);
        fflush(stderr);
        free(worker_fds); free(unix_opt); free(host);
        hey_value_release(listener_value);
        exit(1);
      }
      for (long i = 0; i < workers; i++) worker_fds[i] = listen_fd;
    }
  }
  hey_value_release(listener_value);
  for (long i = 0; i < workers; i++) {
    if (i > 0 && worker_fds[i] == worker_fds[0]) continue;
    int fl = fcntl(worker_fds[i], F_GETFL, 0);
    if (fl >= 0) fcntl(worker_fds[i], F_SETFL, fl | O_NONBLOCK);
  }
  HeyJsonObject *service = hey_json_object_new();
  hey_json_object_set_take(service, "kind", hey_string("web_service"));
  hey_json_object_set_take(service, "host", hey_string(host));
  hey_json_object_set_take(service, "port", hey_int(actual_port));
  if (bound_unix) {
    hey_json_object_set_take(service, "address_family", hey_string("unix"));
    hey_json_object_set_take(service, "unix_socket", hey_string(unix_path));
  }
  hey_json_object_set_take(service, "workers", hey_int(workers));
  hey_json_object_set_take(service, "started", hey_bool(1));
  hey_json_object_set_take(service, "boundary", hey_string("serve"));
  hey_json_object_set_take(service, "scheduler", hey_string(scheduler));
  if (named_backend) hey_json_object_set_take(service, "backend", hey_string(backend));
  if (use_readiness && (has_handler_workers_opt || resource_open != NULL)) {
    hey_json_object_set_take(service, "handler_workers", hey_int(handler_workers));
  }
  hey_json_object_set_take(service, "parallel_io", hey_bool(workers > 1));
  hey_json_object_set_take(service, "max_request_bytes", hey_int((long)max_request_bytes));
  HeyWebServeState state;
  memset(&state, 0, sizeof(state));
  state.listen_fd = listen_fd;
  state.close_listener = close_listener;
  state.dispatch_fn = hey_value_clone(dispatch_fn);
  hey_value_prepare_global_share(&state.dispatch_fn);
  state.armed = hey_value_copy_isolated(armed);
  hey_value_prepare_global_share(&state.armed);
  state.invoker = invoker;
  state.resource_open = resource_open;
  state.resource_close = resource_close;
  state.max_requests = max_requests;
  state.read_timeout_ms = read_timeout_ms;
  state.request_timeout_ms = request_timeout_ms;
  state.keepalive_idle_ms = keepalive_idle_ms;
  state.keepalive_enabled = keepalive_enabled;
  state.capture_peer = capture_peer.kind == HEY_BOOL && capture_peer.as.bool_value;
  state.dispatch_takes_parsed = hey_web_compiled_callable_accepts(&state.dispatch_fn, 2);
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
  HeyWebConnPool conn_pool;
  if (!use_readiness && !hey_web_conn_pool_init(&conn_pool, &state, bound.cap, bound.stack_kb)) {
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
              bound.cap, bound.anchor, HEY_WEB_CONN_FD_NUM, HEY_WEB_CONN_FD_DEN, bound.limit,
              bound.reserve, HEY_WEB_CONN_AS_NUM, HEY_WEB_CONN_AS_DEN,
              HEY_WEB_CONN_MEM_NUM, HEY_WEB_CONN_MEM_DEN,
              (unsigned long long)hey_memory_total_bytes_builtin() / HEY_WEB_MB,
              bound.stack_kb, workers, reserved_mb, conn_pool.idle_ms);
    } else if (strcmp(bound.source, "last_resort") == 0) {
      fprintf(stderr, "hey: web connection pool armed -- max_connections=%ld "
                      "(LAST RESORT: no descriptor limit could be read from RLIMIT_NOFILE or "
                      "_SC_OPEN_MAX, so this is NOT derived from anything on this machine -- set "
                      "max_connections or HEY_WEB_MAX_CONNECTIONS) workers=%ld thread_stack=%ldKB "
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
                        "space -- set max_connections or HEY_WEB_MAX_CONNECTIONS deliberately\n",
                bound.anchor[0] ? bound.anchor : "none", bound.limit, HEY_WEB_CONN_CAP_MAX,
                bound.stack_kb, reserved_mb);
      } else {
        fprintf(stderr, "hey: web connection pool CONFIG OVERRIDE -- the %s bound exceeded the "
                        "%d-connection sanity ceiling and was reduced to it; at %ldKB of stack each that "
                        "ceiling is already %lluMB of reserved address space\n",
                bound.source, HEY_WEB_CONN_CAP_MAX, bound.stack_kb, reserved_mb);
      }
    }
    fflush(stderr);
  }

  /* Stage-(d) longevity subsystem runs on real (infinite) servers only; finite spec/dry-start pools stay bit-identical. */
  HeyWebMonitorArg monitor;
  pthread_t monitor_thread;
  int monitor_started = 0;
  if (max_requests < 0) {
    memset(&monitor, 0, sizeof(monitor));
    monitor.state = &state;
    monitor.interval_ms = 30000;
    { const char *e = getenv("HEY_WEB_SELFLOG_MS");
      if (e && e[0]) {
        char *endp = NULL;
        long v = strtol(e, &endp, 10);
        if (endp != e && *endp == '\0') {
          if (v == 0) monitor.interval_ms = 0;
          else if (v >= 100) monitor.interval_ms = v;
        }
      } }
    /* Thresholds are FRACTIONS of hey_memory_governing_limit_bytes, never absolute MB: cgroup 60/45/80%, machine-total 30/22/40%; absolute env knobs win. */
    int limit_dedicated = 0;
    unsigned long long gov_limit = hey_memory_governing_limit_bytes(&limit_dedicated);
    /* TEST-ONLY governing-limit substitution: may replace an OBSERVATION only, never raise a threshold or reach a decision, and announces itself loudly. */
    { int present = 0;
      long v = hey_web_env_long(HEY_TEST_HOOK("HEY_WEB_TEST_LIMIT_MB"), &present);
      if (present && v >= 0) {
        gov_limit = (unsigned long long)v * HEY_WEB_MB;
        limit_dedicated = hey_web_env_long(HEY_TEST_HOOK("HEY_WEB_TEST_LIMIT_DEDICATED"), NULL) != 0;
        fprintf(stderr, "hey: web longevity TEST INJECTION ACTIVE -- the governing memory limit is "
                        "SYNTHETIC (limit=%lluMB dedicated=%d). This must NEVER be set in production: "
                        "the ceiling is being anchored to a fabricated number.\n",
                gov_limit / HEY_WEB_MB, limit_dedicated);
        fflush(stderr);
      } }
    const unsigned long long limit_mb = gov_limit / HEY_WEB_MB;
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
    { const char *e = getenv("HEY_WEB_SHED_SOFT_MB");
      if (e && e[0]) { long v = strtol(e, NULL, 10); if (v > 0) { soft_mb = (unsigned long long)v; soft_explicit = 1; } } }
    { const char *e = getenv("HEY_WEB_SHED_CLEAR_MB");
      if (e && e[0]) { long v = strtol(e, NULL, 10); if (v > 0) { clear_mb = (unsigned long long)v; clear_explicit = 1; } } }
    { const char *e = getenv("HEY_WEB_SHED_HARD_MB");
      if (e && e[0]) { long v = strtol(e, NULL, 10); if (v > 0) { hard_mb = (unsigned long long)v; hard_explicit = 1; } } }
    /* An explicit soft mark re-derives its unset companions from ITSELF: clear = 3/4 soft, hard = 3/2 soft, so SOFT_MB=4096 gives the pre-change 4096/3072/6144. */
    if (soft_explicit) {
      if (!clear_explicit) clear_mb = (soft_mb * 3) / 4;
      if (!hard_explicit)  hard_mb  = soft_mb + soft_mb / 2;
    }

    /* No governing limit: go OBSERVE-ONLY and say so loudly -- never fall back to absolute defaults, never refuse to start; HEY_WEB_SHED_SOFT_MB re-arms everything. */
    int thresholds_armed = (soft_mb > 0 && hard_mb > 0);
    if (!thresholds_armed) {
      fprintf(stderr, "hey: web longevity OBSERVE-ONLY -- the governing memory limit (cgroup "
                      "memory.max, else machine RAM) could not be determined on this platform, so "
                      "the graceful shed and the hard ceiling have NO anchor and are DISABLED. "
                      "Self-log, diagnostics and fatal handlers remain ON. Relative thresholds are "
                      "the fix for absolute ones that never fire on a small container and always "
                      "fire on a large host; a made-up absolute number here would be that bug again. "
                      "Set HEY_WEB_SHED_SOFT_MB to arm the shed and ceiling explicitly.\n");
      fflush(stderr);
    }

    /* Threshold coercions are never silent: log, never refuse (every coerced value is safe by construction); skipped under OBSERVE-ONLY where all thresholds are 0. */
    if (thresholds_armed && clear_mb >= soft_mb) {              /* hysteresis must be real */
      unsigned long long coerced = (soft_mb * 3) / 4;
      if (clear_explicit) {
        fprintf(stderr, "hey: web longevity CONFIG OVERRIDE -- HEY_WEB_SHED_CLEAR_MB=%llu is not below "
                        "the soft mark %lluMB, which would leave no hysteresis; using clear=%lluMB "
                        "instead. Set HEY_WEB_SHED_CLEAR_MB strictly below HEY_WEB_SHED_SOFT_MB to "
                        "silence this.\n", clear_mb, soft_mb, coerced);
        fflush(stderr);
      }
      clear_mb = coerced;
    }
    if (thresholds_armed && hard_mb <= soft_mb) {
      unsigned long long coerced = soft_mb + 512;
      /* Reachable only when hard was set explicitly: every derived triple (60/45/80, 30/22/40, and the soft-relative 3/4 and 3/2) puts hard strictly above soft. */
      fprintf(stderr, "hey: web longevity CONFIG OVERRIDE -- HEY_WEB_SHED_HARD_MB=%llu is not above "
                      "the soft mark %lluMB, so the hard ceiling would fire at or before the graceful "
                      "shed; using hard=%lluMB instead (explicit=%d). Set HEY_WEB_SHED_HARD_MB above "
                      "HEY_WEB_SHED_SOFT_MB to silence this.\n", hard_mb, soft_mb, coerced, hard_explicit);
      fflush(stderr);
      hard_mb = coerced;
    }

    /* An explicit override at or above the governing limit only WARNS, naming both numbers: never coerced and never a refusal, since our limit reading may be wrong. */
    if (thresholds_armed && limit_mb > 0) {
      if (hard_explicit && hard_mb >= limit_mb) {
        fprintf(stderr, "hey: web longevity CONFIG SUSPECT -- HEY_WEB_SHED_HARD_MB=%lluMB is at or "
                        "above the governing memory limit %lluMB (%s), so the hard ceiling can NEVER "
                        "fire before the OS kills the process: this configuration provides no "
                        "protection at all. Honouring it as asked; lower it below %lluMB, or unset it "
                        "to use the limit-relative default.\n",
                hard_mb, limit_mb, limit_source, limit_mb);
        fflush(stderr);
      }
      if (soft_explicit && soft_mb >= limit_mb) {
        fprintf(stderr, "hey: web longevity CONFIG SUSPECT -- HEY_WEB_SHED_SOFT_MB=%lluMB is at or "
                        "above the governing memory limit %lluMB (%s), so the graceful shed can NEVER "
                        "engage before the OS kills the process. Honouring it as asked; lower it "
                        "below %lluMB, or unset it to use the limit-relative default.\n",
                soft_mb, limit_mb, limit_source, limit_mb);
        fflush(stderr);
      }
    }

    monitor.soft_bytes  = soft_mb * HEY_WEB_MB;
    monitor.clear_bytes = clear_mb * HEY_WEB_MB;
    monitor.hard_bytes  = hard_mb * HEY_WEB_MB;
    monitor.thresholds_armed = thresholds_armed;
    atomic_store_explicit(&monitor.stop, 0, memory_order_relaxed);
    atomic_store_explicit(&hey_web_shed_active, 0, memory_order_relaxed);

    { const char *e = getenv("HEY_WEB_DIAG_PATH");
      if (e && e[0]) snprintf(hey_web_diag_path, sizeof(hey_web_diag_path), "%s", e);
      else {
        const char *dir = getenv("TMPDIR");
        if (!dir || !dir[0]) dir = "/tmp/";
        snprintf(hey_web_diag_path, sizeof(hey_web_diag_path), "%shey-web-diagnostics-%ld.log",
                 dir, (long)getpid());
      } }
    hey_web_install_fatal_handlers();

    /* Call the sampler once at arm time and report what it returns (test injection honoured); never assert kill-pressure -- the monitor can degrade to RESIDENT. */
    unsigned long long kp_probe;
    { int kp_present = 0;
      long kp_inject_mb = hey_web_env_long(HEY_TEST_HOOK("HEY_WEB_TEST_KP_MB"), &kp_present);
      kp_probe = kp_present
        ? (kp_inject_mb > 0 ? (unsigned long long)kp_inject_mb * HEY_WEB_MB : 0ULL)
        : (unsigned long long)hey_memory_kill_pressure_bytes_builtin(); }
    const char *kp_state = kp_probe > 0 ? "available" : "UNAVAILABLE-degraded-to-resident";

    /* Self-log field order is APPEND-ONLY: diagnostics/selflog/soft/clear/hard/(workers) keep meaning and position for existing parsers; new fields append after. */
    /* max_connections is announced by the connection pool's own line above -- one owner per fact, so the two cannot disagree. */
    fprintf(stderr, "hey: web longevity armed -- diagnostics=%s selflog=%lds "
                    "shed soft=%lluMB clear=%lluMB hard=%lluMB (workers=%ld) "
                    "kp=%s limit=%lluMB(%s) thresholds=%s, hard confirm=3 consecutive samples\n",
            hey_web_diag_path, monitor.interval_ms / 1000, soft_mb, clear_mb, hard_mb, workers,
            kp_state, limit_mb, limit_source,
            !thresholds_armed ? "OBSERVE-ONLY-no-anchor"
                              : ((soft_explicit || clear_explicit || hard_explicit)
                                   ? "explicit-absolute-override" : "relative-to-limit"));
    fflush(stderr);
    if (pthread_create(&monitor_thread, NULL, hey_web_monitor_main, &monitor) == 0) monitor_started = 1;
  }

  pthread_t watchdog_thread;
  int watchdog_started = hey_web_watchdog_start(&watchdog_thread);
  int serve_ok = 1;
  if (use_readiness) {
#if defined(HEY_WEB_URING_SUPPORTED)
    if (use_uring) {
      serve_ok = hey_web_uring_serve(&state, worker_fds, workers, per_worker_listeners);
    } else
#endif
    {
#if defined(HEY_WEB_SHARD_SUPPORTED)
      serve_ok = hey_web_shard_serve(&state, worker_fds, workers, per_worker_listeners);
#else
      serve_ok = 0;
#endif
    }
  } else {
    pthread_t *threads = (pthread_t *)calloc((size_t)workers, sizeof(pthread_t));
    HeyWebWorkerArg *wargs = (HeyWebWorkerArg *)calloc((size_t)workers, sizeof(HeyWebWorkerArg));
    long started = 0;
    atomic_store_explicit(&hey_concurrent_user_threads, 1, memory_order_release);
    for (long i = 0; i < workers; i++) {
      wargs[i].state = &state;
      wargs[i].listen_fd = worker_fds[i];
      if (pthread_create(&threads[i], hey_default_worker_thread_attr(0), hey_web_worker_main, &wargs[i]) == 0) started++;
    }
    for (long i = 0; i < started; i++) pthread_join(threads[i], NULL);
    /* Drain the pool before reading counters or closing listeners. */
    hey_web_conn_pool_shutdown(&conn_pool);
    state.conn_pool = NULL;
    free(threads);
    free(wargs);
  }
  if (watchdog_started) hey_web_watchdog_stop(watchdog_thread);
  if (monitor_started) {
    atomic_store_explicit(&monitor.stop, 1, memory_order_release);
    pthread_join(monitor_thread, NULL);
  }
  if (per_worker_listeners) {
    for (long i = 0; i < workers; i++) close(worker_fds[i]);
  } else if (close_listener && state.listen_fd >= 0) {
    close(state.listen_fd);
  }
  if (bound_unix) hey_web_unlink_bound_unix();
  hey_json_object_set_take(service, "accepted", hey_int((long)atomic_load_explicit(&state.accepted, memory_order_relaxed)));
  hey_json_object_set_take(service, "completed", hey_int((long)atomic_load_explicit(&state.completed, memory_order_relaxed)));
  hey_json_object_set_take(service, "failed", hey_int((long)atomic_load_explicit(&state.failed, memory_order_relaxed)));
  /* conn_peak is the serving-thread high-water mark (> workers proves workers no longer caps serving); conn_rejected counts refusals; read AFTER the pool drains. */
  hey_json_object_set_take(service, "max_connections", hey_int(state.conn_cap));
  hey_json_object_set_take(service, "max_connections_source", hey_string(bound.source));
  hey_json_object_set_take(service, "max_connections_limit", hey_int(bound.limit));
  hey_json_object_set_take(service, "conn_peak", hey_int((long)atomic_load_explicit(&state.conn_threads_peak, memory_order_relaxed)));
  hey_json_object_set_take(service, "conn_rejected", hey_int((long)atomic_load_explicit(&state.conn_rejected, memory_order_relaxed)));
  free(worker_fds);
  hey_value_release(state.dispatch_fn);
  hey_value_release(state.armed);
  free(unix_opt);
  free(host);
  if (!serve_ok) {
    hey_value_release(hey_json_value_take(service));
    return hey_result_error_cstr("web_readiness_failed", "Web.serve readiness loop could not run");
  }
  return hey_result_ok_take(hey_json_value_take(service));
}

HeyValue hey_web_serve_pal_borrowed(HeyValue dispatch_fn, HeyValue armed, HeyValue capture_peer, HeyValue options) {
  return hey_web_serve_pal_with_invoker(dispatch_fn, armed, capture_peer, options, hey_web_compiled_serve_invoker);
}

HeyValue *hey_llvm_web_serve_pal_value(HeyValue *dispatch_fn, HeyValue *armed, HeyValue *capture_peer, HeyValue *options) {
  return hey_llvm_box_value(hey_web_serve_pal_borrowed(
    dispatch_fn ? *dispatch_fn : hey_nil(),
    armed ? *armed : hey_nil(),
    capture_peer ? *capture_peer : hey_bool(0),
    options ? *options : hey_json_empty_object()));
}

